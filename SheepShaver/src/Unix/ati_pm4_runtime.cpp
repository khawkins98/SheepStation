/*
 *  ati_pm4_runtime.cpp - ATI Rage128/R100 PM4/CP host runtime & VBlank reporting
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
#include <algorithm>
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
#include "ati_pm4_runtime.h"
#include "newworld_bus_wiring.h"
#include "unix_lifecycle.h"

extern "C" uint32_t ns_m18_bootstate_read32(uint32_t ea);

uint8_t *ati_display_bar0_host_base = NULL;
bool ati_pm4_host_route_applicable = false;
AtiPM4HostBackend ati_pm4_host_backend = ATI_PM4_HOST_BACKEND_CPU;

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
#include <mach/mach.h>
#include <mach/mach_vm.h>

/*
 * Rage128 exposes APER0 and APER1 as two addresses for the same VRAM, not as
 * independent allocations and not as PCI BAR0/BAR1.  The disk driver programs
 * APER1 and later hands APER1+0x8000 to Display Manager, while other paths can
 * still use APER0.  A contiguous anonymous 64 MiB allocation would therefore
 * be observably wrong: a write through one view would not appear in the other.
 *
 * Create one 32 MiB Mach memory object and map it twice, at the two fixed guest
 * addresses, with copy=FALSE.  Both mappings are installed before the guest
 * starts, so OVERWRITE cannot discard guest state.  The object port may be
 * released once both VM mappings hold references to it.  This remains behind
 * NS_M18_ATI_APERTURES and leaves the accepted NewSheep display mapping intact.
 */
bool ns_map_ati_framebuffer_aliases(void)
{
	/* Installed VRAM, not the PCI aperture decode, determines shared backing.
	 * QD still decodes two 64 MiB views, but mapping anonymous bytes for the
	 * unpopulated halves would make nonexistent memory look real. */
	const mach_vm_size_t span = PCI_ATI_DISPLAY_APER_SIZE;
	const bool r100 = MachineAtiR100IdentityEnabled();
	const uint32_t aper1_base = r100 ? PCI_ATI_R100_APER1_BASE
	                                 : PCI_ATI_DISPLAY_APER1_BASE;
	memory_object_size_t entry_size = (memory_object_size_t)span;
	mem_entry_name_port_t entry = MACH_PORT_NULL;
	kern_return_t kr = mach_make_memory_entry_64(
	    mach_task_self(), &entry_size, 0,
	    MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
	    &entry, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS || entry_size < span) {
		fprintf(stderr,
		        "[ATI-APER] FATAL: create shared 32 MiB VRAM failed "
		        "kr=%d (%s) size=0x%llx\n", kr, mach_error_string(kr),
		        (unsigned long long)entry_size);
		if (entry != MACH_PORT_NULL)
			mach_port_deallocate(mach_task_self(), entry);
		return false;
	}

	const uint32_t guest_views[2] = {
		PCI_ATI_DISPLAY_BAR0_BASE, aper1_base
	};
	for (unsigned i = 0; i < 2; ++i) {
		mach_vm_address_t dst =
		    (mach_vm_address_t)Mac2HostAddr(guest_views[i]);
		kr = mach_vm_map(mach_task_self(), &dst, span, 0,
		                 VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
		                 entry, 0, FALSE,
		                 VM_PROT_READ | VM_PROT_WRITE,
		                 VM_PROT_READ | VM_PROT_WRITE,
		                 VM_INHERIT_NONE);
		if (kr != KERN_SUCCESS) {
			fprintf(stderr,
			        "[ATI-APER] FATAL: map APER%u at guest 0x%08x "
			        "failed kr=%d (%s)\n", i, guest_views[i], kr,
			        mach_error_string(kr));
			if (i != 0)
				vm_mac_release(guest_views[0], (uint32_t)span);
			mach_port_deallocate(mach_task_self(), entry);
			return false;
		}
	}
	mach_port_deallocate(mach_task_self(), entry);
	fprintf(stderr,
	        "[ATI-APER] shared VRAM mapped: APER0=0x%08x APER1=0x%08x "
	        "span=0x%x each (one copy=FALSE backing)\n",
	        PCI_ATI_DISPLAY_BAR0_BASE, aper1_base,
	        (unsigned)span);
	return true;
}

/* Prove the property the driver relies on, not merely that two vm_map calls
 * succeeded. Exercise one word in both directions before the guest starts and
 * restore its original value. This catches an accidental copy-on-write mapping
 * or two independent objects without manufacturing persistent framebuffer
 * contents. NATMEM_EMU is checked separately after its late top-up. */
bool ns_verify_ati_framebuffer_aliases(void)
{
	const bool r100 = MachineAtiR100IdentityEnabled();
	const uint32_t aper1_base = r100 ? PCI_ATI_R100_APER1_BASE
	                                 : PCI_ATI_DISPLAY_APER1_BASE;
	volatile uint32_t *aper0 = (volatile uint32_t *)Mac2HostAddr(
	    PCI_ATI_DISPLAY_BAR0_BASE + PCI_ATI_DISPLAY_SCREEN_OFFSET);
	volatile uint32_t *aper1 = (volatile uint32_t *)Mac2HostAddr(
	    aper1_base + PCI_ATI_DISPLAY_SCREEN_OFFSET);
	const uint32_t saved = *aper0;
	*aper0 = 0x41544930u; /* "ATI0", host-local pre-guest sentinel */
	const bool forward = *aper1 == 0x41544930u;
	*aper1 = 0x41544931u; /* "ATI1" */
	const bool reverse = *aper0 == 0x41544931u;
	*aper0 = saved;
	if (!forward || !reverse) {
		fprintf(stderr,
		        "[ATI-APER] FATAL: shared-backing proof failed "
		        "APER0->APER1=%d APER1->APER0=%d\n",
		        forward ? 1 : 0, reverse ? 1 : 0);
		return false;
	}
	fprintf(stderr,
	        "[ATI-APER] shared-backing proof: APER0<->APER1 coherent at +0x%x\n",
	        PCI_ATI_DISPLAY_SCREEN_OFFSET);
	return true;
}
#endif

static bool ati_vblank_status_on = false;
static bool ati_vblank_irq_on = false;
static bool ati_access_ring_cached = false;
static bool ati_pm4_trace_cached = false;
static bool ati_ppll_ref_div_cached = false;


static void ns_ati_hostdata_rpc_snapshot_locked(void *opaque)
{
	NSAtiHostdataRpcSnapshot *snapshot = (NSAtiHostdataRpcSnapshot *)opaque;
	snapshot->observed = newworld_machine.ati_rage128_probe().pm4_hostdata_default_observed;
	snapshot->invalid = newworld_machine.ati_rage128_probe().pm4_hostdata_default_invalid;
	snapshot->considered = newworld_machine.ati_rage128_probe().pm4_default_hostdata_considered;
	snapshot->accepted = newworld_machine.ati_rage128_probe().pm4_default_hostdata_accepted;
	snapshot->rejected = newworld_machine.ati_rage128_probe().pm4_default_hostdata_rejected;
	snapshot->sink_rejected =
	    newworld_machine.ati_rage128_probe().pm4_default_hostdata_sink_rejected;
	snapshot->readback =
	    newworld_machine.ati_rage128_probe().pm4_default_hostdata_readback_packets;
	snapshot->readback_mismatch =
	    newworld_machine.ati_rage128_probe().pm4_default_hostdata_readback_mismatch;
	snapshot->bytes_changed =
	    newworld_machine.ati_rage128_probe().pm4_default_hostdata_bytes_changed;
	snapshot->mismatched_bytes =
	    newworld_machine.ati_rage128_probe().pm4_default_hostdata_mismatched_bytes;
}

void ns_ati_hostdata_rpc_snapshot(NSAtiHostdataRpcSnapshot *result)
{
	NSAtiHostdataRpcSnapshot snapshot = {};
	/* GET_STATS runs off the emulation thread. Snapshot through the device's
	 * existing region lock so one response cannot pair counters from different
	 * packets; failure means ATI is absent and truthfully publishes zero. */
	MMIOBusWithRegion(ATI_RAGE128_BAR2_BASE,
	                  ns_ati_hostdata_rpc_snapshot_locked, &snapshot);
	*result = snapshot;
}

static std::atomic<uint64_t> ati_repaint_action_id(0);
static bool ati_repaint_ledger_enabled = false;
static uint64_t ati_repaint_decisions_emitted = 0;
static uint64_t ati_repaint_decisions_dropped = 0;
static bool ati_packet_pixmap_owner_enabled = false;
static bool ati_packet_pixmap_owner_config_valid = false;
static uint64_t ati_packet_pixmap_callbacks = 0;
static uint64_t ati_packet_pixmap_accepted = 0;
static uint64_t ati_packet_pixmap_targets = 0;
static uint64_t ati_packet_pixmap_chain_valid = 0;
static uint64_t ati_packet_pixmap_surface_matches = 0;
static uint64_t ati_packet_pixmap_owner_matches = 0;
static uint64_t ati_packet_pixmap_owner_changes = 0;
static uint32_t ati_packet_pixmap_first_owner = 0;
static uint32_t ati_packet_pixmap_rows = 0;
static std::atomic<bool> ati_repaint_direct_window_started(false);
static std::atomic<bool> ati_repaint_boot_store_control(false);
static std::atomic<uint64_t> ati_repaint_close_action_id(0);
static pthread_mutex_t ati_repaint_app_mutex = PTHREAD_MUTEX_INITIALIZER;
static char ati_repaint_last_finder_title[64] = {};
static uint32 ati_repaint_last_finder_window = 0;
static uint32 ati_repaint_last_finder_ticks = 0;
static uint64_t ati_repaint_last_finder_action = 0;
static bool ati_repaint_command_down = false;
static bool ati_repaint_command_w_down = false;
static bool ati_repaint_command_w_up = false;
static uint64_t ati_repaint_command_w_start = 0;
static uint64_t ati_repaint_command_w_complete_start = 0;
static uint64_t ati_repaint_command_w_complete_end = 0;
static std::atomic<uint64_t> ati_repaint_close_chord_start(0);
static std::atomic<uint64_t> ati_repaint_close_chord_end(0);

/* #863: APER0 and APER1 alias one backing, so name watched cells by VRAM
 * offset. These four offsets are measured stale pixels from the authenticated
 * 800x600, pitch-0xd00 action-6 close. */
static int ati_pixel_ledger_host_points[4][2] = {};
static std::atomic<bool> ati_pixel_ledger_points_ready(false);
static std::atomic<uint32_t> ati_pixel_ledger_watch_offsets[4];
static std::atomic<uint32_t> ati_pixel_ledger_source_x[4];
static std::atomic<uint32_t> ati_pixel_ledger_source_y[4];
static std::atomic<uint64_t> ati_pixel_ledger_observation_seq(0);
static std::atomic<uint64_t> ati_pixel_ledger_device_seq(0);
static std::atomic<uint64_t> ati_pixel_ledger_refresh_generation(0);
static std::atomic<uint32_t> ati_live_framebuffer_width(0);
static std::atomic<uint32_t> ati_live_framebuffer_height(0);
static std::atomic<uint64_t> ati_pixel_ledger_mode_generation(0);
static std::atomic<uint64_t> ati_pixel_ledger_lines(0);
static std::atomic<uint64_t> ati_pixel_ledger_dropped(0);
static NSATIWatchManifest ati_watch_manifest = {};
static NSATIWatchManifest ati_watch_candidate = {};
static NSATIWatchEvidence ati_watch_evidence = {};
static NSATIWatchEvidence ati_watch_evidence_candidate = {};
static pthread_mutex_t ati_watch_manifest_mutex = PTHREAD_MUTEX_INITIALIZER;
static std::atomic<bool> ati_watch_manifest_published(false);
static std::atomic<bool> ati_watch_candidate_ready(false);
static std::atomic<bool> ati_watch_selection_consumed(false);
static bool ati_watch_selection_authenticated = false;
static uint64_t ati_watch_selection_nonce = 0;
static uint64_t ati_watch_selection_close_action = 0;
static uint64_t ati_watch_selection_screenshot_hash = 0;
static char ati_watch_selection_screenshot[512] = {};
static uint32_t ati_watch_selection_pixel_format = 0;
static uint32_t ati_watch_selection_row_bytes = 0;
static uint32_t ati_watch_selection_scanout_base = 0;
static uint64_t ati_watch_selection_mode_generation = 0;

enum { ATI_PIXEL_STAGE_SCAN_PRE, ATI_PIXEL_STAGE_SCAN_POST,
	ATI_PIXEL_STAGE_PRESENT_INPUT, ATI_PIXEL_STAGE_VNC_SNAPSHOT,
	ATI_PIXEL_STAGE_VNC_FRAMEBUFFER, ATI_PIXEL_STAGE_COUNT };
struct AtiPixelLedgerGeneration {
	uint64_t generation;
	uint32_t masks[ATI_PIXEL_STAGE_COUNT];
	uint32_t raw[ATI_PIXEL_STAGE_COUNT][4];
	uint32_t decoded[ATI_PIXEL_STAGE_COUNT][4];
	bool counted;
};
static AtiPixelLedgerGeneration ati_pixel_ledger_generations[512] = {};
static pthread_mutex_t ati_pixel_ledger_mutex = PTHREAD_MUTEX_INITIALIZER;
static uint64_t ati_pixel_ledger_complete = 0, ati_pixel_ledger_mismatch = 0;
static uint64_t ati_pixel_ledger_incomplete = 0;
static uint64_t ati_pixel_ledger_conflict = 0;
static bool ati_pixel_ledger_summary_registered = false;

/* #863: bind one accepted Ps copy packet to the later asynchronous scanout
 * lifecycle without borrowing a host clock. Four immutable full frames bound
 * memory and make the scan join exact-byte rather than hash-probabilistic. */
enum { ATI_FRAME_LIFECYCLE_COPY_SLOTS = 4,
	ATI_FRAME_LIFECYCLE_REFRESH_SLOTS = 64,
	ATI_FRAME_LIFECYCLE_DOWNSTREAM_STAGES = 4 };
/* Host-side evidence for one candidate primitive, keyed by its exact packet
 * sequence. The device brackets each sink call, so these are true per-primitive
 * deltas rather than a share of a run-long aggregate. */
struct AtiPrecursorPrimEvidence {
	uint64_t packet_seq;
	uint32_t target_dst_base;
	uint32_t target_format, target_control;
	uint32_t target_tex_cntl, target_tex_combine, target_tex_size_pitch;
	uint32_t target_tex_format, target_global_tex_cntl;
	uint8_t target_texture_requested, target_texture_descriptor_valid;
	uint8_t target_texture_enabled;
	uint64_t triangles_clipped, triangles_degenerate, triangles_rastered;
	uint64_t fragments_covered, fragments_color, fragments_depth_written;
	uint64_t texture_fragments;
	/* The span the primitive actually wrote, row-clipped to its own extent.
	 * Never the scissor rectangle: that is commonly the whole screen, and
	 * hashing it per primitive would perturb the timing being measured. */
	uint64_t raster_hash_after;
	uint32_t raster_min_x, raster_max_x, raster_min_y, raster_max_y;
	uint32_t raster_pitch_bytes, raster_base, raster_pixel_bytes;
	uint64_t raster_bytes;
	/* The bytes themselves, so "unchanged" is an exact comparison rather than
	 * 64-bit hash equality. A primitive whose span exceeds the cap is recorded
	 * unmeasured instead of being certified on a hash alone. */
	std::vector<uint8_t> raster_after;
	bool raster_hashed;
	/* Bounded live reads of the mips the sampler actually selected by LOD. The
	 * span is stated rather than decoded, so each hash describes bytes that
	 * were really read instead of a guessed mip extent. */
	uint64_t texture_source_hash, texture_taps, texture_taps_nonzero;
	uint64_t texture_raw_hash;
	uint32_t texture_raw_min, texture_raw_max;
	/* Hash the final RGB value at the write seam. Comparing this with sampled
	 * storage distinguishes a texture/combine defect from a later overwrite;
	 * neither is inferred from the screenshot alone. */
	uint64_t output_rgb_hash;
	uint32_t output_rgb_min, output_rgb_max;
	uint64_t paired_texture_rgb_hash;
	uint32_t paired_texture_rgb_min, paired_texture_rgb_max;
	uint32_t paired_color_fragments;
	uint32_t target_pixel_texture_rgb, target_pixel_output_rgb;
	uint32_t target_pixel_stored, target_pixel_copy_stored;
	uint32_t target_pixel_texture_rgba, target_pixel_fragment_rgba;
	uint32_t target_pixel_combined_rgba, target_pixel_destination_rgba;
	uint32_t target_pixel_output_rgba, target_pixel_misc_3d_state;
	bool target_pixel_written, target_pixel_equal;
	uint64_t texture_addr_min, texture_addr_max, texture_source_bytes;
	uint32_t texture_mip_mask, texture_source_nonzero;
	/* Upload coverage joined on the address the sampler really read, not on a
	 * packed register value. */
	uint64_t texture_upload_seq, texture_upload_hash;
	uint64_t texture_upload_range_hash;
	uint32_t texture_upload_range_nonzero;
	uint32_t texture_upload_source_nonzero, texture_upload_source_words;
	uint8_t texture_upload_producer_kind;
	bool texture_upload_joined, texture_upload_range_hashed;
	bool texture_upload_range_equal;
	bool texture_source_hashed, texture_none;
	bool accepted, valid;
};
/* Cap on the sampled-storage range this observer will hash. A primitive whose
 * taps span more than this is recorded as unmeasured rather than hashed in
 * part: a partial hash presented as the source would be a false witness. */
enum { ATI_PRECURSOR_TEXTURE_SPAN_MAX = 1u << 20 };
/* Cap on retained written-span bytes. Beyond this the window reports unmeasured
 * rather than downgrading its no-mutation claim to hash equality. */
enum { ATI_PRECURSOR_RASTER_BYTES_MAX = 1u << 20 };
enum { ATI_PRECURSOR_PRIM_SLOTS = (int)ATI_RAGE128_PRECURSOR_DECISIONS };
static AtiPrecursorPrimEvidence
	ati_precursor_prim_ring[ATI_PRECURSOR_PRIM_SLOTS];
static uint64_t ati_precursor_prim_total = 0;
/* The default point is the original malformed-panel witness. A later causal
 * run restored that texture but left other glyphs blank, so the diagnostic may
 * select another native 640x480 pixel without rebuilding. The selected point
 * is parsed once and printed: otherwise a typo could silently reuse the old
 * witness and make an unrelated producer look relevant. */
static pthread_once_t ati_region_point_once = PTHREAD_ONCE_INIT;
static uint32_t ati_region_point_x = 320u;
static uint32_t ati_region_point_y = 95u;
static bool ati_region_point_valid = true;
enum AtiRegionSelectMode {
	ATI_REGION_SELECT_NEWEST = 0,
	ATI_REGION_SELECT_TRANSITION
};
static AtiRegionSelectMode ati_region_select_mode = ATI_REGION_SELECT_NEWEST;
static bool ati_region_select_valid = true;
static void ati_region_point_init()
{
	const char *value = getenv("NS_M18_RAGE128PS_FRAME_REGION_POINT");
	const char *select = getenv("NS_M18_RAGE128PS_FRAME_REGION_SELECT");
	if (value != NULL && *value != '\0') {
		unsigned x = 0u, y = 0u;
		char extra = '\0';
		if (sscanf(value, "%u,%u%c", &x, &y, &extra) != 2 ||
		    x >= 640u || y >= 480u) {
			ati_region_point_valid = false;
			ati_region_point_x = UINT32_MAX;
			ati_region_point_y = UINT32_MAX;
		}
		else {
			ati_region_point_x = (uint32_t)x;
			ati_region_point_y = (uint32_t)y;
		}
	}
	if (select != NULL && *select != '\0') {
		if (strcmp(select, "newest") == 0)
			ati_region_select_mode = ATI_REGION_SELECT_NEWEST;
		else if (strcmp(select, "transition") == 0)
			ati_region_select_mode = ATI_REGION_SELECT_TRANSITION;
		else
			ati_region_select_valid = false;
	}
	fprintf(stderr,
	    "[ATI-FRAME-REGION] point=%u,%u valid=%u source=%s select=%s select_valid=%u\n",
	    ati_region_point_x, ati_region_point_y,
	    ati_region_point_valid ? 1u : 0u,
	    value != NULL && *value != '\0' ? "env" : "default",
	    ati_region_select_mode == ATI_REGION_SELECT_TRANSITION
	        ? "transition" : "newest",
	    ati_region_select_valid ? 1u : 0u);
}

enum { ATI_REGION_PRIM_SLOTS = 64 };
static AtiPrecursorPrimEvidence ati_region_prim_ring[ATI_REGION_PRIM_SLOTS];
static uint64_t ati_region_prim_total = 0;
/* Each exact lifecycle copy consumes one complete point-writer interval. If
 * more entries arrive than the ring can retain, that interval is deliberately
 * unmeasured instead of silently selecting a convenient survivor. */
static uint64_t ati_region_window_start_total = 0;
static pthread_mutex_t ati_precursor_prim_mutex = PTHREAD_MUTEX_INITIALIZER;
/* Why a window failed is the useful signal; a single "unmeasured" total hides
 * whether the observer or the stream was at fault. */
enum AtiPrecursorVerdictReason {
	ATI_PRECURSOR_REASON_MEASURED = 0,
	ATI_PRECURSOR_REASON_NO_WINDOW,
	ATI_PRECURSOR_REASON_GAP,
	ATI_PRECURSOR_REASON_TARGET_ABSENT,
	ATI_PRECURSOR_REASON_TARGET_IDENTITY,
	ATI_PRECURSOR_REASON_SINK_EVIDENCE,
	ATI_PRECURSOR_REASON_TEXTURE_UNMEASURED,
	ATI_PRECURSOR_REASON_TARGET_MUTATED,
	ATI_PRECURSOR_REASONS
};
static const char *const ati_precursor_reason_names[ATI_PRECURSOR_REASONS] = {
	"measured", "no-window", "gap", "target-absent", "target-identity",
	"sink-evidence", "texture-unmeasured", "target-mutated"
};
struct AtiFrameLifecycleCopySlot {
	bool occupied;
	uint64_t serial, post_copy_hash;
	AtiRage128FrameLifecycleIdentity identity;
	AtiPrecursorPrimEvidence prim;
	uint64_t copy_source_bounds_hash;
	uint8_t precursor_reason;
	AtiPrecursorPrimEvidence region_prim;
	uint64_t region_copy_source_bounds_hash;
	uint32_t region_candidates, region_mutated, region_span_mutated;
	bool region_measured, region_window_complete;
	std::vector<uint8_t> bytes;
};
struct AtiFrameLifecycleRefresh {
	uint64_t generation;
	uint64_t copy_serial, post_copy_hash, scanout_hash;
	uint32_t status, stage_flags;
	AtiRage128FrameLifecycleIdentity identity;
	AtiPrecursorPrimEvidence prim;
	uint64_t copy_source_bounds_hash;
	uint8_t precursor_reason;
	AtiPrecursorPrimEvidence region_prim;
	uint64_t region_copy_source_bounds_hash;
	uint32_t region_candidates, region_mutated, region_span_mutated;
	bool region_measured, region_window_complete;
	uint32_t masks[ATI_FRAME_LIFECYCLE_DOWNSTREAM_STAGES];
	uint32_t decoded[ATI_FRAME_LIFECYCLE_DOWNSTREAM_STAGES][4];
	uint8_t vnc_gap_mask;
	uint32_t full_seen_mask, full_valid_mask, full_flags;
	uint32_t full_width[NS_ATI_FRAME_FULL_COUNT];
	uint32_t full_height[NS_ATI_FRAME_FULL_COUNT];
	uint64_t full_hash[NS_ATI_FRAME_FULL_COUNT];
	bool counted, point_counted;
};
static AtiFrameLifecycleCopySlot
	ati_frame_lifecycle_copies[ATI_FRAME_LIFECYCLE_COPY_SLOTS];
static AtiFrameLifecycleRefresh
	ati_frame_lifecycle_refresh[ATI_FRAME_LIFECYCLE_REFRESH_SLOTS];
static pthread_mutex_t ati_frame_lifecycle_mutex = PTHREAD_MUTEX_INITIALIZER;
static std::atomic<bool> ati_frame_lifecycle_points_ready(false);
static std::atomic<int> ati_frame_lifecycle_points[4][2];
static uint64_t ati_frame_lifecycle_copy_callbacks = 0;
static uint64_t ati_frame_lifecycle_copy_invalid = 0;
static uint64_t ati_frame_lifecycle_published = 0;
static uint64_t ati_frame_lifecycle_overwritten = 0;
static uint64_t ati_frame_lifecycle_ambiguous_records = 0;
static uint64_t ati_frame_lifecycle_scan_attempts = 0;
static uint64_t ati_frame_lifecycle_scan_nojoin = 0;
static uint64_t ati_frame_lifecycle_scan_ambiguous = 0;
static uint64_t ati_frame_lifecycle_joined = 0;
static uint64_t ati_frame_lifecycle_refresh_overwritten = 0;
static uint64_t ati_frame_lifecycle_terminal = 0;
static uint64_t ati_frame_lifecycle_complete = 0;
static uint64_t ati_frame_lifecycle_mismatch = 0;
static uint64_t ati_frame_lifecycle_conflict = 0;
static uint64_t ati_frame_lifecycle_point_conflict = 0;
static uint64_t ati_frame_lifecycle_point_complete = 0;
static uint64_t ati_frame_lifecycle_point_mismatch = 0;
static uint64_t ati_frame_lifecycle_vnc_generation_gap = 0;
static uint64_t ati_frame_lifecycle_full_seen[NS_ATI_FRAME_FULL_COUNT] = {};
static uint64_t ati_frame_lifecycle_full_valid[NS_ATI_FRAME_FULL_COUNT] = {};
static uint64_t ati_precursor_verdicts[ATI_PRECURSOR_REASONS] = {};
static bool ati_frame_lifecycle_first_evicted_valid = false;
static AtiFrameLifecycleRefresh ati_frame_lifecycle_first_evicted = {};
static pthread_once_t ati_frame_lifecycle_summary_once = PTHREAD_ONCE_INIT;

static bool ati_frame_lifecycle_enabled()
{
	const bool enabled = MachineEnvFlag("NS_M18_RAGE128PS_FRAME_LIFECYCLE") &&
	    MachineAtiRage128PsIdentityEnabled() &&
	    !MachineAtiR100IdentityEnabled();
	if (enabled)
		pthread_once(&ati_region_point_once, ati_region_point_init);
	return enabled;
}

static uint64_t ati_frame_lifecycle_hash(
	const uint8_t *bytes, uint64_t count)
{
	uint64_t hash = UINT64_C(14695981039346656037);
	for (uint64_t i = 0u; i < count; ++i) {
		hash ^= bytes[i];
		hash *= UINT64_C(1099511628211);
	}
	return hash;
}

/* Hash only the rows the primitive actually wrote, clipped to the written
 * column range. This is what makes "nothing unmeasured touched the frame
 * between the named primitive and the copy" falsifiable at a cost proportional
 * to the real draw rather than to the screen. */
static bool ati_precursor_raster_read(const uint8_t *vram,
	const AtiPrecursorPrimEvidence *e, uint64_t *hash, uint64_t *bytes,
	std::vector<uint8_t> *out)
{
	if (!e->raster_hashed || e->raster_pixel_bytes == 0u ||
	    e->raster_pitch_bytes == 0u || e->raster_max_x < e->raster_min_x ||
	    e->raster_max_y < e->raster_min_y)
		return false;
	const uint64_t row_bytes = (uint64_t)(e->raster_max_x - e->raster_min_x + 1u) *
	    e->raster_pixel_bytes;
	const uint64_t rows = (uint64_t)(e->raster_max_y - e->raster_min_y + 1u);
	if (row_bytes == 0u || row_bytes > ATI_PRECURSOR_RASTER_BYTES_MAX / rows)
		return false;
	uint64_t digest = UINT64_C(14695981039346656037);
	uint64_t counted = 0u;
	if (out != NULL) {
		out->clear();
		out->reserve((size_t)(row_bytes * rows));
	}
	for (uint32_t y = e->raster_min_y; y <= e->raster_max_y; ++y) {
		const uint64_t start = (uint64_t)e->raster_base +
		    (uint64_t)y * e->raster_pitch_bytes +
		    (uint64_t)e->raster_min_x * e->raster_pixel_bytes;
		if (start + row_bytes > PCI_ATI_DISPLAY_APER_SIZE)
			return false;
		for (uint64_t i = 0u; i < row_bytes; ++i) {
			const uint8_t byte = vram[start + i];
			digest ^= byte;
			digest *= UINT64_C(1099511628211);
			if (out != NULL)
				out->push_back(byte);
		}
		counted += row_bytes;
	}
	*hash = digest;
	*bytes = counted;
	return true;
}

static uint64_t ati_frame_lifecycle_rgb_hash(const uint8_t *pixels,
	uint32_t row_bytes, uint32_t width, uint32_t height, uint32_t host_width,
	uint32_t host_height, uint32_t pixel_bytes)
{
	uint64_t hash = NSATIFrameLifecycleHashDimensions(host_width, host_height);
	for (uint32_t y = 0; y < host_height; ++y) {
		const uint32_t sy = (uint32_t)(((uint64_t)(2u * y + 1u) * height) /
		    (2u * host_height));
		for (uint32_t x = 0; x < host_width; ++x) {
			const uint32_t sx = (uint32_t)(((uint64_t)(2u * x + 1u) * width) /
			    (2u * host_width));
			const uint8_t *p = pixels + (uint64_t)sy * row_bytes + sx * pixel_bytes;
			uint8_t rgb[3];
			if (pixel_bytes == 4u) {
				rgb[0] = p[1]; rgb[1] = p[2]; rgb[2] = p[3];
			} else {
				const uint16_t value = (uint16_t)((p[0] << 8) | p[1]);
				const uint8_t r5 = (uint8_t)((value >> 10) & 0x1fu);
				const uint8_t g5 = (uint8_t)((value >> 5) & 0x1fu);
				const uint8_t b5 = (uint8_t)(value & 0x1fu);
				rgb[0] = (uint8_t)((r5 << 3) | (r5 >> 2));
				rgb[1] = (uint8_t)((g5 << 3) | (g5 >> 2));
				rgb[2] = (uint8_t)((b5 << 3) | (b5 >> 2));
			}
			for (unsigned c = 0; c < 3; ++c) {
				hash ^= rgb[c];
				hash *= UINT64_C(1099511628211);
			}
		}
	}
	return hash;
}

static void ati_frame_lifecycle_summary();

static void ati_frame_lifecycle_register_summary_once()
{
	atexit(ati_frame_lifecycle_summary);
	fprintf(stderr, "[ATI-FRAME-LIFECYCLE] ARMED slots=4 relation=exact-bytes\n");
}

static void ati_frame_lifecycle_register_summary()
{
	/* Device and display threads can arm independently during startup. A plain
	 * bool races and can register the summary twice. */
	pthread_once(&ati_frame_lifecycle_summary_once,
	    ati_frame_lifecycle_register_summary_once);
}

/* Decide whether this copy's precursor window is measured. Every clause is a
 * property that was observed at execution time; failing any one of them makes
 * only this generation UNMEASURED and never downgrades another. */
static uint8_t ati_precursor_evaluate(
	const AtiRage128FrameLifecycleIdentity *identity, const uint8_t *vram,
	AtiPrecursorPrimEvidence *evidence, uint64_t *copy_source_bounds_hash)
{
	const AtiRage128FrameLifecyclePrecursor &window = identity->precursor;
	if (!window.valid)
		return ATI_PRECURSOR_REASON_NO_WINDOW;
	if (!window.gap_free)
		return ATI_PRECURSOR_REASON_GAP;
	if (!window.target_in_window || !window.target.valid)
		return ATI_PRECURSOR_REASON_TARGET_ABSENT;
	if (window.target.packet_seq != identity->target_packet_seq ||
	    window.target.generation != identity->target_generation ||
	    window.target.dst_base != identity->src_offset)
		return ATI_PRECURSOR_REASON_TARGET_IDENTITY;
	pthread_mutex_lock(&ati_precursor_prim_mutex);
	const AtiPrecursorPrimEvidence &retained = ati_precursor_prim_ring[
	    identity->target_packet_seq % ATI_PRECURSOR_PRIM_SLOTS];
	const bool retained_ok = retained.valid && retained.accepted &&
	    retained.packet_seq == identity->target_packet_seq;
	if (retained_ok)
		*evidence = retained;
	pthread_mutex_unlock(&ati_precursor_prim_mutex);
	if (!retained_ok || !evidence->raster_hashed)
		return ATI_PRECURSOR_REASON_SINK_EVIDENCE;
	/* Texture evidence must describe what the sampler actually read. Either the
	 * primitive sampled no texture — a real, recorded state — or every mip it
	 * selected by LOD was hashed live. Hashing an arbitrary base and calling
	 * that measured would overstate the evidence. */
	if (!evidence->texture_none &&
	    (!evidence->texture_source_hashed ||
	     !evidence->texture_upload_joined ||
	     evidence->texture_upload_seq == 0u ||
	     !evidence->texture_upload_range_hashed ||
	     !evidence->texture_upload_range_equal))
		return ATI_PRECURSOR_REASON_TEXTURE_UNMEASURED;
	/* The named primitive's own written span must still hold exactly what it
	 * left there; anything else means an unmeasured writer reached the frame
	 * between the target primitive and this copy. */
	uint64_t bytes = 0u;
	std::vector<uint8_t> now;
	if (!ati_precursor_raster_read(vram, evidence, copy_source_bounds_hash,
	        &bytes, &now) || bytes != evidence->raster_bytes ||
	    now.size() != evidence->raster_after.size())
		return ATI_PRECURSOR_REASON_SINK_EVIDENCE;
	/* Compare the retained bytes, not their 64-bit digests. "Unchanged" is a
	 * VERIFIED claim here, and hash equality would not support it. */
	if (memcmp(now.data(), evidence->raster_after.data(), now.size()) != 0)
		return ATI_PRECURSOR_REASON_TARGET_MUTATED;
	return ATI_PRECURSOR_REASON_MEASURED;
}

static bool ati_region_prim_evaluate(
	const AtiRage128FrameLifecycleIdentity *identity, const uint8_t *vram,
	AtiPrecursorPrimEvidence *selected, uint64_t *copy_source_bounds_hash,
	uint32_t *candidate_count, uint32_t *mutated_count,
	uint32_t *span_mutated_count, bool *window_complete)
{
	*candidate_count = 0u;
	*mutated_count = 0u;
	*span_mutated_count = 0u;
	if (!ati_region_point_valid || !ati_region_select_valid) {
		*window_complete = false;
		return false;
	}
	pthread_mutex_lock(&ati_precursor_prim_mutex);
	const uint64_t end = ati_region_prim_total;
	const uint64_t begin = ati_region_window_start_total;
	ati_region_window_start_total = end;
	*window_complete = end >= begin && end - begin <= ATI_REGION_PRIM_SLOTS;
	if (!*window_complete) {
		pthread_mutex_unlock(&ati_precursor_prim_mutex);
		return false;
	}
	bool latest_seen = false;
	bool latest_point_equal = false;
	AtiPrecursorPrimEvidence latest = {};
	uint64_t latest_hash = 0u;
	for (uint64_t ordinal = end; ordinal > begin; ) {
		--ordinal;
		const AtiPrecursorPrimEvidence &candidate =
		    ati_region_prim_ring[ordinal % ATI_REGION_PRIM_SLOTS];
		if (!candidate.valid || !candidate.accepted || !candidate.raster_hashed ||
		    candidate.target_dst_base != identity->src_offset ||
		    candidate.packet_seq >= identity->copy_packet_seq)
			continue;
		++*candidate_count;
		const uint64_t point_address = (uint64_t)candidate.raster_base +
		    (uint64_t)ati_region_point_y * candidate.raster_pitch_bytes +
		    (uint64_t)ati_region_point_x * candidate.raster_pixel_bytes;
		if (candidate.raster_pixel_bytes == 0u ||
		    point_address + candidate.raster_pixel_bytes >
		        PCI_ATI_DISPLAY_APER_SIZE) {
			++*mutated_count;
			continue;
		}
		uint32_t point_stored = 0u;
		for (uint32_t byte = 0u; byte < candidate.raster_pixel_bytes; ++byte)
			point_stored = (point_stored << 8u) | vram[point_address + byte];
		uint64_t bytes = 0u, hash = 0u;
		std::vector<uint8_t> now;
		const bool span_read = ati_precursor_raster_read(
		    vram, &candidate, &hash, &bytes, &now);
		const bool span_equal = span_read && bytes == candidate.raster_bytes &&
		    now.size() == candidate.raster_after.size() &&
		    memcmp(now.data(), candidate.raster_after.data(), now.size()) == 0;
		if (!span_equal)
			++*span_mutated_count;
		const bool point_equal = point_stored == candidate.target_pixel_stored;
		const bool changes_point_rgb = candidate.target_pixel_written &&
		    ((candidate.target_pixel_destination_rgba ^
		      candidate.target_pixel_output_rgba) & 0x00ffffffu) != 0u;
		const bool selected_mode_matches =
		    ati_region_select_mode == ATI_REGION_SELECT_NEWEST ||
		    (changes_point_rgb && point_equal);
		if (!latest_seen && selected_mode_matches) {
			/* The loop is newest-first over a complete interval. Menu layers
			 * commonly write the same point more than once, so the causal sink
			 * witness is the last observed writer. The opt-in transition mode
			 * skips later no-op overlays only when a writer changed RGB and its
			 * packed output still equals the exact copy-time pixel; this prevents
			 * an older coincidental color from being presented as the producer. */
			latest_seen = true;
			latest = candidate;
			latest.target_pixel_copy_stored = point_stored;
			latest.target_pixel_equal = point_equal;
			latest_point_equal = point_equal;
			latest_hash = hash;
		}
		if (!point_equal) {
			++*mutated_count;
			continue;
		}
	}
	pthread_mutex_unlock(&ati_precursor_prim_mutex);
	if (!latest_seen || !latest_point_equal)
		return false;
	*selected = latest;
	*copy_source_bounds_hash = latest_hash;
	return true;
}

static bool ati_frame_lifecycle_publish(
	const AtiRage128FrameLifecycleIdentity *identity)
{
	if (!ati_frame_lifecycle_enabled() || identity == NULL)
		return false;
	ati_frame_lifecycle_register_summary();
	pthread_mutex_lock(&ati_frame_lifecycle_mutex);
	ati_frame_lifecycle_copy_callbacks++;
	const bool shape = identity->copy_packet_seq != 0u &&
	    identity->target_packet_seq != 0u &&
	    identity->target_packet_seq < identity->copy_packet_seq &&
	    identity->target_generation != 0u && identity->src_offset != 0x00008000u &&
	    identity->dst_offset == 0x00008000u &&
	    identity->src_pitch_pixels == 640u &&
	    identity->dst_pitch_pixels == 640u &&
	    (identity->bytes_per_pixel == 2u || identity->bytes_per_pixel == 4u) &&
	    identity->width == 640u && identity->height == 480u;
	const uint64_t frame_bytes = (uint64_t)identity->width * identity->height *
	    identity->bytes_per_pixel;
	const uint64_t src_end = (uint64_t)identity->src_offset + frame_bytes;
	const uint64_t dst_end = (uint64_t)identity->dst_offset + frame_bytes;
	if (!shape || src_end > PCI_ATI_DISPLAY_APER_SIZE ||
	    dst_end > PCI_ATI_DISPLAY_APER_SIZE) {
		ati_frame_lifecycle_copy_invalid++;
		pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
		return false;
	}
	const uint8_t *vram =
	    (const uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	const uint8_t *source = vram + identity->src_offset;
	const uint8_t *destination = vram + identity->dst_offset;
	bool nonzero = false;
	for (uint64_t i = 0u; i < frame_bytes; ++i)
		nonzero |= source[i] != 0u;
	if (!nonzero || memcmp(source, destination, (size_t)frame_bytes) != 0) {
		ati_frame_lifecycle_copy_invalid++;
		pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
		return false;
	}
	const unsigned slot_index =
	    (unsigned)(ati_frame_lifecycle_published % ATI_FRAME_LIFECYCLE_COPY_SLOTS);
	AtiFrameLifecycleCopySlot &slot = ati_frame_lifecycle_copies[slot_index];
	if (slot.occupied)
		ati_frame_lifecycle_overwritten++;
	slot.bytes.assign(destination, destination + frame_bytes);
	slot.serial = ati_frame_lifecycle_published + 1u;
	slot.post_copy_hash = ati_frame_lifecycle_hash(
	    destination, frame_bytes);
	slot.identity = *identity;
	slot.prim = AtiPrecursorPrimEvidence();
	slot.copy_source_bounds_hash = 0u;
	slot.precursor_reason = ati_precursor_evaluate(identity, vram, &slot.prim,
	    &slot.copy_source_bounds_hash);
	slot.region_prim = AtiPrecursorPrimEvidence();
	slot.region_copy_source_bounds_hash = 0u;
	slot.region_measured = ati_region_prim_evaluate(identity, vram,
	    &slot.region_prim, &slot.region_copy_source_bounds_hash,
	    &slot.region_candidates, &slot.region_mutated,
	    &slot.region_span_mutated,
	    &slot.region_window_complete);
	ati_precursor_verdicts[slot.precursor_reason]++;
	slot.occupied = true;
	ati_frame_lifecycle_published++;
	pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
	return true;
}

static void ati_frame_lifecycle_scan_pre(uint64_t generation, uint32_t base,
	uint32_t row_bytes, uint32_t width, uint32_t height, uint32_t host_width,
	uint32_t host_height, uint32_t pixel_size, bool indexed,
	const uint8_t *pixels, uint64_t source_bytes)
{
	if (!ati_frame_lifecycle_enabled() || generation == 0u || pixels == NULL)
		return;
	ati_frame_lifecycle_register_summary();
	const uint32_t pixel_bytes = pixel_size == 16u ? 2u :
	    pixel_size == 32u ? 4u : 0u;
	uint64_t canonical = UINT64_MAX;
	if (base >= PCI_ATI_DISPLAY_APER1_BASE &&
	    base < PCI_ATI_DISPLAY_APER1_BASE + PCI_ATI_DISPLAY_APER_SIZE)
		canonical = (uint64_t)base - PCI_ATI_DISPLAY_APER1_BASE;
	else if (base >= PCI_ATI_DISPLAY_BAR0_BASE &&
	    base < PCI_ATI_DISPLAY_BAR0_BASE + PCI_ATI_DISPLAY_APER_SIZE)
		canonical = (uint64_t)base - PCI_ATI_DISPLAY_BAR0_BASE;
	if (indexed || pixel_bytes == 0u || canonical != 0x00008000u ||
	    width != 640u || height != 480u || row_bytes != width * pixel_bytes ||
	    source_bytes != (uint64_t)row_bytes * height || host_width == 0u ||
	    host_height == 0u)
		return;
	const uint64_t scanout_hash = ati_frame_lifecycle_hash(pixels, source_bytes);
	/* Hash the complete nearest-scaled RGB image that SDL will receive. The raw
	 * byte hash above binds the copy; this canonical hash compares render stages. */
	const uint64_t full_hash = ati_frame_lifecycle_rgb_hash(pixels, row_bytes,
	    width, height, host_width, host_height, pixel_bytes);
	pthread_mutex_lock(&ati_frame_lifecycle_mutex);
	ati_frame_lifecycle_scan_attempts++;
	AtiFrameLifecycleRefresh &refresh =
	    ati_frame_lifecycle_refresh[generation % ATI_FRAME_LIFECYCLE_REFRESH_SLOTS];
	if (refresh.generation != 0u &&
	    refresh.status == NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT &&
	    !refresh.counted) {
		ati_frame_lifecycle_refresh_overwritten++;
		/* Preserve one bounded witness before the ring reuses its slot. Without
		 * it, terminal=0 says only that coverage failed, not which stage vanished. */
		if (!ati_frame_lifecycle_first_evicted_valid) {
			ati_frame_lifecycle_first_evicted = refresh;
			ati_frame_lifecycle_first_evicted_valid = true;
		}
	}
	/* This row owns the retained raster byte vector. Assignment releases that
	 * storage correctly; memset would corrupt the vector object and leak or
	 * crash when a refresh-ring slot is reused. */
	refresh = AtiFrameLifecycleRefresh();
	refresh.generation = generation;
	refresh.status = NS_ATI_FRAME_LIFECYCLE_NOJOIN;
	refresh.scanout_hash = scanout_hash;
	unsigned matches[ATI_FRAME_LIFECYCLE_COPY_SLOTS] = {};
	unsigned match_count = 0u;
	for (unsigned i = 0u; i < ATI_FRAME_LIFECYCLE_COPY_SLOTS; ++i) {
		AtiFrameLifecycleCopySlot &slot = ati_frame_lifecycle_copies[i];
		if (slot.occupied && slot.identity.bytes_per_pixel == pixel_bytes &&
		    slot.bytes.size() == source_bytes &&
		    memcmp(slot.bytes.data(), pixels, (size_t)source_bytes) == 0)
			matches[match_count++] = i;
	}
	if (match_count == 0u) {
		ati_frame_lifecycle_scan_nojoin++;
		pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
		return;
	}
	if (match_count != 1u) {
		ati_frame_lifecycle_scan_ambiguous++;
		ati_frame_lifecycle_ambiguous_records += match_count;
		refresh.status = NS_ATI_FRAME_LIFECYCLE_AMBIGUOUS;
		for (unsigned i = 0u; i < match_count; ++i)
			ati_frame_lifecycle_copies[matches[i]].occupied = false;
		pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
		return;
	}
	AtiFrameLifecycleCopySlot &copy = ati_frame_lifecycle_copies[matches[0]];
	refresh.status = NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT;
	refresh.copy_serial = copy.serial;
	refresh.post_copy_hash = copy.post_copy_hash;
	refresh.identity = copy.identity;
	/* The precursor transfers only here, after the exact-byte unique join. A
	 * window that never reached a uniquely joined frame is not evidence about
	 * any displayed generation. */
	refresh.prim = copy.prim;
	refresh.copy_source_bounds_hash = copy.copy_source_bounds_hash;
	refresh.precursor_reason = copy.precursor_reason;
	refresh.region_prim = copy.region_prim;
	refresh.region_copy_source_bounds_hash = copy.region_copy_source_bounds_hash;
	refresh.region_candidates = copy.region_candidates;
	refresh.region_mutated = copy.region_mutated;
	refresh.region_span_mutated = copy.region_span_mutated;
	refresh.region_measured = copy.region_measured;
	refresh.region_window_complete = copy.region_window_complete;
	refresh.full_seen_mask = 1u << NS_ATI_FRAME_FULL_SCAN_PRE;
	refresh.full_valid_mask = refresh.full_seen_mask;
	refresh.full_width[NS_ATI_FRAME_FULL_SCAN_PRE] = host_width;
	refresh.full_height[NS_ATI_FRAME_FULL_SCAN_PRE] = host_height;
	refresh.full_hash[NS_ATI_FRAME_FULL_SCAN_PRE] = full_hash;
	ati_frame_lifecycle_full_seen[NS_ATI_FRAME_FULL_SCAN_PRE]++;
	ati_frame_lifecycle_full_valid[NS_ATI_FRAME_FULL_SCAN_PRE]++;
	copy.occupied = false;
	ati_frame_lifecycle_joined++;
	/* Fixed quartile samples let the existing SDL/VNC stage callbacks certify
	 * this joined generation without a second diagnostic coordinate protocol. */
	const int xs[4] = {(int)(host_width / 4u), (int)(3u * host_width / 4u),
	    (int)(host_width / 4u), (int)(3u * host_width / 4u)};
	const int ys[4] = {(int)(host_height / 4u), (int)(host_height / 4u),
	    (int)(3u * host_height / 4u), (int)(3u * host_height / 4u)};
	for (unsigned i = 0u; i < 4u; ++i) {
		ati_frame_lifecycle_points[i][0].store(xs[i], std::memory_order_relaxed);
		ati_frame_lifecycle_points[i][1].store(ys[i], std::memory_order_relaxed);
	}
	ati_frame_lifecycle_points_ready.store(true, std::memory_order_release);
	pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
}

static int ati_frame_lifecycle_stage_id(const char *stage)
{
	if (!stage) return -1;
	if (!strcmp(stage, "scan-post")) return 0;
	if (!strcmp(stage, "present-input")) return 1;
	if (!strcmp(stage, "vnc-snapshot")) return 2;
	if (!strcmp(stage, "vnc-framebuffer")) return 3;
	return -1;
}

static void ati_frame_lifecycle_stage(uint64_t generation, const char *stage,
	uint32_t valid_mask, const uint32_t decoded[4])
{
	if (!ati_frame_lifecycle_enabled() || generation == 0u || decoded == NULL)
		return;
	const int sid = ati_frame_lifecycle_stage_id(stage);
	if (sid < 0)
		return;
	pthread_mutex_lock(&ati_frame_lifecycle_mutex);
	AtiFrameLifecycleRefresh &refresh =
	    ati_frame_lifecycle_refresh[generation % ATI_FRAME_LIFECYCLE_REFRESH_SLOTS];
	if (refresh.generation != generation ||
	    refresh.status != NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT) {
		pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
		return;
	}
	valid_mask &= 0x0fu;
	const uint32_t duplicate = valid_mask & refresh.masks[sid];
	for (unsigned i = 0u; i < 4u; ++i) {
		if ((duplicate & (1u << i)) != 0u &&
		    refresh.decoded[sid][i] != (decoded[i] & 0x00ffffffu)) {
			ati_frame_lifecycle_point_conflict++;
			refresh.stage_flags |= NS_ATI_FRAME_LIFECYCLE_STAGE_CONFLICT;
		}
		if ((valid_mask & (1u << i)) != 0u) {
			refresh.decoded[sid][i] = decoded[i] & 0x00ffffffu;
			refresh.masks[sid] |= 1u << i;
		}
	}
	if (sid >= 2) {
		const uint8_t bit = (uint8_t)(1u << (sid - 2));
		for (unsigned i = 0u; i < ATI_FRAME_LIFECYCLE_REFRESH_SLOTS; ++i) {
			AtiFrameLifecycleRefresh &older = ati_frame_lifecycle_refresh[i];
			if (older.generation != 0u && older.generation < generation &&
			    older.status == NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT &&
			    !older.counted && (older.masks[sid] & 0x0fu) != 0x0fu &&
			    (older.vnc_gap_mask & bit) == 0u) {
				older.vnc_gap_mask |= bit;
				older.stage_flags |= NS_ATI_FRAME_LIFECYCLE_STAGE_VNC_GAP;
				ati_frame_lifecycle_vnc_generation_gap++;
			}
		}
	}
	/* Four fixed samples can catch ordering/conversion faults cheaply, but they
	 * cannot certify the unsampled frame. Finalize this legacy chain once and
	 * leave causal COMPLETE ownership with the five full-frame RGB hashes. */
	if (NSATIFrameLifecycleFinalizePoints(&refresh.point_counted,
	    &refresh.stage_flags, refresh.masks, refresh.decoded)) {
		if ((refresh.stage_flags & NS_ATI_FRAME_LIFECYCLE_STAGE_COMPLETE) != 0u)
			ati_frame_lifecycle_point_complete++;
		else
			ati_frame_lifecycle_point_mismatch++;
	}
	pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
}

extern "C" void NSATIFrameLifecycleFullStage(uint64 refresh_generation,
	uint32 stage, uint32 width, uint32 height, uint64 hash, bool valid)
{
	if (!ati_frame_lifecycle_enabled() || refresh_generation == 0u ||
	    stage >= NS_ATI_FRAME_FULL_COUNT)
		return;
	pthread_mutex_lock(&ati_frame_lifecycle_mutex);
	AtiFrameLifecycleRefresh &refresh = ati_frame_lifecycle_refresh[
	    refresh_generation % ATI_FRAME_LIFECYCLE_REFRESH_SLOTS];
	if (refresh.generation != refresh_generation ||
	    refresh.status != NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT) {
		pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
		return;
	}
	const uint32_t bit = 1u << stage;
	if ((refresh.full_seen_mask & bit) != 0u) {
		const bool old_valid = (refresh.full_valid_mask & bit) != 0u;
		if (old_valid != valid || (valid &&
		    (refresh.full_width[stage] != width ||
		     refresh.full_height[stage] != height ||
		     refresh.full_hash[stage] != hash))) {
			refresh.full_flags |= NS_ATI_FRAME_LIFECYCLE_STAGE_CONFLICT;
			ati_frame_lifecycle_conflict++;
		}
	} else {
		refresh.full_seen_mask |= bit;
		ati_frame_lifecycle_full_seen[stage]++;
		if (valid) {
			refresh.full_valid_mask |= bit;
			ati_frame_lifecycle_full_valid[stage]++;
			refresh.full_width[stage] = width;
			refresh.full_height[stage] = height;
			refresh.full_hash[stage] = hash;
		}
	}
	if (stage >= NS_ATI_FRAME_FULL_VNC_SNAPSHOT) {
		for (unsigned i = 0; i < ATI_FRAME_LIFECYCLE_REFRESH_SLOTS; ++i) {
			AtiFrameLifecycleRefresh &older = ati_frame_lifecycle_refresh[i];
			if (older.generation != 0u && older.generation < refresh_generation &&
			    older.status == NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT && !older.counted &&
			    (older.full_seen_mask & bit) == 0u &&
			    (older.full_flags & NS_ATI_FRAME_LIFECYCLE_STAGE_VNC_GAP) == 0u) {
				older.full_flags |= NS_ATI_FRAME_LIFECYCLE_STAGE_VNC_GAP;
				ati_frame_lifecycle_vnc_generation_gap++;
			}
		}
	}
	const uint32_t all = (1u << NS_ATI_FRAME_FULL_COUNT) - 1u;
	if (!refresh.counted && refresh.full_seen_mask == all) {
		bool same = refresh.full_valid_mask == all;
		for (uint32_t s = 1; same && s < NS_ATI_FRAME_FULL_COUNT; ++s)
			same = refresh.full_width[s] == refresh.full_width[0] &&
			    refresh.full_height[s] == refresh.full_height[0] &&
			    refresh.full_hash[s] == refresh.full_hash[0];
		ati_frame_lifecycle_terminal++;
		if (same && refresh.full_flags == 0u) {
			refresh.full_flags = NS_ATI_FRAME_LIFECYCLE_STAGE_COMPLETE;
			ati_frame_lifecycle_complete++;
		} else {
			refresh.full_flags |= NS_ATI_FRAME_LIFECYCLE_STAGE_MISMATCH;
			ati_frame_lifecycle_mismatch++;
		}
		refresh.counted = true;
	}
	pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
}

extern "C" bool NSATIFrameLifecycleLookup(
	uint64 refresh_generation, NSATIFrameLifecycleRecord *record)
{
	if (record == NULL)
		return false;
	memset(record, 0, sizeof(*record));
	/* ABI 3 adds the precursor window. Consumers that only read ABI-2 fields
	 * keep working; the new fields are zero when no window was measured. */
	record->abi_version = 3u;
	record->struct_size = sizeof(*record);
	record->refresh_generation = refresh_generation;
	record->status = NS_ATI_FRAME_LIFECYCLE_MISSING;
	if (!ati_frame_lifecycle_enabled() || refresh_generation == 0u)
		return false;
	pthread_mutex_lock(&ati_frame_lifecycle_mutex);
	const AtiFrameLifecycleRefresh &refresh = ati_frame_lifecycle_refresh[
	    refresh_generation % ATI_FRAME_LIFECYCLE_REFRESH_SLOTS];
	if (refresh.generation != refresh_generation) {
		pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
		return false;
	}
	record->status = refresh.status;
	record->copy_serial = refresh.copy_serial;
	record->copy_packet_seq = refresh.identity.copy_packet_seq;
	record->target_packet_seq = refresh.identity.target_packet_seq;
	record->target_generation = refresh.identity.target_generation;
	record->src_offset = refresh.identity.src_offset;
	record->src_pitch_pixels = refresh.identity.src_pitch_pixels;
	record->dst_offset = refresh.identity.dst_offset;
	record->dst_pitch_pixels = refresh.identity.dst_pitch_pixels;
	record->bytes_per_pixel = refresh.identity.bytes_per_pixel;
	record->width = refresh.identity.width;
	record->height = refresh.identity.height;
	record->post_copy_hash = refresh.post_copy_hash;
	record->scanout_hash = refresh.scanout_hash;
	record->stage_flags = refresh.stage_flags;
	record->full_stage_seen_mask = refresh.full_seen_mask;
	record->full_stage_valid_mask = refresh.full_valid_mask;
	record->full_stage_flags = refresh.full_flags;
	const AtiRage128FrameLifecyclePrecursor &window = refresh.identity.precursor;
	record->precursor_reason = refresh.precursor_reason;
	record->precursor_decisions = window.count;
	record->precursor_gap_free = window.gap_free ? 1u : 0u;
	record->precursor_target_in_window = window.target_in_window ? 1u : 0u;
	record->precursor_first_seq = window.first_seq;
	record->precursor_last_seq = window.last_seq;
	record->precursor_dropped_before = window.dropped_before;
	record->precursor_texture_upload_joined =
	    refresh.prim.texture_upload_joined ? 1u : 0u;
	record->precursor_texture_upload_seq = refresh.prim.texture_upload_seq;
	record->precursor_texture_hash = refresh.prim.texture_source_hash;
	record->precursor_texture_source_nonzero = refresh.prim.texture_source_nonzero;
	record->precursor_texture_upload_hash = refresh.prim.texture_upload_hash;
	record->precursor_texture_upload_range_hash =
	    refresh.prim.texture_upload_range_hash;
	record->precursor_texture_upload_range_nonzero =
	    refresh.prim.texture_upload_range_nonzero;
	record->precursor_texture_upload_range_equal =
	    refresh.prim.texture_upload_range_equal ? 1u : 0u;
	record->precursor_texture_upload_source_nonzero =
	    refresh.prim.texture_upload_source_nonzero;
	record->precursor_texture_upload_source_words =
	    refresh.prim.texture_upload_source_words;
	record->precursor_texture_upload_producer_kind =
	    refresh.prim.texture_upload_producer_kind;
	record->precursor_vertex_hash = window.target.vertex_word_hash;
	record->precursor_vertex_words = window.target.vertex_words;
	record->precursor_format = window.target.format;
	record->precursor_control = window.target.control;
	record->precursor_bounds_left = window.target.bounds_left;
	record->precursor_bounds_top = window.target.bounds_top;
	record->precursor_bounds_right = window.target.bounds_right;
	record->precursor_bounds_bottom = window.target.bounds_bottom;
	record->precursor_depth_covered = refresh.prim.fragments_covered;
	record->precursor_depth_written = refresh.prim.fragments_depth_written;
	record->precursor_triangles_clipped = refresh.prim.triangles_clipped;
	record->precursor_triangles_degenerate = refresh.prim.triangles_degenerate;
	record->precursor_triangles_rastered = refresh.prim.triangles_rastered;
	record->precursor_color_fragments = refresh.prim.fragments_color;
	record->precursor_texture_fragments = refresh.prim.texture_fragments;
	record->precursor_texture_mip_mask = refresh.prim.texture_mip_mask;
	record->precursor_texture_taps = refresh.prim.texture_taps;
	record->precursor_texture_taps_nonzero = refresh.prim.texture_taps_nonzero;
	record->precursor_texture_addr_min = refresh.prim.texture_addr_min;
	record->precursor_texture_addr_max = refresh.prim.texture_addr_max;
	record->precursor_texture_source_bytes = refresh.prim.texture_source_bytes;
	record->precursor_texture_none = refresh.prim.texture_none ? 1u : 0u;
	record->precursor_raster_left = refresh.prim.raster_min_x;
	record->precursor_raster_top = refresh.prim.raster_min_y;
	record->precursor_raster_right = refresh.prim.raster_max_x;
	record->precursor_raster_bottom = refresh.prim.raster_max_y;
	record->precursor_raster_bytes = refresh.prim.raster_bytes;
	record->precursor_raster_hash_after = refresh.prim.raster_hash_after;
	record->precursor_copy_source_bounds_hash = refresh.copy_source_bounds_hash;
	record->region_measured = refresh.region_measured ? 1u : 0u;
	record->region_window_complete = refresh.region_window_complete ? 1u : 0u;
	record->region_candidates = refresh.region_candidates;
	record->region_mutated = refresh.region_mutated;
	record->region_span_mutated = refresh.region_span_mutated;
	record->region_packet_seq = refresh.region_prim.packet_seq;
	record->region_raster_left = refresh.region_prim.raster_min_x;
	record->region_raster_top = refresh.region_prim.raster_min_y;
	record->region_raster_right = refresh.region_prim.raster_max_x;
	record->region_raster_bottom = refresh.region_prim.raster_max_y;
	record->region_raster_bytes = refresh.region_prim.raster_bytes;
	record->region_raster_hash_after = refresh.region_prim.raster_hash_after;
	record->region_copy_source_bounds_hash =
	    refresh.region_copy_source_bounds_hash;
	record->region_texture_taps = refresh.region_prim.texture_taps;
	record->region_texture_taps_nonzero =
	    refresh.region_prim.texture_taps_nonzero;
	record->region_texture_raw_hash = refresh.region_prim.texture_raw_hash;
	record->region_texture_raw_min = refresh.region_prim.texture_raw_min;
	record->region_texture_raw_max = refresh.region_prim.texture_raw_max;
	record->region_texture_addr_min = refresh.region_prim.texture_addr_min;
	record->region_texture_addr_max = refresh.region_prim.texture_addr_max;
	record->region_texture_source_bytes = refresh.region_prim.texture_source_bytes;
	record->region_texture_source_hash = refresh.region_prim.texture_source_hash;
	record->region_texture_source_nonzero =
	    refresh.region_prim.texture_source_nonzero;
	record->region_texture_upload_joined =
	    refresh.region_prim.texture_upload_joined ? 1u : 0u;
	record->region_texture_upload_seq = refresh.region_prim.texture_upload_seq;
	record->region_texture_upload_hash = refresh.region_prim.texture_upload_hash;
	record->region_output_rgb_hash = refresh.region_prim.output_rgb_hash;
	record->region_output_rgb_min = refresh.region_prim.output_rgb_min;
	record->region_output_rgb_max = refresh.region_prim.output_rgb_max;
	record->region_paired_texture_rgb_hash =
	    refresh.region_prim.paired_texture_rgb_hash;
	record->region_paired_texture_rgb_min =
	    refresh.region_prim.paired_texture_rgb_min;
	record->region_paired_texture_rgb_max =
	    refresh.region_prim.paired_texture_rgb_max;
	record->region_paired_color_fragments =
	    refresh.region_prim.paired_color_fragments;
	record->region_target_pixel_written =
	    refresh.region_prim.target_pixel_written ? 1u : 0u;
	record->region_target_pixel_texture_rgb =
	    refresh.region_prim.target_pixel_texture_rgb;
	record->region_target_pixel_output_rgb =
	    refresh.region_prim.target_pixel_output_rgb;
	record->region_target_pixel_stored =
	    refresh.region_prim.target_pixel_stored;
	record->region_target_pixel_copy_stored =
	    refresh.region_prim.target_pixel_copy_stored;
	record->region_target_pixel_equal =
	    refresh.region_prim.target_pixel_equal ? 1u : 0u;
	record->region_target_x = ati_region_point_x;
	record->region_target_y = ati_region_point_y;
	record->region_target_pixel_texture_rgba =
	    refresh.region_prim.target_pixel_texture_rgba;
	record->region_target_pixel_fragment_rgba =
	    refresh.region_prim.target_pixel_fragment_rgba;
	record->region_target_pixel_combined_rgba =
	    refresh.region_prim.target_pixel_combined_rgba;
	record->region_target_pixel_destination_rgba =
	    refresh.region_prim.target_pixel_destination_rgba;
	record->region_target_pixel_output_rgba =
	    refresh.region_prim.target_pixel_output_rgba;
	record->region_target_pixel_misc_3d_state =
	    refresh.region_prim.target_pixel_misc_3d_state;
	record->region_texture_mip_mask = refresh.region_prim.texture_mip_mask;
	record->region_format = refresh.region_prim.target_format;
	record->region_control = refresh.region_prim.target_control;
	record->region_tex_cntl = refresh.region_prim.target_tex_cntl;
	record->region_tex_combine = refresh.region_prim.target_tex_combine;
	record->region_tex_size_pitch = refresh.region_prim.target_tex_size_pitch;
	record->region_tex_format = refresh.region_prim.target_tex_format;
	record->region_global_tex_cntl = refresh.region_prim.target_global_tex_cntl;
	record->region_texture_status =
	    (refresh.region_prim.target_texture_requested ? 1u : 0u) |
	    (refresh.region_prim.target_texture_descriptor_valid ? 2u : 0u) |
	    (refresh.region_prim.target_texture_enabled ? 4u : 0u);
	record->region_upload_source_nonzero =
	    refresh.region_prim.texture_upload_source_nonzero;
	record->region_upload_source_words =
	    refresh.region_prim.texture_upload_source_words;
	record->region_upload_range_equal =
	    refresh.region_prim.texture_upload_range_equal ? 1u : 0u;
	for (unsigned i = 0; i < NS_ATI_FRAME_FULL_COUNT; ++i) {
		record->full_stage_width[i] = refresh.full_width[i];
		record->full_stage_height[i] = refresh.full_height[i];
		record->full_stage_hash[i] = refresh.full_hash[i];
	}
	for (unsigned i = 0u; i < ATI_FRAME_LIFECYCLE_DOWNSTREAM_STAGES; ++i) {
		record->stage_point_masks[i] = refresh.masks[i] & 0x0fu;
		if (record->stage_point_masks[i] == 0x0fu)
			record->stage_mask |= 1u << i;
	}
	pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
	/* NOJOIN and AMBIGUOUS are authentic measurements, but intentionally carry
	 * no packet identity. Returning the row lets the display hook say UNMEASURED
	 * without borrowing a neighboring unique frame. */
	return true;
}

static void ati_frame_lifecycle_summary()
{
	pthread_mutex_lock(&ati_frame_lifecycle_mutex);
	uint64_t copy_pending = 0u, downstream_pending = 0u;
	for (unsigned i = 0u; i < ATI_FRAME_LIFECYCLE_COPY_SLOTS; ++i)
		copy_pending += ati_frame_lifecycle_copies[i].occupied ? 1u : 0u;
	for (unsigned i = 0u; i < ATI_FRAME_LIFECYCLE_REFRESH_SLOTS; ++i)
		downstream_pending += ati_frame_lifecycle_refresh[i].generation != 0u &&
		    ati_frame_lifecycle_refresh[i].status ==
		        NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT &&
		    !ati_frame_lifecycle_refresh[i].counted ? 1u : 0u;
	const bool copy_conserves = ati_frame_lifecycle_published ==
	    ati_frame_lifecycle_joined + ati_frame_lifecycle_overwritten +
	    ati_frame_lifecycle_ambiguous_records + copy_pending;
	const bool scan_conserves = ati_frame_lifecycle_scan_attempts ==
	    ati_frame_lifecycle_joined + ati_frame_lifecycle_scan_nojoin +
	    ati_frame_lifecycle_scan_ambiguous;
	const bool downstream_conserves = ati_frame_lifecycle_joined ==
	    ati_frame_lifecycle_terminal + ati_frame_lifecycle_refresh_overwritten +
	    downstream_pending;
	const bool controls = ati_frame_lifecycle_published != 0u &&
	    ati_frame_lifecycle_joined != 0u && ati_frame_lifecycle_complete != 0u;
	const bool valid = controls && copy_conserves && scan_conserves &&
	    downstream_conserves &&
	    ati_frame_lifecycle_mismatch == 0u && ati_frame_lifecycle_conflict == 0u;
	fprintf(stderr,
	    "[ATI-FRAME-LIFECYCLE] SUMMARY copy=%llu invalid=%llu published=%llu "
	    "overwrite=%llu ambiguous-records=%llu pending=%llu scan=%llu joined=%llu "
	    "nojoin=%llu ambiguous=%llu terminal=%llu complete=%llu refresh-overwrite=%llu "
	    "downstream-pending=%llu mismatch=%llu conflict=%llu point-complete=%llu "
	    "point-mismatch=%llu point-conflict=%llu vnc-generation-gap=%llu "
	    "conserve=%u/%u/%u control=%u/%u/%u verdict=%s\n",
	    (unsigned long long)ati_frame_lifecycle_copy_callbacks,
	    (unsigned long long)ati_frame_lifecycle_copy_invalid,
	    (unsigned long long)ati_frame_lifecycle_published,
	    (unsigned long long)ati_frame_lifecycle_overwritten,
	    (unsigned long long)ati_frame_lifecycle_ambiguous_records,
	    (unsigned long long)copy_pending,
	    (unsigned long long)ati_frame_lifecycle_scan_attempts,
	    (unsigned long long)ati_frame_lifecycle_joined,
	    (unsigned long long)ati_frame_lifecycle_scan_nojoin,
	    (unsigned long long)ati_frame_lifecycle_scan_ambiguous,
	    (unsigned long long)ati_frame_lifecycle_terminal,
	    (unsigned long long)ati_frame_lifecycle_complete,
	    (unsigned long long)ati_frame_lifecycle_refresh_overwritten,
	    (unsigned long long)downstream_pending,
	    (unsigned long long)ati_frame_lifecycle_mismatch,
	    (unsigned long long)ati_frame_lifecycle_conflict,
	    (unsigned long long)ati_frame_lifecycle_point_complete,
	    (unsigned long long)ati_frame_lifecycle_point_mismatch,
	    (unsigned long long)ati_frame_lifecycle_point_conflict,
	    (unsigned long long)ati_frame_lifecycle_vnc_generation_gap,
	    copy_conserves ? 1u : 0u, scan_conserves ? 1u : 0u,
	    downstream_conserves ? 1u : 0u,
	    ati_frame_lifecycle_published ? 1u : 0u,
	    ati_frame_lifecycle_joined ? 1u : 0u,
	    ati_frame_lifecycle_complete ? 1u : 0u,
	    valid ? "VALID" : "INVALID");
	/* Report the precursor as its own conserved accounting. It must never move
	 * the lifecycle verdict: transport fidelity and packet-window coverage are
	 * different claims, and folding them would let one mask the other. */
	uint64_t precursor_total = 0u;
	for (unsigned i = 0; i < ATI_PRECURSOR_REASONS; ++i)
		precursor_total += ati_precursor_verdicts[i];
	fprintf(stderr,
	    "[ATI-FRAME-PRECURSOR] SUMMARY windows=%llu measured=%llu "
	    "conserve=%u prims-observed=%llu decisions=%u reasons={",
	    (unsigned long long)precursor_total,
	    (unsigned long long)ati_precursor_verdicts[
	        ATI_PRECURSOR_REASON_MEASURED],
	    precursor_total == ati_frame_lifecycle_published ? 1u : 0u,
	    (unsigned long long)ati_precursor_prim_total,
	    (unsigned)ATI_RAGE128_PRECURSOR_DECISIONS);
	for (unsigned i = 0; i < ATI_PRECURSOR_REASONS; ++i)
		fprintf(stderr, "%s%s=%llu", i ? "," : "",
		    ati_precursor_reason_names[i],
		    (unsigned long long)ati_precursor_verdicts[i]);
	fprintf(stderr, "}\n");
	fprintf(stderr,
	    "[ATI-FRAME-LIFECYCLE] FULL-STAGES seen=%llu/%llu/%llu/%llu/%llu "
	    "valid=%llu/%llu/%llu/%llu/%llu order=scan-pre,scan-post,present-input,vnc-snapshot,vnc-framebuffer\n",
	    (unsigned long long)ati_frame_lifecycle_full_seen[0],
	    (unsigned long long)ati_frame_lifecycle_full_seen[1],
	    (unsigned long long)ati_frame_lifecycle_full_seen[2],
	    (unsigned long long)ati_frame_lifecycle_full_seen[3],
	    (unsigned long long)ati_frame_lifecycle_full_seen[4],
	    (unsigned long long)ati_frame_lifecycle_full_valid[0],
	    (unsigned long long)ati_frame_lifecycle_full_valid[1],
	    (unsigned long long)ati_frame_lifecycle_full_valid[2],
	    (unsigned long long)ati_frame_lifecycle_full_valid[3],
	    (unsigned long long)ati_frame_lifecycle_full_valid[4]);
	const AtiFrameLifecycleRefresh *incomplete = NULL;
	const char *incomplete_source = NULL;
	if (ati_frame_lifecycle_first_evicted_valid) {
		incomplete = &ati_frame_lifecycle_first_evicted;
		incomplete_source = "evicted";
	} else {
		for (unsigned i = 0; i < ATI_FRAME_LIFECYCLE_REFRESH_SLOTS; ++i) {
			const AtiFrameLifecycleRefresh &candidate = ati_frame_lifecycle_refresh[i];
			if (candidate.generation != 0u &&
			    candidate.status == NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT &&
			    !candidate.counted) {
				incomplete = &candidate;
				incomplete_source = "pending";
				break;
			}
		}
	}
	if (incomplete) {
		fprintf(stderr,
		    "[ATI-FRAME-LIFECYCLE] FIRST-INCOMPLETE source=%s generation=%llu "
		    "seen=%02x valid=%02x flags=%02x "
		    "width=%u,%u,%u,%u,%u height=%u,%u,%u,%u,%u "
		    "hash=%016llx,%016llx,%016llx,%016llx,%016llx\n",
		    incomplete_source, (unsigned long long)incomplete->generation,
		    incomplete->full_seen_mask, incomplete->full_valid_mask,
		    incomplete->full_flags,
		    incomplete->full_width[0], incomplete->full_width[1],
		    incomplete->full_width[2], incomplete->full_width[3],
		    incomplete->full_width[4], incomplete->full_height[0],
		    incomplete->full_height[1], incomplete->full_height[2],
		    incomplete->full_height[3], incomplete->full_height[4],
		    (unsigned long long)incomplete->full_hash[0],
		    (unsigned long long)incomplete->full_hash[1],
		    (unsigned long long)incomplete->full_hash[2],
		    (unsigned long long)incomplete->full_hash[3],
		    (unsigned long long)incomplete->full_hash[4]);
	}
	pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
}

enum AtiWatchLoaderReject {
	ATI_WATCH_REJECT_DISABLED,
	ATI_WATCH_REJECT_FILE_ABSENT,
	ATI_WATCH_REJECT_PARSE,
	ATI_WATCH_REJECT_NONCE,
	ATI_WATCH_REJECT_ACTION,
	ATI_WATCH_REJECT_GEOMETRY,
	ATI_WATCH_REJECT_HASH,
	ATI_WATCH_REJECT_MODE,
	ATI_WATCH_REJECT_COUNT
};
static const char *ati_watch_reject_names[ATI_WATCH_REJECT_COUNT] = {
	"disabled", "file-absent", "parse", "nonce", "action", "geometry",
	"hash", "mode"
};
static std::atomic<uint64_t> ati_watch_scan_entries(0);
static std::atomic<uint64_t> ati_watch_loader_success(0);
static std::atomic<uint64_t> ati_watch_loader_rejects[ATI_WATCH_REJECT_COUNT];

static void ati_watch_count(std::atomic<uint64_t> &counter)
{
	/* Diagnostics are summary-only and saturating: a long-running guest cannot
	 * wrap a counter and manufacture a zero positive control. */
	uint64_t value = counter.load(std::memory_order_relaxed);
	while (value != UINT64_MAX && !counter.compare_exchange_weak(value, value + 1u,
	    std::memory_order_relaxed, std::memory_order_relaxed)) {}
}

static bool ati_watch_reject(AtiWatchLoaderReject reason)
{
	ati_watch_count(ati_watch_loader_rejects[reason]);
	return false;
}

static void ati_pixel_ledger_summary();

extern "C" bool ppc_interp_tracedb_status(uint64_t *sequence, uint64_t *hits);

static bool ati_pixel_ledger_enabled()
{
	static const bool enabled = []() {
		const char *v = getenv("NS_M18_ATI_WATCH_MANIFEST");
		const char *legacy = getenv("NS_M18_RAGE128_PIXEL_LEDGER");
		const bool on = (v && v[0] && v[0] != '0') ||
		    (legacy && legacy[0] && legacy[0] != '0');
		if (on) {
			fprintf(stderr, "[ATI-WATCH] ARMED manifest=run-screenshot-pending "
			        "limit=8192 verdict-default=UNKNOWN\n");
			if (!ati_pixel_ledger_summary_registered) {
				ati_pixel_ledger_summary_registered = true;
				atexit(ati_pixel_ledger_summary);
			}
		}
		return on;
	}();
	return enabled;
}

static uint64_t ati_watch_file_hash(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) return 0;
	/* Manifest ABI v1 names FNV-1a64, so use the standard 64-bit offset basis.
	 * A shortened decimal literal once made correct producer hashes fail closed. */
	uint64_t hash = UINT64_C(14695981039346656037);
	uint8_t buf[4096]; size_t count;
	while ((count = fread(buf, 1, sizeof(buf), f)) != 0)
		for (size_t i = 0; i < count; ++i) {
			hash ^= buf[i];
			hash *= UINT64_C(1099511628211);
		}
	const bool ok = !ferror(f);
	fclose(f);
	return ok ? hash : 0;
}

static bool ati_watch_r100_active()
{
	return ati_apertures_on && MachineAtiR100IdentityEnabled();
}

static void ati_watch_manifest_invalidate(const char *reason)
{
	const bool had_publication = ati_watch_manifest_published.exchange(
	    false, std::memory_order_acq_rel);
	const bool had_candidate = ati_watch_candidate_ready.exchange(
	    false, std::memory_order_acq_rel);
	const bool had_state = had_publication || had_candidate;
	if (had_state) {
		ati_watch_selection_consumed.store(true, std::memory_order_release);
		fprintf(stderr, "[ATI-WATCH] INVALIDATED reason=%s\n", reason);
	}
}

/* Loads the ATI watch manifest named by NS_M18_ATI_WATCH_MANIFEST. The file is
 * key=value TEXT, not JSON, and is written by an EXTERNAL SELECTOR while the
 * harness is paused -- see ss-rage128ps-game-census.py's
 * RAGE128PS_FINDER_WATCH_MANIFEST_WAITING barrier. Nothing in this process
 * creates it.
 *
 *   adapter=rage128            (r100-qd only when NS_EXPERIMENTAL_ATI_R100_IDENTITY)
 *   run_nonce=<hex>            must equal NS_M18_ATI_WATCH_RUN_NONCE, which must
 *                              be set and non-zero or this rejects NONCE
 *   close_action=<decimal>     must equal the live ati_repaint_close_action_id
 *   screenshot=<path>
 *   screenshot_hash_fnv1a64=<hex>   tools/ati-watch-hash.py of that exact file
 *   host=<W>x<H>, pixel_format=, row_bytes=, scanout_base=<hex>,
 *   mode_generation=<hex>      all as printed by [ATI-WATCH-MODE]
 *   point0..point3=<x>,<y>     all four required (mask 0x0f), inside host bounds
 *
 * ORDER OF DISCOVERY MATTERS, because every gate below rejects into the same
 * bland loader summary. `close_action` is the one that strands a careful
 * selector: it is published ONLY by the [ATI-REPAINT-APP] close-action= line,
 * which requires a Finder-only COMPLETE Command-W chord. If that observer never
 * fires the id stays 0, every manifest rejects ACTION no matter how exact its
 * pixels are, and the census still prints a healthy-looking all-zero census. A
 * run that shows [ATI-WATCH-MODE] but no [ATI-REPAINT-APP] cannot be rescued by
 * a better manifest -- fix the close edge first. */
static bool ati_pixel_ledger_load_points(uint32_t host_width, uint32_t host_height,
	uint32_t pixel_format, uint32_t row_bytes, uint32_t scanout_base,
	uint64_t mode_generation)
{
	if (ati_pixel_ledger_points_ready.load(std::memory_order_acquire)) {
		const bool same_mode = !ati_watch_r100_active() ||
		    (ati_watch_selection_pixel_format == pixel_format &&
		     ati_watch_selection_row_bytes == row_bytes &&
		     ati_watch_selection_scanout_base == scanout_base &&
		     ati_watch_selection_mode_generation == mode_generation);
		return same_mode ? true : ati_watch_reject(ATI_WATCH_REJECT_MODE);
	}
	const char *path = getenv("NS_M18_ATI_WATCH_MANIFEST");
	if (!path || !*path || !strcmp(path, "1"))
		path = getenv("NS_M18_RAGE128_PIXEL_POINTS_FILE");
	if (!path || !*path)
		return ati_watch_reject(ATI_WATCH_REJECT_DISABLED);
	FILE *f = fopen(path, "r");
	if (!f)
		return ati_watch_reject(ATI_WATCH_REJECT_FILE_ABSENT);
	int points[4][2] = {};
	char line[1024] = {};
	bool valid = fgets(line, sizeof(line), f) != NULL;
	const bool legacy = valid && strchr(line, '=') == NULL;
	rewind(f);
	uint32_t points_mask = 0, host_w = 0, host_h = 0;
	char adapter[32] = {}, selected_format[32] = {}, screenshot[512] = {};
	unsigned selected_row_bytes = 0, selected_scanout_base = 0;
	unsigned long long nonce = 0, close_action = 0, screenshot_hash = 0,
	    selected_mode_generation = 0;
	if (legacy) {
		for (unsigned i = 0; i < 4; ++i)
			valid = valid && fscanf(f, "%d,%d", &points[i][0], &points[i][1]) == 2;
	} else {
		while (valid && fgets(line, sizeof(line), f)) {
			unsigned index; int x, y;
			if (sscanf(line, "adapter=%31s", adapter) == 1) continue;
			if (sscanf(line, "run_nonce=%llx", &nonce) == 1) continue;
			if (sscanf(line, "close_action=%llu", &close_action) == 1) continue;
			if (sscanf(line, "screenshot_hash_fnv1a64=%llx", &screenshot_hash) == 1) continue;
			if (sscanf(line, "host=%ux%u", &host_w, &host_h) == 2) continue;
			if (sscanf(line, "pixel_format=%31s", selected_format) == 1) continue;
			if (sscanf(line, "row_bytes=%u", &selected_row_bytes) == 1) continue;
			if (sscanf(line, "scanout_base=%x", &selected_scanout_base) == 1) continue;
			if (sscanf(line, "mode_generation=%llx", &selected_mode_generation) == 1) continue;
			if (!strncmp(line, "screenshot=", 11)) {
				strncpy(screenshot, line + 11, sizeof(screenshot) - 1);
				screenshot[strcspn(screenshot, "\r\n")] = 0;
				continue;
			}
			if (sscanf(line, "point%u=%d,%d", &index, &x, &y) == 3 && index < 4u) {
				points[index][0] = x; points[index][1] = y;
				points_mask |= 1u << index;
			}
		}
		valid = valid && points_mask == 0x0fu;
	}
	fclose(f);
	if (!valid)
		return ati_watch_reject(ATI_WATCH_REJECT_PARSE);
	bool geometry_valid = true;
	for (unsigned i = 0; i < 4; ++i)
		geometry_valid = geometry_valid && points[i][0] >= 0 && points[i][1] >= 0 &&
		    (uint32_t)points[i][0] < host_width &&
		    (uint32_t)points[i][1] < host_height;
	const bool r100 = ati_watch_r100_active();
	if (r100) {
		const char *nonce_env = getenv("NS_M18_ATI_WATCH_RUN_NONCE");
		const uint64_t expected_nonce = nonce_env && *nonce_env
		    ? strtoull(nonce_env, NULL, 0) : 0;
		const uint64_t current_close = ati_repaint_close_action_id.load(
		    std::memory_order_acquire);
		/* R100 refuses the historical coordinate-only /tmp file. A screenshot
		 * hash is provenance, not a pixel oracle: raw guest values below are read
		 * only from the authenticated scanout snapshot. */
		if (legacy || strcmp(adapter, "r100-qd") || !screenshot[0])
			return ati_watch_reject(ATI_WATCH_REJECT_PARSE);
		if (expected_nonce == 0 || nonce != expected_nonce)
			return ati_watch_reject(ATI_WATCH_REJECT_NONCE);
		if (current_close == 0 || close_action != current_close)
			return ati_watch_reject(ATI_WATCH_REJECT_ACTION);
		if (!geometry_valid || host_w != host_width || host_h != host_height)
			return ati_watch_reject(ATI_WATCH_REJECT_GEOMETRY);
		const char *current_format = pixel_format == NS_ATI_WATCH_PIXEL_RGB555_BE
		    ? "rgb555-be" : pixel_format == NS_ATI_WATCH_PIXEL_XRGB8888_BE
		    ? "xrgb8888-be" : "invalid";
		if (strcmp(selected_format, current_format) ||
		    selected_row_bytes != row_bytes ||
		    selected_scanout_base != scanout_base ||
		    selected_mode_generation != mode_generation)
			return ati_watch_reject(ATI_WATCH_REJECT_MODE);
		if (screenshot_hash == 0 ||
		    ati_watch_file_hash(screenshot) != screenshot_hash)
			return ati_watch_reject(ATI_WATCH_REJECT_HASH);
	} else if (!legacy) {
		const char *nonce_env = getenv("NS_M18_ATI_WATCH_RUN_NONCE");
		const uint64_t expected_nonce = nonce_env && *nonce_env
		    ? strtoull(nonce_env, NULL, 0) : 0;
		const uint64_t current_close = ati_repaint_close_action_id.load(
		    std::memory_order_acquire);
		if (strcmp(adapter, "rage128") || !screenshot[0])
			return ati_watch_reject(ATI_WATCH_REJECT_PARSE);
		if (expected_nonce == 0 || nonce != expected_nonce)
			return ati_watch_reject(ATI_WATCH_REJECT_NONCE);
		if (current_close == 0 || close_action != current_close)
			return ati_watch_reject(ATI_WATCH_REJECT_ACTION);
		if (!geometry_valid || host_w != host_width || host_h != host_height)
			return ati_watch_reject(ATI_WATCH_REJECT_GEOMETRY);
		if (screenshot_hash == 0 ||
		    ati_watch_file_hash(screenshot) != screenshot_hash)
			return ati_watch_reject(ATI_WATCH_REJECT_HASH);
	} else if (!geometry_valid) {
		return ati_watch_reject(ATI_WATCH_REJECT_GEOMETRY);
	}
	for (unsigned i = 0; i < 4; ++i) {
		ati_pixel_ledger_host_points[i][0] = points[i][0];
		ati_pixel_ledger_host_points[i][1] = points[i][1];
	}
	ati_watch_selection_nonce = nonce;
	ati_watch_selection_close_action = close_action;
	ati_watch_selection_screenshot_hash = screenshot_hash;
	ati_watch_selection_pixel_format = pixel_format;
	ati_watch_selection_row_bytes = row_bytes;
	ati_watch_selection_scanout_base = scanout_base;
	ati_watch_selection_mode_generation = mode_generation;
	ati_watch_selection_authenticated = !legacy;
	strncpy(ati_watch_selection_screenshot, screenshot,
	    sizeof(ati_watch_selection_screenshot) - 1);
	/* The release publishes coordinates written from the persisted screenshot
	 * selection before presenter/VNC readers are allowed to sample them. */
	ati_pixel_ledger_points_ready.store(true, std::memory_order_release);
	ati_watch_count(ati_watch_loader_success);
	fprintf(stderr, "[RAGE128-PIXEL] POINTS source=run-screenshot file=%s "
	        "host=%d,%d;%d,%d;%d,%d;%d,%d\n", path,
	        points[0][0], points[0][1], points[1][0], points[1][1],
	        points[2][0], points[2][1], points[3][0], points[3][1]);
	return true;
}

static bool ati_pixel_ledger_line()
{
	if (ati_pixel_ledger_lines.fetch_add(1, std::memory_order_relaxed) < 8192u)
		return true;
	ati_pixel_ledger_dropped.fetch_add(1, std::memory_order_relaxed);
	return false;
}

extern "C" bool NSATIWatchManifestSnapshot(NSATIWatchManifest *manifest)
{
	return NSATIWatchCausalSnapshot(manifest, NULL);
}

extern "C" bool NSATIWatchEvidenceSnapshot(NSATIWatchEvidence *evidence)
{
	return NSATIWatchCausalSnapshot(NULL, evidence);
}

extern "C" bool NSATIWatchCausalSnapshot(NSATIWatchManifest *manifest,
	NSATIWatchEvidence *evidence)
{
	if ((!manifest && !evidence) ||
	    !ati_watch_manifest_published.load(std::memory_order_acquire))
		return false;
	pthread_mutex_lock(&ati_watch_manifest_mutex);
	const bool current = ati_watch_manifest_published.load(std::memory_order_relaxed) &&
	    ati_repaint_action_id.load(std::memory_order_acquire) ==
	        ati_watch_manifest.close_action;
	/* Return the immutable frame and its private causal boundary under one lock.
	 * Separate snapshots could pair evidence from an invalidated action with an
	 * otherwise authentic manifest and create a narrow false-current window. */
	if (current) {
		if (manifest) *manifest = ati_watch_manifest;
		if (evidence) *evidence = ati_watch_evidence;
	}
	pthread_mutex_unlock(&ati_watch_manifest_mutex);
	if (!current) ati_watch_manifest_invalidate("action-changed");
	return current;
}

extern "C" bool NSATIWatchManifestPoint(unsigned index, int *x, int *y)
{
	if (index >= 4u || x == NULL || y == NULL)
		return false;
	if (!ati_pixel_ledger_enabled()) {
		if (!ati_frame_lifecycle_enabled() ||
		    !ati_frame_lifecycle_points_ready.load(std::memory_order_acquire))
			return false;
		*x = ati_frame_lifecycle_points[index][0].load(std::memory_order_relaxed);
		*y = ati_frame_lifecycle_points[index][1].load(std::memory_order_relaxed);
		return true;
	}
	/* Presenter/VNC run before ATI takeover too. Do not enroll those generations
	 * until scan-pre has published an exact source mapping; they can never have
	 * a matching native scan stage and would manufacture incompleteness. */
	if (!ati_pixel_ledger_points_ready.load(std::memory_order_acquire) ||
	    ati_pixel_ledger_watch_offsets[index].load(std::memory_order_acquire) == 0u)
		return false;
	if (ati_watch_selection_authenticated) {
		if (ati_watch_candidate_ready.load(std::memory_order_acquire)) {
			pthread_mutex_lock(&ati_watch_manifest_mutex);
			const uint64_t close_action = ati_watch_candidate.close_action;
			pthread_mutex_unlock(&ati_watch_manifest_mutex);
			if (ati_repaint_action_id.load(std::memory_order_acquire) != close_action) {
				ati_watch_manifest_invalidate("action-changed-before-publication");
				return false;
			}
		} else {
			NSATIWatchManifest snapshot;
			if (!NSATIWatchManifestSnapshot(&snapshot) ||
			    !(snapshot.valid_mask & (1u << index)))
				return false;
		}
	}
	*x = ati_pixel_ledger_host_points[index][0];
	*y = ati_pixel_ledger_host_points[index][1];
	return true;
}

extern "C" bool NSRage128PixelLedgerPoint(unsigned index, int *x, int *y)
{
	return NSATIWatchManifestPoint(index, x, y);
}

static int ati_pixel_ledger_stage_id(const char *stage)
{
	if (!stage) return -1;
	if (!strcmp(stage, "scan-pre")) return ATI_PIXEL_STAGE_SCAN_PRE;
	if (!strcmp(stage, "scan-post")) return ATI_PIXEL_STAGE_SCAN_POST;
	if (!strcmp(stage, "present-input")) return ATI_PIXEL_STAGE_PRESENT_INPUT;
	if (!strcmp(stage, "vnc-snapshot")) return ATI_PIXEL_STAGE_VNC_SNAPSHOT;
	if (!strcmp(stage, "vnc-framebuffer")) return ATI_PIXEL_STAGE_VNC_FRAMEBUFFER;
	return -1;
}

extern "C" void NSATIWatchManifestStage(uint64 generation,
	const char *stage, uint32 valid_mask, const uint32 raw[4],
	const uint32 decoded_xrgb[4])
{
	ati_frame_lifecycle_stage(generation, stage, valid_mask, decoded_xrgb);
	if (!ati_pixel_ledger_enabled() || generation == 0u || !raw || !decoded_xrgb)
		return;
	const int sid = ati_pixel_ledger_stage_id(stage);
	if (sid < 0)
		return;
	valid_mask &= 0x0fu;
	/* A caller with no point covered is a positive seam control, not evidence
	 * for this generation. Enrolling it would turn pre-takeover VNC traffic into
	 * hundreds of structurally impossible incomplete joins. */
	if (valid_mask == 0u)
		return;
	pthread_mutex_lock(&ati_pixel_ledger_mutex);
	AtiPixelLedgerGeneration &row = ati_pixel_ledger_generations[generation % 512u];
	if (row.generation != generation) {
		if (row.generation != 0u) {
			bool complete = true;
			for (unsigned s = 0; s < ATI_PIXEL_STAGE_COUNT; ++s)
				complete = complete && row.masks[s] == 0x0fu;
			if (!complete) ati_pixel_ledger_incomplete++;
		}
		memset(&row, 0, sizeof(row));
		row.generation = generation;
	}
	uint32_t new_mask = valid_mask & ~row.masks[sid];
	for (unsigned i = 0; i < 4; ++i) {
		if (!(valid_mask & (1u << i)) || (new_mask & (1u << i))) continue;
		if (row.raw[sid][i] != raw[i] ||
		    row.decoded[sid][i] != (decoded_xrgb[i] & 0x00ffffffu))
			ati_pixel_ledger_conflict++;
	}
	row.masks[sid] |= new_mask;
	for (unsigned i = 0; i < 4; ++i) {
		if (!(new_mask & (1u << i))) continue;
		row.raw[sid][i] = raw[i];
		row.decoded[sid][i] = decoded_xrgb[i] & 0x00ffffffu;
		if (ati_pixel_ledger_line())
			fprintf(stderr, "[RAGE128-PIXEL-STAGE] gen=%llu stage=%s watch=%u "
			        "host=%d,%d source=%u,%u off=[0x%08x,0x%08x) raw=%08x decoded-xrgb=%08x\n",
			        (unsigned long long)generation, stage, i,
			        ati_pixel_ledger_host_points[i][0], ati_pixel_ledger_host_points[i][1],
			        ati_pixel_ledger_source_x[i].load(std::memory_order_relaxed),
			        ati_pixel_ledger_source_y[i].load(std::memory_order_relaxed),
			        ati_pixel_ledger_watch_offsets[i].load(std::memory_order_relaxed),
			        ati_pixel_ledger_watch_offsets[i].load(std::memory_order_relaxed) + 4u,
			        raw[i], decoded_xrgb[i] & 0x00ffffffu);
	}
	bool complete = true;
	for (unsigned s = 0; s < ATI_PIXEL_STAGE_COUNT; ++s)
		complete = complete && row.masks[s] == 0x0fu;
	if (complete && !row.counted) {
		bool same = true;
		for (unsigned s = 1; s < ATI_PIXEL_STAGE_COUNT; ++s)
			for (unsigned i = 0; i < 4; ++i)
				same = same && row.decoded[s][i] == row.decoded[0][i];
		ati_pixel_ledger_complete++;
		if (!same) ati_pixel_ledger_mismatch++;
		/* Retain the completed row until ring eviction. Clearing it here would let
		 * an unchanged scan tick recreate and count the same generation again. */
		row.counted = true;
		/* Scan-pre owns guest-cell construction, but publication waits until the
		 * same generation and all four normalized pixels have crossed SDL and both
		 * VNC buffers. This prevents a plausible scan-only candidate becoming ABI. */
		if (same && ati_watch_candidate_ready.load(std::memory_order_acquire)) {
			pthread_mutex_lock(&ati_watch_manifest_mutex);
			bool candidate_valid = ati_watch_candidate_ready.load(
			    std::memory_order_relaxed) &&
			    ati_watch_candidate.refresh_generation == generation &&
			    ati_watch_candidate.valid_mask == 0x0fu &&
			    ati_repaint_action_id.load(std::memory_order_acquire) ==
			        ati_watch_candidate.close_action;
			for (unsigned i = 0; i < 4u && candidate_valid; ++i)
				candidate_valid = ati_watch_candidate.entries[i].normalized_xrgb ==
				    row.decoded[ATI_PIXEL_STAGE_SCAN_PRE][i];
			if (candidate_valid) {
				ati_watch_manifest = ati_watch_candidate;
				ati_watch_evidence = ati_watch_evidence_candidate;
				ati_watch_selection_consumed.store(true, std::memory_order_release);
				ati_watch_candidate_ready.store(false, std::memory_order_relaxed);
				ati_watch_manifest_published.store(true, std::memory_order_release);
				fprintf(stderr, "[ATI-WATCH] PUBLISHED abi=1 adapter=%s gen=%llu mode=%llu close=%llu nonce=%016llx mask=0f\n",
				    ati_watch_manifest.adapter == NS_ATI_WATCH_ADAPTER_R100_QD
				        ? "r100-qd" : "rage128",
				    (unsigned long long)generation,
				    (unsigned long long)ati_watch_manifest.mode_generation,
				    (unsigned long long)ati_watch_manifest.close_action,
				    (unsigned long long)ati_watch_manifest.run_nonce);
			}
			pthread_mutex_unlock(&ati_watch_manifest_mutex);
		}
	}
	pthread_mutex_unlock(&ati_pixel_ledger_mutex);
}

extern "C" void NSRage128PixelLedgerStage(uint64 generation,
	const char *stage, uint32 valid_mask, const uint32 raw[4],
	const uint32 decoded_xrgb[4])
{
	NSATIWatchManifestStage(generation, stage, valid_mask, raw, decoded_xrgb);
}

static void ati_pixel_ledger_summary()
{
	pthread_mutex_lock(&ati_pixel_ledger_mutex);
	for (unsigned i = 0; i < 512u; ++i) {
		if (!ati_pixel_ledger_generations[i].generation) continue;
		bool complete = true;
		for (unsigned s = 0; s < ATI_PIXEL_STAGE_COUNT; ++s)
			complete = complete && ati_pixel_ledger_generations[i].masks[s] == 0x0fu;
		if (!complete && !ati_pixel_ledger_generations[i].counted)
			ati_pixel_ledger_incomplete++;
	}
	const uint64_t dropped = ati_pixel_ledger_dropped.load(std::memory_order_relaxed);
	fprintf(stderr, "[RAGE128-PIXEL] SUMMARY joined=%llu mismatch=%llu incomplete=%llu "
	        "conflict=%llu dropped=%llu pipeline=%s causal=UNKNOWN writer-gaps=JIT-opcode/interpreter/3D\n",
	        (unsigned long long)ati_pixel_ledger_complete,
	        (unsigned long long)ati_pixel_ledger_mismatch,
	        (unsigned long long)ati_pixel_ledger_incomplete,
	        (unsigned long long)ati_pixel_ledger_conflict,
	        (unsigned long long)dropped,
	        ati_pixel_ledger_complete && !ati_pixel_ledger_mismatch &&
	            !ati_pixel_ledger_incomplete && !ati_pixel_ledger_conflict &&
	            !dropped ? "VALID" : "INVALID");
	fprintf(stderr, "[ATI-WATCH-LOADER] SUMMARY scan-entry=%llu loaded=%llu",
	    (unsigned long long)ati_watch_scan_entries.load(std::memory_order_relaxed),
	    (unsigned long long)ati_watch_loader_success.load(std::memory_order_relaxed));
	for (unsigned i = 0; i < ATI_WATCH_REJECT_COUNT; ++i)
		fprintf(stderr, " reject-%s=%llu", ati_watch_reject_names[i],
		    (unsigned long long)ati_watch_loader_rejects[i].load(
		        std::memory_order_relaxed));
	fprintf(stderr, "\n");
	pthread_mutex_unlock(&ati_pixel_ledger_mutex);
}

static uint32_t ati_pixel_ledger_raw32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void ati_pixel_ledger_epoch(const char *domain, const char *detail)
{
	if (!ati_pixel_ledger_enabled())
		return;
	uint64_t jit_head = 0, jit_cap = 0, jit_overflow = 0, jit_generation = 0;
	uint64_t interp_seq = 0, interp_hits = 0;
	bool jit = false;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	jit = ppc_jit_tracedb_status(&jit_head, &jit_cap, &jit_overflow,
	    &jit_generation);
#endif
	const bool interp = ppc_interp_tracedb_status(&interp_seq, &interp_hits);
	const uint64_t obs = ati_pixel_ledger_observation_seq.fetch_add(
	    1u, std::memory_order_relaxed) + 1u;
	if (!ati_pixel_ledger_line())
		return;
	/* obs orders host probe execution only. Independent clock snapshots prevent
	 * it from being misread as a total order of guest stores and SDL refresh. */
	fprintf(stderr,
	        "[RAGE128-PIXEL-EPOCH] obs=%llu domain=%s detail=%s action=%llu "
	        "jit=%s:%llu/%llu+%llu interp=%s:%llu/%llu device=%llu "
	        "pm4-launch=%llu pm4-decision=%llu app=%s refresh=%llu vblank=%llu dropped=%llu\n",
	        (unsigned long long)obs, domain ? domain : "unknown",
	        detail ? detail : "unknown",
	        (unsigned long long)ati_repaint_action_id.load(std::memory_order_relaxed),
	        jit ? "ARMED" : "OFF", (unsigned long long)jit_head,
	        (unsigned long long)jit_cap, (unsigned long long)jit_overflow,
	        interp ? "ARMED" : "OFF", (unsigned long long)interp_seq,
	        (unsigned long long)interp_hits,
	        (unsigned long long)ati_pixel_ledger_device_seq.load(std::memory_order_relaxed),
	        (unsigned long long)newworld_machine.ati_rage128_probe().pm4_launches,
	        (unsigned long long)newworld_machine.ati_rage128_probe().pm4_paint_decision_seq,
	        ati_repaint_last_finder_title[0] ? ati_repaint_last_finder_title : "unknown",
	        (unsigned long long)ati_pixel_ledger_refresh_generation.load(std::memory_order_relaxed),
	        (unsigned long long)newworld_machine.ati_rage128_probe().vblank_ticks,
	        (unsigned long long)ati_pixel_ledger_dropped.load(std::memory_order_relaxed));
}

extern "C" void NSATIWatchManifestScanPre(
	uint64 generation, uint64 mode_generation, uint32 base, uint32 row_bytes, uint32 width,
	uint32 height, uint32 host_width, uint32 host_height,
	uint32 pixel_type, uint32 pixel_size, uint32 cmp_count,
	uint32 cmp_size, uint32 clut_seed, bool indexed, bool unchanged,
	const uint8 *pixels, uint64 source_bytes)
{
	/* The native scanout copy is the authoritative live surface geometry. Keep
	 * it independent of watch-manifest enablement so 3D bounds never fall back to
	 * the old 640x480 assumption when diagnostics are off. */
	ati_live_framebuffer_width.store(width, std::memory_order_release);
	ati_live_framebuffer_height.store(height, std::memory_order_release);
	ati_frame_lifecycle_scan_pre(generation, base, row_bytes, width, height,
	    host_width, host_height, pixel_size, indexed, pixels, source_bytes);
	if (!ati_pixel_ledger_enabled())
		return;
	uint64_t target_trace_head = 0, target_trace_capacity = 0,
	    target_trace_overflow = 0, target_trace_generation = 0;
	/* Snapshot the JIT store cursor at function entry. The caller has already
	 * copied the target scanout frame; sampling after cell decoding/logging would
	 * admit stores that raced after those immutable bytes were captured. */
	const bool target_trace_ready = ppc_jit_tracedb_status(&target_trace_head,
	    &target_trace_capacity, &target_trace_overflow,
	    &target_trace_generation) && target_trace_capacity &&
	    target_trace_head < target_trace_capacity && target_trace_overflow == 0u;
	ati_watch_count(ati_watch_scan_entries);
	if (pixels == NULL) {
		ati_watch_reject(ATI_WATCH_REJECT_DISABLED);
		return;
	}
	/* The conversion sink precedes manifest publication. Publish the live mode
	 * independently so its retained rows can later be rejected if a mode switch
	 * made an otherwise matching address/action stale. */
	ati_pixel_ledger_mode_generation.store(mode_generation,
	    std::memory_order_relaxed);
	const bool r100 = ati_watch_r100_active();
	const bool rgb555 = pixel_size == 16u && cmp_count == 3u && cmp_size == 5u;
	const bool xrgb8888 = pixel_size == 32u && cmp_count == 3u && cmp_size == 8u;
	const uint32_t pixel_bytes = rgb555 ? 2u : 4u;
	const uint32_t pixel_format = rgb555 ? NS_ATI_WATCH_PIXEL_RGB555_BE
	    : NS_ATI_WATCH_PIXEL_XRGB8888_BE;
	/* Adapter identity licenses the packing. Accepting a boot-time 32-bit PixMap
	 * as R100 RGB555 (or vice versa) would yield coherent-looking wrong cells.
	 * R100 stays the adapter across its measured RGB555 -> xRGB8888 takeover;
	 * format-specific cell rules below must not borrow Rage128 identity. */
	if (indexed || (r100 ? (!rgb555 && !xrgb8888) : !xrgb8888))
		return (void)ati_watch_reject(ATI_WATCH_REJECT_MODE);
	static uint32_t last_mode_format = 0, last_mode_row_bytes = 0,
	    last_mode_base = 0;
	static uint64_t last_mode_generation = 0;
	if (last_mode_format != pixel_format || last_mode_row_bytes != row_bytes ||
	    last_mode_base != base || last_mode_generation != mode_generation) {
		last_mode_format = pixel_format; last_mode_row_bytes = row_bytes;
		last_mode_base = base; last_mode_generation = mode_generation;
		fprintf(stderr, "[ATI-WATCH-MODE] adapter=%s pixel_format=%s base=%08x row_bytes=%u mode_generation=%016llx size=%ux%u\n",
		    r100 ? "r100-qd" : "rage128",
		    rgb555 ? "rgb555-be" : "xrgb8888-be", base, row_bytes,
		    (unsigned long long)mode_generation, width, height);
	}
	/* Points must come from this lifecycle's persisted post-close VNC frame.
	 * Until that file exists there is no licensed visible-to-guest join. */
	if (!ati_pixel_ledger_load_points(host_width, host_height, pixel_format,
	    row_bytes, base, mode_generation))
		return;
	/* If selection arrives after this generation was already converted and
	 * presented, scan-pre alone cannot be joined to its past downstream stages.
	 * Wait for the next changed snapshot rather than backfilling a partial row. */
	if (unchanged)
		return;
	uint64_t canonical_base;
	if (r100 && base >= PCI_ATI_R100_APER1_BASE &&
	    base < PCI_ATI_R100_APER1_BASE + PCI_ATI_R100_VRAM_SIZE)
		canonical_base = (uint64_t)base - PCI_ATI_R100_APER1_BASE;
	else if (base >= PCI_ATI_DISPLAY_APER1_BASE &&
	    base < PCI_ATI_DISPLAY_APER1_BASE + PCI_ATI_DISPLAY_APER_SIZE)
		canonical_base = (uint64_t)base - PCI_ATI_DISPLAY_APER1_BASE;
	else if (base >= PCI_ATI_DISPLAY_BAR0_BASE &&
	         base < PCI_ATI_DISPLAY_BAR0_BASE + PCI_ATI_DISPLAY_APER_SIZE)
		canonical_base = (uint64_t)base - PCI_ATI_DISPLAY_BAR0_BASE;
	else
		return (void)ati_watch_reject(ATI_WATCH_REJECT_MODE);
	ati_pixel_ledger_refresh_generation.store(generation, std::memory_order_relaxed);
	NSATIWatchManifest candidate = {};
	candidate.abi_version = 1u;
	candidate.struct_size = sizeof(candidate);
	candidate.adapter = r100 ? NS_ATI_WATCH_ADAPTER_R100_QD
	    : NS_ATI_WATCH_ADAPTER_RAGE128;
	candidate.pixel_format = pixel_format;
	candidate.vendor_id = 0x1002u;
	candidate.device_id = r100 ? PCI_ATI_R100_DISPLAY_DEVICE_ID
	    : (MachineAtiRage128PsIdentityEnabled()
	       ? PCI_ATI_RAGE128PF_DISPLAY_DEVICE_ID : PCI_ATI_DISPLAY_DEVICE_ID);
	strncpy(candidate.of_name, r100 ? "ATY,Rage6ag" :
	    (MachineAtiRage128PsIdentityEnabled()
	     ? "ATY,Rage128Ps" : "ATY,Rage128Pd"), sizeof(candidate.of_name) - 1);
	candidate.aperture_base = fb_aperture_base;
	candidate.aperture_bytes = fb_aperture_size;
	candidate.scanout_base = fb_scanout_base;
	candidate.scanout_extent_bytes = (uint32_t)source_bytes;
	candidate.pixmap_base = base;
	candidate.row_bytes = row_bytes;
	candidate.guest_width = width; candidate.guest_height = height;
	candidate.host_width = host_width; candidate.host_height = host_height;
	candidate.mode_generation = mode_generation;
	candidate.refresh_generation = generation;
	candidate.close_action = ati_repaint_close_action_id.load(std::memory_order_acquire);
	candidate.run_nonce = ati_watch_selection_nonce;
	candidate.screenshot_hash_fnv1a64 = ati_watch_selection_screenshot_hash;
	strncpy(candidate.screenshot_path, ati_watch_selection_screenshot,
	    sizeof(candidate.screenshot_path) - 1);
	uint32_t stage_raw[4] = {}, stage_decoded[4] = {}, valid_mask = 0;
	static uint64_t last_generation[4] = {};
	static uint32_t last_raw[4] = {};
	for (unsigned i = 0; i < 4; ++i) {
		if (!host_width || !host_height) continue;
		/* This is ati_nearest_source_coordinate()'s exact center-sampled
		 * nearest-neighbour contract. Using host coordinates as guest coordinates
		 * previously watched unrelated cells whenever 800x600 scaled to 640x480. */
		const uint32_t sx = (uint32_t)(((uint64_t)(2 * ati_pixel_ledger_host_points[i][0] + 1) * width) /
		    (2u * host_width));
		const uint32_t sy = (uint32_t)(((uint64_t)(2 * ati_pixel_ledger_host_points[i][1] + 1) * height) /
		    (2u * host_height));
		const uint64_t watch = canonical_base + (uint64_t)sy * row_bytes +
		    (uint64_t)sx * pixel_bytes;
		ati_pixel_ledger_watch_offsets[i].store((uint32_t)watch, std::memory_order_relaxed);
		ati_pixel_ledger_source_x[i].store(sx, std::memory_order_relaxed);
		ati_pixel_ledger_source_y[i].store(sy, std::memory_order_relaxed);
		const uint64_t aligned = watch & ~UINT64_C(3);
		if (watch < canonical_base || watch + pixel_bytes > canonical_base + source_bytes ||
		    aligned < canonical_base || aligned + 4u > canonical_base + source_bytes)
			continue;
		const uint32_t raw_cell = ati_pixel_ledger_raw32(
		    pixels + aligned - canonical_base);
		uint32_t decoded;
		if (rgb555) {
			const uint8_t *p = pixels + watch - canonical_base;
			const uint32_t raw15 = ((uint32_t)p[0] << 8) | p[1];
			const uint32_t red = (raw15 >> 10) & 31u;
			const uint32_t green = (raw15 >> 5) & 31u;
			const uint32_t blue = raw15 & 31u;
			decoded = ((red << 3 | red >> 2) << 16) |
			    ((green << 3 | green >> 2) << 8) | (blue << 3 | blue >> 2);
		} else {
			decoded = raw_cell & 0x00ffffffu;
		}
		stage_raw[i] = raw_cell;
		stage_decoded[i] = decoded;
		candidate.entries[i].host_x = ati_pixel_ledger_host_points[i][0];
		candidate.entries[i].host_y = ati_pixel_ledger_host_points[i][1];
		candidate.entries[i].source_x = sx; candidate.entries[i].source_y = sy;
		candidate.entries[i].pixel_addr = base + (uint32_t)(watch - canonical_base);
		candidate.entries[i].pixel_bytes = pixel_bytes;
		candidate.entries[i].aligned_cell_addr = base + (uint32_t)(aligned - canonical_base);
		candidate.entries[i].cell_lane = (uint32_t)(watch - aligned);
		candidate.entries[i].raw_guest_cell = raw_cell;
		candidate.entries[i].normalized_xrgb = decoded;
		valid_mask |= 1u << i;
		if (last_generation[i] == generation && last_raw[i] == raw_cell)
			continue;
		last_generation[i] = generation;
		last_raw[i] = raw_cell;
		const uint32_t bar0_raw = ati_pixel_ledger_raw32(
		    (const uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE) + watch);
		const uint32_t aper1_raw = ati_pixel_ledger_raw32(
		    (const uint8_t *)Mac2HostAddr(r100 ? PCI_ATI_R100_APER1_BASE
		                                      : PCI_ATI_DISPLAY_APER1_BASE) + watch);
		const uint64_t obs = ati_pixel_ledger_observation_seq.fetch_add(
		    1u, std::memory_order_relaxed) + 1u;
		if (!ati_pixel_ledger_line())
			continue;
		fprintf(stderr,
		        "[RAGE128-PIXEL-SCAN] obs=%llu gen=%llu watch=%u off=0x%08llx "
		        "host=%d,%d source=%u,%u raw=%08x decoded-xrgb=%08x alias-bar0=%08x alias-aper1=%08x "
		        "base=%08x pitch=%u size=%ux%u format=%u/%u/%u/%u "
		        "endian=%s clut=%s:%08x unchanged=%u\n",
		        (unsigned long long)obs, (unsigned long long)generation, i,
		        (unsigned long long)watch, ati_pixel_ledger_host_points[i][0],
		        ati_pixel_ledger_host_points[i][1], sx, sy, raw_cell, decoded, bar0_raw, aper1_raw,
		        base, row_bytes, width, height, pixel_type, pixel_size,
		        cmp_count, cmp_size, rgb555 ? "guest-be-rgb555" : "guest-be-xrgb",
		        indexed ? "indexed" : "none", clut_seed,
		        unchanged ? 1u : 0u);
	}
	candidate.valid_mask = valid_mask;
	if (ati_watch_manifest_published.load(std::memory_order_acquire) ||
	    ati_watch_candidate_ready.load(std::memory_order_acquire)) {
		NSATIWatchManifest old;
		pthread_mutex_lock(&ati_watch_manifest_mutex);
		old = ati_watch_manifest_published.load(std::memory_order_relaxed)
		    ? ati_watch_manifest : ati_watch_candidate;
		pthread_mutex_unlock(&ati_watch_manifest_mutex);
		if (
		    (old.mode_generation != mode_generation || old.pixmap_base != base ||
		     old.row_bytes != row_bytes || old.guest_width != width ||
		     old.guest_height != height || old.host_width != host_width ||
		     old.host_height != host_height || old.close_action != candidate.close_action))
			ati_watch_manifest_invalidate("mode-base-scale-action-changed");
	}
	if (valid_mask == 0x0fu && ati_watch_selection_authenticated &&
	    !ati_watch_selection_consumed.load(std::memory_order_acquire) &&
	    candidate.close_action != 0u) {
		NSATIWatchEvidence evidence = {};
		evidence.refresh_generation = generation;
		evidence.mode_generation = mode_generation;
		pthread_mutex_lock(&ati_repaint_app_mutex);
		evidence.close_action = ati_repaint_close_action_id.load(
		    std::memory_order_relaxed);
		evidence.close_chord_start_action = ati_repaint_close_chord_start.load(
		    std::memory_order_relaxed);
		evidence.close_chord_end_action = ati_repaint_close_chord_end.load(
		    std::memory_order_relaxed);
		pthread_mutex_unlock(&ati_repaint_app_mutex);
		evidence.jit_trace_head = target_trace_head;
		evidence.jit_trace_generation = target_trace_generation;
		const bool chord_ready = evidence.close_chord_start_action &&
		    evidence.close_chord_start_action <= evidence.close_chord_end_action &&
		    evidence.close_chord_end_action <= evidence.close_action &&
		    evidence.close_action == candidate.close_action;
		/* The scan cursor is the causal boundary. Publishing without it would let
		 * an action-matching store after the target frame masquerade as its writer. */
		if (!target_trace_ready || !chord_ready)
			return;
		pthread_mutex_lock(&ati_watch_manifest_mutex);
		ati_watch_candidate = candidate;
		ati_watch_evidence_candidate = evidence;
		ati_watch_candidate_ready.store(true, std::memory_order_release);
		pthread_mutex_unlock(&ati_watch_manifest_mutex);
		fprintf(stderr, "[ATI-WATCH] CANDIDATE adapter=%s gen=%llu close=%llu mask=%02x awaiting=SDL+VNC\n",
		    r100 ? "r100-qd" : "rage128", (unsigned long long)generation,
		    (unsigned long long)candidate.close_action, valid_mask);
	}
	NSATIWatchManifestStage(generation, "scan-pre", valid_mask,
	    stage_raw, stage_decoded);
}

extern "C" void NSRage128PixelLedgerScanPre(
	uint64 generation, uint32 base, uint32 row_bytes, uint32 width,
	uint32 height, uint32 host_width, uint32 host_height,
	uint32 pixel_type, uint32 pixel_size, uint32 cmp_count,
	uint32 cmp_size, uint32 clut_seed, bool indexed, bool unchanged,
	const uint8 *pixels, uint64 source_bytes)
{
	NSATIWatchManifestScanPre(generation, generation, base, row_bytes, width,
	    height, host_width, host_height, pixel_type, pixel_size, cmp_count,
	    cmp_size, clut_seed, indexed, unchanged, pixels, source_bytes);
}

extern "C" bool NSATIRepaintLedgerGetState(NSATIRepaintLedgerState *state)
{
	if (state == NULL)
		return false;
	memset(state, 0, sizeof(*state));
	state->enabled = ati_repaint_ledger_enabled;
	state->action_id = ati_repaint_action_id.load(std::memory_order_relaxed);
	state->boot_store_control = ati_repaint_boot_store_control.load(std::memory_order_relaxed);
	state->direct_window_started = ati_repaint_direct_window_started.load(std::memory_order_relaxed);
	state->close_action_id = ati_repaint_close_action_id.load(std::memory_order_relaxed);
	state->refresh_generation = ati_pixel_ledger_refresh_generation.load(std::memory_order_relaxed);
	state->mode_generation = ati_pixel_ledger_mode_generation.load(std::memory_order_relaxed);
	for (unsigned i = 0; i < 4u; i++)
		state->watch_offsets[i] = ati_pixel_ledger_watch_offsets[i].load(std::memory_order_relaxed);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	state->direct_covered = ppc_jit_tracedb_status(&state->jit_store_next,
	    &state->jit_store_capacity, &state->jit_store_overflow,
	    &state->jit_store_generation);
#endif
	return state->enabled;
}

extern "C" bool NSATIRepaintLedgerGenerationState(uint64 generation,
	uint32 decoded_xrgb[4])
{
	if (!ati_pixel_ledger_enabled() || !generation || decoded_xrgb == NULL)
		return false;
	pthread_mutex_lock(&ati_pixel_ledger_mutex);
	const AtiPixelLedgerGeneration &row = ati_pixel_ledger_generations[generation % 512u];
	bool valid = row.generation == generation;
	for (unsigned stage = 0; stage < ATI_PIXEL_STAGE_COUNT; stage++)
		valid = valid && row.masks[stage] == 0x0fu;
	for (unsigned watch = 0; watch < 4u && valid; watch++) {
		decoded_xrgb[watch] = row.decoded[ATI_PIXEL_STAGE_SCAN_PRE][watch];
		for (unsigned stage = 1; stage < ATI_PIXEL_STAGE_COUNT; stage++)
			valid = valid && row.decoded[stage][watch] == decoded_xrgb[watch];
	}
	pthread_mutex_unlock(&ati_pixel_ledger_mutex);
	return valid;
}

extern "C" void NSATIRepaintLedgerMarkAppState(const char *app, const char *title,
	uint32 window, uint32 ticks)
{
	if (!ati_repaint_ledger_enabled || app == NULL || title == NULL)
		return;
	const uint64_t action = ati_repaint_action_id.load(std::memory_order_relaxed);
	if (!strcmp(app, "Finder")) {
		pthread_mutex_lock(&ati_repaint_app_mutex);
		/* Cooperative Process Manager sampling exposes background Control Strip
		 * pseudo-windows between real Finder samples. They must not overwrite the
		 * prior Finder window or an authentic Sacrifice -> Desktop edge disappears. */
		const bool finder_state_changed = strcmp(title,
		        ati_repaint_last_finder_title) != 0 ||
		    window != ati_repaint_last_finder_window;
		const bool finder_transition = !strcmp(title, "Desktop") &&
		    !strcmp(ati_repaint_last_finder_title, "Sacrifice");
		/* A nonzero action is not a chord. Require the complete ordered Command-W
		 * sequence after the prior Finder sample and before this Desktop sample. */
		const bool complete_chord = ati_repaint_command_w_complete_start >
		        ati_repaint_last_finder_action &&
		    ati_repaint_command_w_complete_end >= ati_repaint_command_w_complete_start &&
		    ati_repaint_command_w_complete_end <= action;
		if (finder_transition && complete_chord) {
			ati_repaint_close_chord_start.store(
			    ati_repaint_command_w_complete_start, std::memory_order_release);
			ati_repaint_close_chord_end.store(
			    ati_repaint_command_w_complete_end, std::memory_order_release);
			ati_repaint_close_action_id.store(action, std::memory_order_relaxed);
			fprintf(stderr,
			    "[ATI-REPAINT-APP] close-action=%llu chord=%llu..%llu "
			    "prior-window=%08x current-window=%08x "
			    "prior-title=Sacrifice current-title=Desktop "
			    "prior-ticks=%u current-ticks=%u\n",
			    (unsigned long long)action,
			    (unsigned long long)ati_repaint_command_w_complete_start,
			    (unsigned long long)ati_repaint_command_w_complete_end,
			    ati_repaint_last_finder_window, window,
			    ati_repaint_last_finder_ticks, ticks);
			ati_repaint_command_w_complete_start = 0;
			ati_repaint_command_w_complete_end = 0;
		}
		/* Repeated Finder samples are scheduler observations, not transitions.
		 * Advancing their action/tick during W-down/up would move the Sacrifice
		 * anchor inside the chord and falsely reject an otherwise complete close. */
		if (finder_state_changed) {
			strncpy(ati_repaint_last_finder_title, title,
			    sizeof(ati_repaint_last_finder_title) - 1u);
			ati_repaint_last_finder_title[
			    sizeof(ati_repaint_last_finder_title) - 1u] = '\0';
			ati_repaint_last_finder_window = window;
			ati_repaint_last_finder_ticks = ticks;
			ati_repaint_last_finder_action = action;
		}
		pthread_mutex_unlock(&ati_repaint_app_mutex);
	}
	ati_pixel_ledger_epoch("app", title);
}

void NSATIRepaintLedgerMarkAction(const char *edge, uint32 detail)
{
	if (!ati_repaint_ledger_enabled)
		return;
	const uint64_t action = ati_repaint_action_id.fetch_add(
	    1u, std::memory_order_relaxed) + 1u;
	/* Classic virtual keycodes: W=0x0d, Command=0x37. Track the exact four
	 * ordered edges; partial chords and unrelated key traffic remain unlicensed. */
	pthread_mutex_lock(&ati_repaint_app_mutex);
	if (edge != NULL && !strcmp(edge, "key-down") && detail == 0x37u) {
		ati_repaint_command_down = true;
		ati_repaint_command_w_down = false;
		ati_repaint_command_w_up = false;
		ati_repaint_command_w_start = action;
	} else if (edge != NULL && !strcmp(edge, "key-down") && detail == 0x0du) {
		if (ati_repaint_command_down && !ati_repaint_command_w_down)
			ati_repaint_command_w_down = true;
		else
			ati_repaint_command_w_start = 0;
	} else if (edge != NULL && !strcmp(edge, "key-up") && detail == 0x0du) {
		if (ati_repaint_command_down && ati_repaint_command_w_down)
			ati_repaint_command_w_up = true;
		else
			ati_repaint_command_w_start = 0;
	} else if (edge != NULL && !strcmp(edge, "key-up") && detail == 0x37u) {
		if (ati_repaint_command_down && ati_repaint_command_w_down &&
		    ati_repaint_command_w_up && ati_repaint_command_w_start != 0u) {
			ati_repaint_command_w_complete_start = ati_repaint_command_w_start;
			ati_repaint_command_w_complete_end = action;
		}
		ati_repaint_command_down = false;
		ati_repaint_command_w_down = false;
		ati_repaint_command_w_up = false;
		ati_repaint_command_w_start = 0;
	} else if (edge != NULL && !strcmp(edge, "key-down") &&
	    ati_repaint_command_down) {
		ati_repaint_command_w_start = 0;
	}
	pthread_mutex_unlock(&ati_repaint_app_mutex);
	ati_pixel_ledger_epoch("action", edge);
	uint64_t head = 0, capacity = 0, overflow = 0, generation = 0;
	bool direct_covered = false;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	direct_covered = ppc_jit_tracedb_status(&head, &capacity, &overflow,
	    &generation);
#endif
	if (!ati_repaint_direct_window_started) {
		/* Boot is the direct-store positive control, not part of any input action.
		 * Report it before resetting the bounded ring; saturation still proves the
		 * seam fired, but cannot provide complete boot coverage. */
		fprintf(stderr,
		        "[ATI-REPAINT-DIRECT-CONTROL] stores=%llu result=%s "
		        "coverage=%s capacity=%llu overflow=%llu\n",
		        (unsigned long long)head,
		        direct_covered && head != 0u ? "FIRED" : "INVALID",
		        direct_covered && head < capacity && overflow == 0u
		            ? "COMPLETE" : "SATURATED",
		        (unsigned long long)capacity, (unsigned long long)overflow);
		ati_repaint_boot_store_control.store(direct_covered && head != 0u,
		    std::memory_order_relaxed);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		ati_repaint_direct_window_started = ppc_jit_tracedb_reset_window();
#endif
		head = 0u;
		overflow = 0u;
	}
	/* `head` is the exclusive end of the preceding action's exact JIT-store
	 * interval. A zero without an armed trace is explicitly INVALID rather than
	 * being reported as "no direct stores". A nonzero first boundary is the
	 * archived HALGrayPage direct-APER1 positive control when the configured
	 * region is the Rage128 visible surface. */
	fprintf(stderr,
	        "[ATI-REPAINT-ACTION] id=%llu edge=%s detail=0x%x "
	        "jit-store-next=%llu direct-coverage=%s capacity=%llu overflow=%llu\n",
	        (unsigned long long)action, edge ? edge : "unknown", detail,
	        (unsigned long long)head,
	        direct_covered && ati_repaint_direct_window_started &&
	                head < capacity && overflow == 0u
	            ? "VALID" : "INVALID",
	        (unsigned long long)capacity, (unsigned long long)overflow);
}

static void ati_repaint_paint_decision(
    void *, const AtiRage128PM4PaintDecision *event)
{
	ati_packet_pixmap_callbacks += ati_packet_pixmap_owner_enabled && event != NULL;
	ati_packet_pixmap_accepted += ati_packet_pixmap_owner_enabled && event != NULL &&
	    event->decision == 2u;
	if (ati_packet_pixmap_owner_enabled && event != NULL &&
	    event->decision == 2u && event->packet_words == 5u &&
	    event->state_valid == 3u && event->raw_valid == 7u &&
	    event->default_offset == 0x00008000u &&
	    event->default_pitch == 0x00000050u &&
	    event->header == 0xc0039100u && event->gui == 0x72f036d0u &&
	    event->color == 0x00ddddddu &&
	    event->first_rect_tl == 0x005e0079u &&
	    event->first_rect_br == 0x00610206u) {
		ati_packet_pixmap_targets++;
		/* MainDevice and gdPMap are published Toolbox ownership links, not
		 * offsets inferred from the paint or from the nearby converter object.
		 * Dereference only RAM-backed handles; this keeps a stale/partial chain
		 * INVALID instead of letting the diagnostic crash or nominate an owner. */
		const uint32_t main_handle = ReadMacInt32(0x08a4u);
		auto ram_range = [](uint32_t address, uint32_t bytes) {
			return address >= guest_min_valid_addr(RAMBase) && bytes <= RAMSize &&   // #1173: guest_ptr_bounds.h floor
			    (uint64_t)address + bytes <= (uint64_t)RAMBase + RAMSize;
		};
		const bool main_handle_valid = ram_range(main_handle, 4u);
		const uint32_t gdevice = main_handle_valid
		    ? ReadMacInt32(main_handle) : 0u;
		const bool gdevice_valid = ram_range(gdevice, 0x1au);
		const uint32_t pixmap_handle = gdevice_valid
		    ? ReadMacInt32(gdevice + 0x16u) : 0u;
		const bool pixmap_handle_valid = ram_range(pixmap_handle, 4u);
		const uint32_t pixmap = pixmap_handle_valid
		    ? ReadMacInt32(pixmap_handle) : 0u;
		const bool chain_valid = ram_range(pixmap, 50u);
		uint32_t base = 0u;
		uint16_t row_raw = 0u, row_bytes = 0u;
		int16_t top = 0, left = 0, bottom = 0, right = 0;
		uint16_t pixel_type = 0u, pixel_size = 0u;
		uint16_t cmp_count = 0u, cmp_size = 0u;
		if (chain_valid) {
			base = ReadMacInt32(pixmap);
			row_raw = ReadMacInt16(pixmap + 4u);
			row_bytes = row_raw & 0x3fffu;
			top = (int16_t)ReadMacInt16(pixmap + 6u);
			left = (int16_t)ReadMacInt16(pixmap + 8u);
			bottom = (int16_t)ReadMacInt16(pixmap + 10u);
			right = (int16_t)ReadMacInt16(pixmap + 12u);
			pixel_type = ReadMacInt16(pixmap + 30u);
			pixel_size = ReadMacInt16(pixmap + 32u);
			cmp_count = ReadMacInt16(pixmap + 34u);
			cmp_size = ReadMacInt16(pixmap + 36u);
		}
		const uint32_t packet_base = PCI_ATI_DISPLAY_APER1_BASE +
		    event->default_offset;
		const uint32_t packet_row_bytes = event->default_pitch * 8u * 4u;
		const int16_t rect_top = (int16_t)(event->first_rect_tl >> 16u);
		const int16_t rect_left = (int16_t)event->first_rect_tl;
		const int16_t rect_bottom = (int16_t)(event->first_rect_br >> 16u);
		const int16_t rect_right = (int16_t)event->first_rect_br;
		const bool surface_match = chain_valid &&
		    (row_raw & 0x8000u) != 0u && base == packet_base &&
		    row_bytes == packet_row_bytes && top <= rect_top &&
		    left <= rect_left && bottom >= rect_bottom && right >= rect_right;
		const bool format_match = pixel_type == 16u && pixel_size == 32u &&
		    cmp_count == 3u && cmp_size == 8u;
		const bool owner_match = surface_match && format_match;
		ati_packet_pixmap_chain_valid += chain_valid;
		ati_packet_pixmap_surface_matches += surface_match;
		ati_packet_pixmap_owner_matches += owner_match;
		if (owner_match) {
			if (ati_packet_pixmap_first_owner == 0u)
				ati_packet_pixmap_first_owner = pixmap;
			else if (ati_packet_pixmap_first_owner != pixmap)
				ati_packet_pixmap_owner_changes++;
		}
		if (ati_packet_pixmap_rows++ < 8u)
			fprintf(stderr,
			    "[RAGE128PS-PACKET-PIXMAP] target=%llu packet=%llu/%08x+%u "
			    "main=%08x gdevice=%08x pmhandle=%08x pixmap=%08x "
			    "chain=%u surface=%u format=%u owner=%u "
			    "packet-surface=%08x/%u pixmap-surface=%08x/%u "
			    "bounds=%d,%d-%d,%d pixel=%u/%u/%u/%u\n",
			    (unsigned long long)ati_packet_pixmap_targets,
			    (unsigned long long)event->packet_seq, event->indirect_offset,
			    event->cursor, main_handle, gdevice, pixmap_handle, pixmap,
			    chain_valid, surface_match, format_match, owner_match,
			    packet_base, packet_row_bytes, base, row_bytes,
			    left, top, right, bottom, pixel_type, pixel_size,
			    cmp_count, cmp_size);
	}
	const uint64_t action = ati_repaint_action_id.load(std::memory_order_relaxed);
	if (!ati_repaint_ledger_enabled || action == 0u || event == NULL)
		return;
	if (ati_repaint_decisions_emitted >= 512u) {
		ati_repaint_decisions_dropped++;
		return;
	}
	ati_repaint_decisions_emitted++;
	fprintf(stderr,
	        "[ATI-REPAINT-PM4] action=%llu seq=%llu launch=%llu decision=%c "
	        "packet-seq=%llu indoff=%08x cursor=%u header=%08x "
	        "reasons=0x%02x words=%u valid=%u raw=%u state=%08x/%08x "
	        "gui=%08x color=%08x first-rect=%08x/%08x "
	        "rects=%u union=%u,%u-%u,%u overlap=0x%x\n",
	        (unsigned long long)action, (unsigned long long)event->seq,
	        (unsigned long long)event->launch,
	        event->decision == 2u ? 'A' : 'R',
	        (unsigned long long)event->packet_seq, event->indirect_offset,
	        event->cursor, event->header, event->reasons,
	        event->packet_words, event->state_valid, event->raw_valid,
	        event->default_offset, event->default_pitch, event->gui, event->color,
	        event->first_rect_tl, event->first_rect_br,
	        event->rect_count, event->union_left, event->union_top,
	        event->union_right, event->union_bottom, event->artifact_overlap);
}

static void ati_repaint_ledger_report(void)
{
	if (ati_repaint_ledger_enabled)
		fprintf(stderr,
		        "[ATI-REPAINT] SUMMARY actions=%llu decisions-emitted=%llu "
		        "decisions-dropped=%llu pm4-coverage=%s\n",
		        (unsigned long long)ati_repaint_action_id.load(
		            std::memory_order_relaxed),
		        (unsigned long long)ati_repaint_decisions_emitted,
		        (unsigned long long)ati_repaint_decisions_dropped,
		        ati_repaint_action_id.load(std::memory_order_relaxed) != 0u &&
		                ati_repaint_decisions_emitted != 0u
		            ? "VALID" : "INVALID");
}

static void ati_packet_pixmap_owner_report(void)
{
	if (!ati_packet_pixmap_owner_enabled)
		return;
	const bool valid = ati_packet_pixmap_callbacks != 0u &&
	    ati_packet_pixmap_owner_config_valid &&
	    ati_packet_pixmap_accepted != 0u && ati_packet_pixmap_targets != 0u &&
	    ati_packet_pixmap_chain_valid == ati_packet_pixmap_targets &&
	    ati_packet_pixmap_surface_matches == ati_packet_pixmap_targets &&
	    ati_packet_pixmap_owner_matches == ati_packet_pixmap_targets &&
	    ati_packet_pixmap_first_owner != 0u &&
	    ati_packet_pixmap_owner_changes == 0u;
	fprintf(stderr,
	    "[RAGE128PS-PACKET-PIXMAP-SUMMARY] callbacks=%llu accepted=%llu "
	    "targets=%llu chain=%llu surface=%llu owner=%llu "
	    "owner-object=%08x owner-changes=%llu config=%u relation=%s "
	    "contract=MainDevice/GDevice/gdPMap+exact-surface-format\n",
	    (unsigned long long)ati_packet_pixmap_callbacks,
	    (unsigned long long)ati_packet_pixmap_accepted,
	    (unsigned long long)ati_packet_pixmap_targets,
	    (unsigned long long)ati_packet_pixmap_chain_valid,
	    (unsigned long long)ati_packet_pixmap_surface_matches,
	    (unsigned long long)ati_packet_pixmap_owner_matches,
	    ati_packet_pixmap_first_owner,
	    (unsigned long long)ati_packet_pixmap_owner_changes,
	    ati_packet_pixmap_owner_config_valid,
	    valid ? "VALID" : "INVALID");
}

/* ==========================================================================
 * #2403/#2509 NS_M18_GAP2_DEVICE_COHERENT (DEFAULT ON since 2026-10-18; =0 opts out):
 * bus-master DMA of a
 * guest-physical range inside the NK split's gap 2 uses the same storage as
 * blue's CPU stores (nk_gap2_device_view.h owns the rule and its limits).
 *
 * Technical: with NS_M18_NK_WINDOW_SPLIT=1 (the #1897/#2353 VM-off regime; since #3451
 * still the hybrid default outside Coherent VM-on scope) blue's DR=1 accesses to [0x01181000,0x01184000) go to
 * blue_backing2, while these callbacks served devices from NATMEM.  #2403
 * measured eight completed CPU stores of a valid PM4 packet at EA 01183000 in
 * the backing while the card's header reads at the same physical address
 * consumed other bytes; #2509's overrun map put 55/56 (v02.27) and 1/1
 * (v02.28) malformed headers inside gap 2.  Covered bus masters: the ATI
 * GART/PM4 reader and R100 scratch writeback, USB OHCI, and the ATA DBDMA
 * bridge - every callback that turns a device-supplied physical address into
 * a NATMEM pointer.  Covered: reads AND writes, so a DMA-in lands where blue
 * will read it.  Never a write-through: the physical gap is the NanoKernel's
 * live data, which the split protects.
 *
 * Plain: the graphics card (and USB, and disk DMA) now read and write the copy
 * of that 12 KiB that Mac OS actually uses.
 *
 * Values: unset or "1" = on; "0" = off, and every callback takes its original
 * path byte for byte (the only added cost is one load of the cached mode).
 * Anything else is refused with a receipt and keeps the default (on).
 *
 * Why default on: on the supported 9.2.2/v02.28 hybrid arm the golden Console
 * stage passed 9/9 with the flag vs 2/8 without (pre-registered ABBA A/B,
 * one-sided Fisher p=0.0023, #2403 comment 6247286019), and #2514's
 * e2e-ati-video A/B took gap-2 malformed PM4 packets from 72/72 to 0/73.
 * What that does NOT establish: VM-on or OldWorld behaviour;
 * "=0" restores the flat path exactly for bisecting any regression (it also
 * turns gap 1 off, below).  The windows are read
 * live per transfer, so a transfer before the split arms, or after it disarms,
 * is flat exactly as with the flag off.
 * NOT covered: VRAM/aperture paths (separate host memory, never a gap), host
 * C++ readers that are not bus masters, and anything the header lists.
 *
 * #2513 NS_M18_GAP1_DEVICE_COHERENT (sub-switch, only read while the gap-2
 * flag above is on): the same view for gap 1, the NK window ([0x00eff000,
 * 0x01000000) on v02.27/v02.28), backed by the split's blue_backing.
 * Technical: gap 1 uses the same DR=1 routing rule as gap 2 (both judged by
 * NkSplitRouteForGuest), and every modelled device address there still comes
 * from a blue driver's buffer, so the gap-2 argument carries over (header
 * comment).  With only gap 2 routed, #2514's T runs still consumed one IB at
 * PA 00ff1000 whose header word at 00ff101c read 18a5f74b from NATMEM.  A flat
 * DMA-in to gap 1 would also overwrite NanoKernel code, which the routed path
 * never touches.  Values (NkGap1DeviceModeParse): unset/"1" = routed through
 * blue_backing (DEFAULT since 2026-10-22, maintainer decision on #2513);
 * "count" = gap 1 served flat, byte for byte the #2514 behaviour, with every
 * device transfer that touches it counted and the diverged witness computed;
 * "0" = gap 1 flat with no witness at all (exactly #2514); anything else is
 * refused with a receipt and keeps the default (routed).  In "1" and "count"
 * the first transfer per device and direction prints a one-shot
 * "[GAP1-DEVCOH] first-access ... mode=on|count" line, and the exit summary
 * prints "[GAP1-DEVCOH] summary mode=on|count".
 * Why routed by default (was count, #2517, 2026-10-19): the count-mode census
 * of retained boots 2026-10-19..22 (#2513 comment 6335210233) found the ATI
 * card reading gap 1 in 3 of ~50 live golden-path boots (universal 9.2.2 x
 * ROM v02.28 x hybrid VM declined x the golden journey's fresh install
 * target), each one 4-byte read at pa=00ffd000 with all 4 bytes diverged
 * from blue_backing: the flat path handed the card NanoKernel bytes where
 * blue's driver had stored its own.  Exactly those 3 boots, and no other
 * boot reporting an ATI census, logged malformed=1 with a 26-dword
 * first_packet_overrun, the signature #2513 was opened for.  Plain: the card
 * was reading the NanoKernel's code instead of the graphics driver's buffer,
 * and the dropped graphics packet appeared only when that happened.
 * What that does NOT establish: that the diverged read IS the malformed
 * packet (NS_ATI_PM4_OVERRUN_MAP was not armed, so no IB address was
 * recorded), or that routing removes it.  No routed gap-1 read has been
 * observed yet (the 2026-10-18 routed runs saw no gap-1 touch), so the fix
 * stays UNVERIFIED until a boot logs "first-access ... mode=on" for gap 1
 * with malformed=0; if a routed read still shows malformed=1, storage
 * ownership is not the cause and "count" is the evidence-gathering fallback.
 * The witness costs, per device transfer, one acquire load and a range check;
 * per gap-1 transfer, a compare of its in-gap read bytes.
 * Why a separate switch rather than the gap-2 flag alone: gap 1 is ~1 MiB and
 * carries blue code and heap, so a one-binary control ("count" or "0") that
 * leaves gap 2 routed is worth one getenv.  What it does NOT establish: the
 * count sees only the four modelled bus-master callbacks, and only while the
 * split routes gap 1 (NS_M18_NK_WINDOW_SPLIT=1/data), so a zero from a run
 * without "live_gap1=<lo>" in the summary is UNMEASURED, not "no traffic";
 * that every gap-1 byte a device reads under "1" was written by blue's CPU
 * (host C++ outside an HLE scope stays physical for the CPU, census only,
 * #1882 design section 9); or VM-on behaviour.
 * ========================================================================== */
static bool ati_pm4_read_guest_le32(void *, uint32_t phys_addr,
                                    uint32_t *value)
{
	if (value == NULL || RAMBaseHost == NULL || RAMSize < 4u ||
	    phys_addr < RAMBase || phys_addr - RAMBase > RAMSize - 4u)
		return false;
	const uint8_t *p = RAMBaseHost + (phys_addr - RAMBase);
	/* Rage 128 consumes GART entries and command buffers as little-endian PCI
	 * data even though the guest CPU is big-endian. Assemble bytes explicitly
	 * so this observer describes the card's view on every host architecture. */
	*value = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	return true;
}

static bool ati_r100_write_guest_le32(void *, uint32_t phys_addr,
                                      uint32_t value)
{
	if (RAMBaseHost == NULL || RAMSize < 4u || phys_addr < RAMBase ||
	    phys_addr - RAMBase > RAMSize - 4u)
		return false;
	/* SCRATCH_SWAP=0 publishes the card's logical dword little-endian. The
	 * big-endian NDRV intentionally byte-swaps this memory shadow when reading
	 * it, so WriteMacInt32 would encode the wrong side of the PCI boundary. */
	uint8_t *p = RAMBaseHost + (phys_addr - RAMBase);
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
	return true;
}

static uint32_t ati_r100_swap_dword(uint32_t value, uint8_t mode)
{
	if (mode == 1u)
		return ((value & 0x00ff00ffu) << 8) |
		       ((value & 0xff00ff00u) >> 8);
	if (mode == 2u)
		return ((value & 0x000000ffu) << 24) |
		       ((value & 0x0000ff00u) << 8) |
		       ((value & 0x00ff0000u) >> 8) |
		       ((value & 0xff000000u) >> 24);
	return value;
}

static bool ati_r100_hostdata15(void *, uint32_t dst_offset,
                                uint32_t dst_pitch, uint16_t dst_x,
                                uint16_t dst_y, uint16_t width,
                                uint16_t height, const uint32_t *words,
                                uint32_t word_count, uint32_t write_mask,
                                uint8_t host_swap, uint8_t dst_endian)
{
	if (!ati_apertures_on || !fb_aperture_mapped || words == NULL ||
	    dst_offset != 0x01ffb000u || dst_pitch != 64u ||
	    dst_x != 0u || dst_y != 0u || width != 32u || height != 32u ||
	    word_count != 512u || write_mask != 0x7fff7fffu ||
	    host_swap != 1u || dst_endian != 1u ||
	    (uint64_t)dst_offset + (uint64_t)height * dst_pitch >
	        PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	/* M6 defines both mode-1 converters as AABBCCDD -> BBAADDCC. Model the
	 * two hardware stages explicitly even though they cancel for this packet,
	 * then apply DP_WRITE_MASK by reading the shared BAR0 backing first. This
	 * preserves each ARGB1555 high bit instead of replacing the cursor image
	 * with an unmasked host memcpy. */
	for (uint32_t row = 0; row < height; ++row) {
		uint8_t *dst = vram + dst_offset + (uint64_t)row * dst_pitch;
		for (uint32_t column = 0; column < width / 2u; ++column) {
			const uint32_t source = words[row * (width / 2u) + column];
			uint32_t output = ati_r100_swap_dword(source, host_swap);
			output = ati_r100_swap_dword(output, dst_endian);
			uint8_t *p = dst + column * 4u;
			const uint32_t old = (uint32_t)p[0] |
			    ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
			    ((uint32_t)p[3] << 24);
			const uint32_t merged = (old & ~write_mask) |
			    (output & write_mask);
			p[0] = (uint8_t)merged;
			p[1] = (uint8_t)(merged >> 8);
			p[2] = (uint8_t)(merged >> 16);
			p[3] = (uint8_t)(merged >> 24);
		}
	}
	return true;
}

struct AtiR100HiddenHashProbeState {
	bool enabled;
	/* The CP decoder recognizes four exact hidden producer descriptors. Mirror
	 * that cardinality here: dropping surface 3 from telemetry would make a real
	 * producer look absent and could incorrectly license a consumer executor. */
	uint64_t producer_crc[4];
	uint64_t producer_count[4];
	uint64_t consumer_count[4];
	bool dump_attempted[4];
	uint64_t emitted;
	uint64_t dropped;
	uint64_t box_emitted;
	uint64_t box_dropped;

	AtiR100HiddenHashProbeState()
	    : enabled(MachineEnvFlag("NS_R100_HIDDEN_HASH_PROBE")),
	      producer_crc{0, 0, 0, 0}, producer_count{0, 0, 0, 0},
	      consumer_count{0, 0, 0, 0},
	      dump_attempted{false, false, false, false},
	      emitted(0), dropped(0), box_emitted(0), box_dropped(0)
	{
		if (enabled)
			fprintf(stderr,
			        "[R100-HIDDEN-HASH] ARMED limit=256 box-limit=256 bytes=65536\n");
	}

	~AtiR100HiddenHashProbeState()
	{
		if (enabled)
			fprintf(stderr,
			        "[R100-HIDDEN-HASH] SUMMARY "
			        "prod=%llu/%llu/%llu/%llu cons=%llu/%llu/%llu/%llu "
			        "emitted=%llu dropped=%llu box-emitted=%llu box-dropped=%llu\n",
			        (unsigned long long)producer_count[0],
			        (unsigned long long)producer_count[1],
			        (unsigned long long)producer_count[2],
			        (unsigned long long)producer_count[3],
			        (unsigned long long)consumer_count[0],
			        (unsigned long long)consumer_count[1],
			        (unsigned long long)consumer_count[2],
			        (unsigned long long)consumer_count[3],
			        (unsigned long long)emitted,
			        (unsigned long long)dropped,
			        (unsigned long long)box_emitted,
			        (unsigned long long)box_dropped);
	}

	bool reserve_line()
	{
		/* A Finder close can issue more than 64 setup/restore records before the
		 * later write that reintroduces #863's two fragments. Keep the probe bounded,
		 * but retain that causal tail instead of making a silent cap look clean. */
		if (emitted < 256u) {
			++emitted;
			return true;
		}
		++dropped;
		return false;
	}

	bool reserve_box_line()
	{
		/* General consumer logging can saturate before Finder closes. Artifact-box
		 * hashes have a separate bounded budget so the causal tail remains visible
		 * without making either stream unbounded. */
		if (box_emitted < 256u) {
			++box_emitted;
			return true;
		}
		++box_dropped;
		return false;
	}
};

static AtiR100HiddenHashProbeState &ati_r100_hidden_hash_probe()
{
	static AtiR100HiddenHashProbeState probe;
	return probe;
}

static uint64_t ati_r100_hidden_surface_hash(const uint8_t *surface)
{
	uint64_t crc = 14695981039346656037ULL;
	for (uint32_t byte = 0; byte < 128u * 128u * 4u; ++byte) {
		crc ^= surface[byte];
		crc *= 1099511628211ULL;
	}
	return crc;
}

static uint64_t ati_r100_hidden_rect_hash(
    const uint8_t *surface, uint32_t pitch, uint16_t x, uint16_t y,
    uint16_t width, uint16_t height)
{
	uint64_t crc = 14695981039346656037ULL;
	for (uint32_t row = 0; row < height; ++row) {
		const uint8_t *p = surface + (uint64_t)(y + row) * pitch +
		    (uint32_t)x * 4u;
		for (uint32_t byte = 0; byte < (uint32_t)width * 4u; ++byte) {
			crc ^= p[byte];
			crc *= 1099511628211ULL;
		}
	}
	return crc;
}

struct AtiR100VisibleWriterProbeState {
	bool configured;
	bool enabled;
	bool rage128;
	bool armed;
	uint64_t attempts;
	uint64_t changes;
	uint64_t emitted;
	uint64_t dropped;
};

static AtiR100VisibleWriterProbeState ati_r100_visible_writer_state = {};

/* ATI execution callbacks run synchronously on the single emulation/MMIO
 * thread. The probe deliberately shares that serialization instead of taking
 * an SDL lock around guest VRAM: presentation locks do not own BAR0, and taking
 * one here would perturb the writer ordering this diagnostic is measuring. */

static void ati_r100_visible_writer_report(void)
{
	const AtiR100VisibleWriterProbeState &s = ati_r100_visible_writer_state;
	if (s.enabled)
		fprintf(stderr,
		        "[%s-VISIBLE-WRITER] SUMMARY attempts=%llu changes=%llu "
		        "emitted=%llu dropped=%llu\n",
		        s.rage128 ? "RAGE128" : "R100",
		        (unsigned long long)s.attempts,
		        (unsigned long long)s.changes,
		        (unsigned long long)s.emitted,
		        (unsigned long long)s.dropped);
}

class AtiR100VisibleWriterProbe {
public:
	AtiR100VisibleWriterProbe(const char *writer, uint32_t dst_offset,
	                         uint32_t dst_pitch, uint8_t bytes_per_pixel,
	                         uint32_t x, uint32_t y, uint32_t width,
	                         uint32_t height, uint32_t item_count = 1u)
	    : active(false)
	{
		AtiR100VisibleWriterProbeState &s = ati_r100_visible_writer_state;
		if (__builtin_expect(s.configured && !s.enabled, 1))
			return;
		this->writer = writer;
		this->dst_offset = dst_offset;
		this->dst_pitch = dst_pitch;
		this->bytes_per_pixel = bytes_per_pixel;
		this->x = x;
		this->y = y;
		this->width = width;
		this->height = height;
		this->item_count = item_count;
		this->before_a = 0;
		this->before_b = 0;
		this->box_pitch = 0;
		this->box_a_x = 0;
		this->box_a_y = 0;
		this->box_a_width = 0;
		this->box_a_height = 0;
		this->box_b_x = 0;
		this->box_b_y = 0;
		this->box_b_width = 0;
		this->box_b_height = 0;
		if (!s.configured) {
			s.configured = true;
			const char *r100_env = getenv("NS_R100_VISIBLE_WRITER_PROBE");
			const char *rage128_env = getenv("NS_RAGE128_VISIBLE_WRITER_PROBE");
			const bool r100_enabled =
			    r100_env && r100_env[0] && r100_env[0] != '0';
			const bool rage128_enabled =
			    rage128_env && rage128_env[0] && rage128_env[0] != '0';
			/* A writer trace is meaningful for exactly one measured framebuffer
			 * layout. Refuse an ambiguous dual request instead of labelling the same
			 * bytes as evidence for both adapters. */
			s.enabled = r100_enabled != rage128_enabled;
			s.rage128 = rage128_enabled;
			if (s.enabled)
				atexit(ati_r100_visible_writer_report);
		}
		const bool r100_identity =
		    MachineAtiR100IdentityEnabled();
		if (!s.enabled || s.rage128 == r100_identity ||
		    !ati_apertures_on || !fb_aperture_mapped)
			return;

		/* The hidden-copy sink briefly contains the correct pixels, but the next
		 * renderer snapshot does not. Compare at each host-writer boundary so a
		 * change names the overwriter. This never dirties or presents pixels; a
		 * scanout change without a line leaves four possibilities: a direct guest BAR
		 * store, an uninstrumented/asynchronous sink, or a callback whose intermediate
		 * change was restored before return. The fixed byte ranges are meaningful only
		 * for each adapter's measured BAR0+0x8000 source PixMap. Rage128 is an
		 * 800x600 source with 3328-byte rows nearest-scaled to the 640x480 host;
		 * hashing host coordinates at 2560 bytes/row falsely attributes unrelated
		 * source rows to a callback. */
		if (s.rage128) {
			/* The three-run pitch-0x68 soak left the released menu at x=30..172,
			 * y=16..248 and the post-close fragments near x=266, y=53..185 in
			 * the 640x480 host image. Transform those bounds by 800/640 and
			 * 600/480 before hashing the authentic source. */
			box_pitch = 3328u;
			box_a_x = 37u; box_a_y = 20u;
			box_a_width = 180u; box_a_height = 291u;
			box_b_x = 333u; box_b_y = 68u;
			box_b_width = 34u; box_b_height = 162u;
		} else {
			box_pitch = 2560u;
			box_a_x = 335u; box_a_y = 68u;
			box_a_width = 32u; box_a_height = 45u;
			box_b_x = 333u; box_b_y = 169u;
			box_b_width = 26u; box_b_height = 61u;
		}
		uint8_t *visible = (uint8_t *)Mac2HostAddr(
		    PCI_ATI_DISPLAY_BAR0_BASE) + 0x00008000u;
		before_a = ati_r100_hidden_rect_hash(
		    visible, box_pitch, box_a_x, box_a_y, box_a_width, box_a_height);
		before_b = ati_r100_hidden_rect_hash(
		    visible, box_pitch, box_b_x, box_b_y, box_b_width, box_b_height);
		s.attempts++;
		active = true;
		if (!s.armed) {
			s.armed = true;
			fprintf(stderr,
			        "[%s-VISIBLE-WRITER] ARMED pitch=%u boxA=(%u,%u %ux%u) "
			        "boxB=(%u,%u %ux%u) baselineA=%016llx "
			        "baselineB=%016llx\n",
			        s.rage128 ? "RAGE128" : "R100",
			        box_pitch,
			        box_a_x, box_a_y, box_a_width, box_a_height,
			        box_b_x, box_b_y, box_b_width, box_b_height,
			        (unsigned long long)before_a,
			        (unsigned long long)before_b);
		}
	}

	~AtiR100VisibleWriterProbe()
	{
		if (!active)
			return;
		uint8_t *visible = (uint8_t *)Mac2HostAddr(
		    PCI_ATI_DISPLAY_BAR0_BASE) + 0x00008000u;
		const uint64_t after_a = ati_r100_hidden_rect_hash(
		    visible, box_pitch, box_a_x, box_a_y, box_a_width, box_a_height);
		const uint64_t after_b = ati_r100_hidden_rect_hash(
		    visible, box_pitch, box_b_x, box_b_y, box_b_width, box_b_height);
		if (after_a == before_a && after_b == before_b)
			return;

		AtiR100VisibleWriterProbeState &s = ati_r100_visible_writer_state;
		s.changes++;
		if (s.emitted >= 128u) {
			s.dropped++;
			return;
		}
		s.emitted++;
		fprintf(stderr,
		        "[%s-VISIBLE-WRITER] change=%llu attempt=%llu writer=%s "
		        "dst=%08x pitch=%u bpp=%u geom=(%u,%u %ux%u) items=%u "
		        "boxA=%016llx->%016llx boxB=%016llx->%016llx\n",
		        s.rage128 ? "RAGE128" : "R100",
		        (unsigned long long)s.changes,
		        (unsigned long long)s.attempts, writer, dst_offset, dst_pitch,
		        (unsigned)bytes_per_pixel, x, y, width, height, item_count,
		        (unsigned long long)before_a, (unsigned long long)after_a,
		        (unsigned long long)before_b, (unsigned long long)after_b);
	}

private:
	bool active;
	const char *writer;
	uint32_t dst_offset;
	uint32_t dst_pitch;
	uint8_t bytes_per_pixel;
	uint32_t x, y, width, height, item_count;
	uint64_t before_a, before_b;
	uint32_t box_pitch;
	uint32_t box_a_x, box_a_y, box_a_width, box_a_height;
	uint32_t box_b_x, box_b_y, box_b_width, box_b_height;
};

static bool ati_r100_bulk_hostdata(
    void *, uint32_t dst_offset, uint32_t dst_pitch, uint16_t dst_x,
    uint16_t dst_y, uint16_t width, uint16_t height, uint16_t clip_left,
    uint16_t clip_top, uint16_t clip_right, uint16_t clip_bottom,
    uint8_t bytes_per_pixel, const uint32_t *words, uint32_t word_count,
    uint8_t host_swap, uint8_t dst_endian)
{
	AtiR100HiddenHashProbeState &probe = ati_r100_hidden_hash_probe();
	const unsigned hidden_surface = dst_offset == 0x01f91000u ? 0u
	    : dst_offset == 0x01fa1000u ? 1u
	    : dst_offset == 0x01fb1000u ? 2u
	    : dst_offset == 0x01fc1000u ? 3u : 4u;
	const bool visible = dst_offset == 0x00008000u &&
	    ((bytes_per_pixel == 2u && dst_pitch == 1280u) ||
	     (bytes_per_pixel == 4u && dst_pitch == 2560u));
	/* Rage6ag's producer grammar now has four exact 128x128 staging surfaces.
	 * Keep all four destinations in the sink as well as the CP decoder: omitting
	 * the last one makes missing telemetry indistinguishable from no producer.
	 * This does not authorize surface 3 as a visible-copy source; that consumer
	 * remains independently fail-closed in the CP decoder. As before, accepting a
	 * destination only in the decoder makes its real callback return false and
	 * recreates the Finder wait while a mock-backed unit test still passes. */
	const bool hidden = hidden_surface < 4u &&
	    bytes_per_pixel == 4u && dst_pitch == 512u;
	const uint32_t surface_width = bytes_per_pixel != 0u
	    ? dst_pitch / bytes_per_pixel : 0u;
	if (!ati_apertures_on || !fb_aperture_mapped || words == NULL ||
	    (!visible && !hidden) ||
	    width == 0u || height == 0u || clip_left != dst_x ||
	    clip_right <= clip_left || clip_top > dst_y ||
	    dst_y + height > clip_bottom || clip_right > surface_width ||
	    (visible && clip_bottom > 480u) ||
	    (hidden && clip_bottom > 128u) ||
	    host_swap != bytes_per_pixel / 2u ||
	    dst_endian != host_swap ||
	    (uint64_t)width * height * bytes_per_pixel !=
	        (uint64_t)word_count * 4u ||
	    (uint64_t)dst_offset + (uint64_t)(dst_y + height - 1u) * dst_pitch +
	        (uint64_t)clip_right * bytes_per_pixel >
	        PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	const uint32_t source_row_bytes = (uint32_t)width * bytes_per_pixel;
	const uint32_t visible_bytes = (uint32_t)(clip_right - clip_left) *
	    bytes_per_pixel;
	AtiR100VisibleWriterProbe writer_probe(
	    "r100-hostdata-bulk", dst_offset, dst_pitch, bytes_per_pixel,
	    clip_left, dst_y, clip_right - clip_left, height);
	/* RBBM_GUICNTL selects HOST_DATA_SWAP_16BIT for ARGB1555 and
	 * HOST_DATA_SWAP_32BIT for ARGB8888. Canonicalize each CP dword exactly once,
	 * then emit its most-significant byte first as classic Mac framebuffer data;
	 * applying DP_DST_ENDIAN as a second software swap recreates the corruption
	 * that this path is intended to remove. Copy only the clipped span, consuming
	 * but not writing any source pixels beyond the scissor edge. */
	for (uint32_t row = 0; row < height; ++row) {
		uint8_t *dst = vram + dst_offset +
		    (uint64_t)(dst_y + row) * dst_pitch +
		    (uint32_t)clip_left * bytes_per_pixel;
		const uint32_t source_byte = row * source_row_bytes;
		for (uint32_t byte = 0; byte < visible_bytes; ++byte) {
			uint32_t value = words[(source_byte + byte) / 4u];
			value = ati_r100_swap_dword(value, host_swap);
			dst[byte] = (uint8_t)(value >>
			    ((3u - ((source_byte + byte) & 3u)) * 8u));
		}
	}
	const bool producer_band = width == 128u && dst_x == 0u &&
	    clip_left == 0u && clip_right == 128u && clip_top == dst_y &&
	    clip_bottom == (uint32_t)dst_y + height &&
	    ((height == 31u &&
	      (dst_y == 0u || dst_y == 31u || dst_y == 62u || dst_y == 93u)) ||
	     (height == 22u && dst_y == 0u) ||
	     (height == 4u && dst_y == 124u));
	if (probe.enabled && hidden && producer_band) {
		const uint64_t crc =
		    ati_r100_hidden_surface_hash(vram + dst_offset);
		probe.producer_crc[hidden_surface] = crc;
		const uint64_t count = ++probe.producer_count[hidden_surface];
		/* Full-surface hashes observe whether the exact backing changed between
		 * its producer and consumer. Equality is correlation, not proof of which
		 * guest command authored an artifact; this gate never changes pixels,
		 * authorization, damage, or callback results. */
		if (probe.reserve_line())
			fprintf(stderr,
			        "[R100-HIDDEN-HASH] PROD surface=%u/+%08x "
			        "y=%u h=%u crc=%016llx count=%llu\n",
			        hidden_surface, dst_offset, dst_y, height,
			        (unsigned long long)crc, (unsigned long long)count);
	}
	return true;
}


static bool ati_r100_paint15(void *, uint32_t dst_offset,
                             uint32_t dst_pitch, uint16_t dst_x,
                             uint16_t dst_y, uint16_t width,
                             uint16_t height, uint16_t color)
{
	if (!ati_apertures_on || !fb_aperture_mapped ||
	    dst_offset != 0x00008000u || dst_pitch != 1280u ||
	    width == 0u || height == 0u ||
	    (uint32_t)dst_x + width > 640u ||
	    (uint32_t)dst_y + height > 480u ||
	    (color & 0x8000u) != 0u ||
	    (uint64_t)dst_offset + (uint64_t)(dst_y + height) * dst_pitch >
	        PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	AtiR100VisibleWriterProbe writer_probe(
	    "r100-paint15", dst_offset, dst_pitch, 2u,
	    dst_x, dst_y, width, height);
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	/* The reached NDRV programs DP_DST_ENDIAN=1. For a solid 15-bit pixel that
	 * swaps the two bytes before little-endian VRAM storage, yielding the
	 * big-endian ARGB1555 PixMap order expected by classic Mac OS. This is why
	 * the generic Rage128 fill32 sink cannot safely serve this command. */
	for (uint32_t row = 0; row < height; ++row) {
		uint8_t *dst = vram + dst_offset +
		    (uint64_t)(dst_y + row) * dst_pitch + (uint32_t)dst_x * 2u;
		for (uint32_t column = 0; column < width; ++column) {
			dst[column * 2u] = (uint8_t)(color >> 8);
			dst[column * 2u + 1u] = (uint8_t)color;
		}
	}
	return true;
}

static bool ati_r100_paint32(void *, uint32_t dst_offset,
                            uint32_t dst_pitch, uint16_t dst_x,
                            uint16_t dst_y, uint16_t width,
                            uint16_t height, uint32_t color)
{
	/* The decoder has already bounded opcode, GUI mode, packed destination,
	 * endian state, and rectangle geometry. Recheck the measured xRGB8888 high
	 * byte here, but do not duplicate its old Finder-palette allowlist: doing so
	 * made mock-backed tests pass while the production sink rejected each newly
	 * encountered gray and left a logically closed window visible. Validate the
	 * complete destination before the first store so false remains atomic. */
	if (!ati_apertures_on || !fb_aperture_mapped ||
	    dst_offset != 0x00008000u || dst_pitch != 2560u ||
	    (color & 0xff000000u) != 0u ||
	    width == 0u || height == 0u ||
	    (uint32_t)dst_x + width > 640u ||
	    (uint32_t)dst_y + height > 480u ||
	    (uint64_t)dst_offset + (uint64_t)(dst_y + height) * dst_pitch >
	        PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	AtiR100VisibleWriterProbe writer_probe(
	    "r100-paint32", dst_offset, dst_pitch, 4u,
	    dst_x, dst_y, width, height);
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	for (uint32_t row = 0; row < height; ++row) {
		uint8_t *dst = vram + dst_offset +
		    (uint64_t)(dst_y + row) * dst_pitch + (uint32_t)dst_x * 4u;
		for (uint32_t column = 0; column < width; ++column) {
			dst[column * 4u] = (uint8_t)(color >> 24);
			dst[column * 4u + 1u] = (uint8_t)(color >> 16);
			dst[column * 4u + 2u] = (uint8_t)(color >> 8);
			dst[column * 4u + 3u] = (uint8_t)color;
		}
	}
	return true;
}

static bool ati_r100_paint_multi15(
    void *, uint32_t dst_offset, uint32_t dst_pitch, uint16_t color,
    const AtiR100PaintRect15 *rects, uint32_t rect_count)
{
	if (!ati_apertures_on || !fb_aperture_mapped || rects == NULL ||
	    dst_offset != 0x00008000u || dst_pitch != 1280u || color != 0u ||
	    (rect_count != 3u && rect_count != 17u))
		return false;
	/* Recheck every destination before touching VRAM. The decoder supplies one
	 * atomic batch specifically so a late invalid rectangle cannot leave the
	 * screen partially cleared if this sink is reused independently later. */
	for (uint32_t i = 0; i < rect_count; ++i)
		if (rects[i].width == 0u || rects[i].height == 0u ||
		    (uint32_t)rects[i].x + rects[i].width > 640u ||
		    (uint32_t)rects[i].y + rects[i].height > 480u ||
		    (uint64_t)dst_offset +
		        (uint64_t)(rects[i].y + rects[i].height) * dst_pitch >
		            PCI_ATI_DISPLAY_APER_SIZE)
			return false;
	uint32_t min_x = 640u, min_y = 480u, max_x = 0u, max_y = 0u;
	for (uint32_t i = 0; i < rect_count; ++i) {
		min_x = std::min<uint32_t>(min_x, rects[i].x);
		min_y = std::min<uint32_t>(min_y, rects[i].y);
		max_x = std::max<uint32_t>(max_x, rects[i].x + rects[i].width);
		max_y = std::max<uint32_t>(max_y, rects[i].y + rects[i].height);
	}
	AtiR100VisibleWriterProbe writer_probe(
	    "r100-paint-multi15", dst_offset, dst_pitch, 2u,
	    min_x, min_y, max_x - min_x, max_y - min_y, rect_count);
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	for (uint32_t i = 0; i < rect_count; ++i) {
		for (uint32_t row = 0; row < rects[i].height; ++row) {
			uint8_t *dst = vram + dst_offset +
			    (uint64_t)(rects[i].y + row) * dst_pitch +
			    (uint32_t)rects[i].x * 2u;
			for (uint32_t column = 0; column < rects[i].width; ++column) {
				dst[column * 2u] = (uint8_t)(color >> 8);
				dst[column * 2u + 1u] = (uint8_t)color;
			}
		}
	}
	return true;
}

static bool ati_r100_paint_multi32(
    void *, uint32_t dst_offset, uint32_t dst_pitch, uint32_t color,
    const AtiR100PaintRect32 *rects, uint32_t rect_count)
{
	if (!ati_apertures_on || !fb_aperture_mapped || rects == NULL ||
	    dst_offset != 0x00008000u || dst_pitch != 2560u || color != 0u ||
	    (rect_count != 3u && rect_count != 17u))
		return false;
	/* Preflight the complete batch before clearing a byte. This callback cannot
	 * fail after validation, preserving the decoder's atomic batch contract. */
	for (uint32_t i = 0; i < rect_count; ++i)
		if (rects[i].width == 0u || rects[i].height == 0u ||
		    (uint32_t)rects[i].x + rects[i].width > 640u ||
		    (uint32_t)rects[i].y + rects[i].height > 480u ||
		    (uint64_t)dst_offset +
		        (uint64_t)(rects[i].y + rects[i].height) * dst_pitch >
		            PCI_ATI_DISPLAY_APER_SIZE)
			return false;
	uint32_t min_x = 640u, min_y = 480u, max_x = 0u, max_y = 0u;
	for (uint32_t i = 0; i < rect_count; ++i) {
		min_x = std::min<uint32_t>(min_x, rects[i].x);
		min_y = std::min<uint32_t>(min_y, rects[i].y);
		max_x = std::max<uint32_t>(max_x, rects[i].x + rects[i].width);
		max_y = std::max<uint32_t>(max_y, rects[i].y + rects[i].height);
	}
	AtiR100VisibleWriterProbe writer_probe(
	    "r100-paint-multi32", dst_offset, dst_pitch, 4u,
	    min_x, min_y, max_x - min_x, max_y - min_y, rect_count);
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	for (uint32_t i = 0; i < rect_count; ++i)
		for (uint32_t row = 0; row < rects[i].height; ++row)
			memset(vram + dst_offset +
			           (uint64_t)(rects[i].y + row) * dst_pitch +
			           (uint32_t)rects[i].x * 4u,
			       0, (size_t)rects[i].width * 4u);
	return true;
}

static bool ati_r100_hidden_clear32(
    void *, uint32_t dst_offset, uint32_t dst_pitch, uint16_t width,
    uint16_t height, uint32_t color)
{
	const uint64_t byte_count = (uint64_t)dst_pitch * height;
	/* This range ends exactly where the established cursor bitmap begins.
	 * Validate the complete contiguous allocation before memset so an arithmetic
	 * or contract error cannot partially erase the neighboring cursor storage. */
	if (!ati_apertures_on || !fb_aperture_mapped ||
	    dst_offset != 0x01f7b000u || dst_pitch != 4096u ||
	    width != 1024u || height != 128u || color != 0u ||
	    dst_pitch != (uint32_t)width * 4u || byte_count != 0x00080000u ||
	    (uint64_t)dst_offset + byte_count != 0x01ffb000u ||
	    (uint64_t)dst_offset + byte_count > PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	memset(vram + dst_offset, 0, (size_t)byte_count);
	return true;
}

static bool ati_r100_hidden_copy32(
    void *, uint32_t src_offset, uint32_t src_pitch, uint32_t dst_offset,
    uint32_t dst_pitch, uint16_t src_x, uint16_t src_y, uint16_t dst_x,
    uint16_t dst_y, uint16_t width, uint16_t height, uint8_t src_endian,
    uint8_t dst_endian)
{
	const uint64_t src_first = (uint64_t)src_offset +
	    (uint64_t)src_y * src_pitch + (uint32_t)src_x * 4u;
	const uint64_t src_end = (uint64_t)src_offset +
	    (uint64_t)(src_y + height - 1u) * src_pitch +
	    (uint32_t)(src_x + width) * 4u;
	const uint64_t dst_first = (uint64_t)dst_offset +
	    (uint64_t)dst_y * dst_pitch + (uint32_t)dst_x * 4u;
	const uint64_t dst_end = (uint64_t)dst_offset +
	    (uint64_t)(dst_y + height - 1u) * dst_pitch +
	    (uint32_t)(dst_x + width) * 4u;
	const uint32_t row_bytes = (uint32_t)width * 4u;
	/* The decoder admits three individual slices plus six fully preflighted
	 * BITBLT_MULTI bands. Individual packets retain the exact catalog below;
	 * multi records use the same fixed staging/visible surfaces and are bounded
	 * to the 128x128 source tile. This sink enforces memory safety while the
	 * decoder remains the semantic authorization boundary. */
	const bool first = src_x == 92u && src_y == 109u && dst_x == 604u &&
	    dst_y == 109u && width == 32u && height == 19u;
	const bool second = src_x == 92u && src_y == 0u && dst_x == 604u &&
	    dst_y == 128u && width == 32u && height == 13u;
	const bool third = src_x == 98u && src_y == 13u && dst_x == 610u &&
	    dst_y == 141u && width == 19u && height == 13u;
	const bool tiled_band = width != 0u && height != 0u &&
	    (uint32_t)src_x + width <= 128u &&
	    (uint32_t)src_y + height <= 128u &&
	    (uint32_t)dst_x + width <= 640u &&
	    (uint32_t)dst_y + height <= 480u;
	/* Bulk HOSTDATA already stores canonical guest bytes after applying state-2
	 * conversion. Equal source/destination state therefore cancels in this
	 * SRCCOPY; converting here again would visibly double-swap every pixel. */
	if (!ati_apertures_on || !fb_aperture_mapped ||
	    (src_offset != 0x01f91000u && src_offset != 0x01fa1000u &&
	     src_offset != 0x01fb1000u) ||
	    src_pitch != 512u ||
	    dst_offset != 0x00008000u || dst_pitch != 2560u ||
	    (!first && !second && !third && !tiled_band) ||
	    src_endian != 2u || dst_endian != 2u ||
	    (uint32_t)(src_x + width) > src_pitch / 4u ||
	    (uint32_t)(dst_x + width) > dst_pitch / 4u ||
	    src_end > PCI_ATI_DISPLAY_APER_SIZE ||
	    dst_end > PCI_ATI_DISPLAY_APER_SIZE ||
	    !(src_end <= dst_first || dst_end <= src_first))
		return false;
	uint8_t snapshot[128u * 128u * 4u];
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	AtiR100HiddenHashProbeState &probe = ati_r100_hidden_hash_probe();
	const unsigned surface = src_offset == 0x01f91000u ? 0u
	    : src_offset == 0x01fa1000u ? 1u : 2u;
	struct ArtifactOverlap {
		bool active;
		uint16_t id, left, top, width, height, src_left, src_top;
		uint64_t src_crc, before_crc;
	} overlaps[2] = {};
	if (probe.enabled) {
		if (!probe.dump_attempted[surface]) {
			probe.dump_attempted[surface] = true;
			char path[64];
			snprintf(path, sizeof(path),
			         "/tmp/r100-hidden-surface-%u.argb", surface);
			FILE *dump = fopen(path, "wb");
			size_t dumped = 0;
			int close_result = -1;
			if (dump != NULL) {
				/* The HOSTDATA sink stores canonical classic-Mac ARGB bytes,
				 * not host-native pixels. Dump that exact evidence once without
				 * conversion; observation never changes VRAM or copy behavior. */
				dumped = fwrite(vram + src_offset, 1u,
				                128u * 128u * 4u, dump);
				close_result = fclose(dump);
			}
			fprintf(stderr,
			        "[R100-HIDDEN-HASH] DUMP path=%s bytes=%llu ok=%u\n",
			        path, (unsigned long long)dumped,
			        dumped == 128u * 128u * 4u && close_result == 0 ? 1u : 0u);
		}
		const uint64_t crc =
		    ati_r100_hidden_surface_hash(vram + src_offset);
		const int changed_since_last_prod =
		    probe.producer_count[surface] == 0u ? -1
		    : (crc != probe.producer_crc[surface] ? 1 : 0);
		const uint64_t count = ++probe.consumer_count[surface];
		if (probe.reserve_line())
			fprintf(stderr,
			        "[R100-HIDDEN-HASH] CONS surface=%u/+%08x "
			        "src=(%u,%u) dst=(%u,%u) size=%ux%u "
			        "crc=%016llx changed_since_last_prod=%d count=%llu\n",
			        surface, src_offset, src_x, src_y, dst_x, dst_y,
			        width, height, (unsigned long long)crc,
				        changed_since_last_prod, (unsigned long long)count);

		/* Hash only the destination pixels implicated by the two measured stale
		 * fragments, and their coordinate-matched source pixels. Taking both
		 * hashes before the unchanged copy and the destination hash afterwards
		 * distinguishes bad backing data from a copy that failed to land; hashing
		 * whole surfaces would let unrelated drawing conceal that distinction. */
		static const uint16_t boxes[2][4] = {
			{335u, 68u, 367u, 113u},
			{333u, 169u, 359u, 230u},
		};
		for (unsigned box = 0; box < 2u; ++box) {
			const uint32_t left = std::max<uint32_t>(dst_x, boxes[box][0]);
			const uint32_t top = std::max<uint32_t>(dst_y, boxes[box][1]);
			const uint32_t right = std::min<uint32_t>(
			    (uint32_t)dst_x + width, boxes[box][2]);
			const uint32_t bottom = std::min<uint32_t>(
			    (uint32_t)dst_y + height, boxes[box][3]);
			if (left >= right || top >= bottom)
				continue;
			ArtifactOverlap &overlap = overlaps[box];
			overlap.active = true;
			overlap.id = (uint16_t)box;
			overlap.left = (uint16_t)left;
			overlap.top = (uint16_t)top;
			overlap.width = (uint16_t)(right - left);
			overlap.height = (uint16_t)(bottom - top);
			overlap.src_left = (uint16_t)(src_x + left - dst_x);
			overlap.src_top = (uint16_t)(src_y + top - dst_y);
			overlap.src_crc = ati_r100_hidden_rect_hash(
			    vram + src_offset, src_pitch, overlap.src_left,
			    overlap.src_top, overlap.width, overlap.height);
			overlap.before_crc = ati_r100_hidden_rect_hash(
			    vram + dst_offset, dst_pitch, overlap.left, overlap.top,
			    overlap.width, overlap.height);
		}
	}
	/* Snapshot every source row before the first destination write. The exact
	 * ranges are disjoint, but this keeps the callback atomic if their physical
	 * backing changes while preserving raw canonical byte order. */
	for (uint32_t row = 0; row < height; ++row)
		memcpy(snapshot + row * row_bytes,
		       vram + src_first + (uint64_t)row * src_pitch, row_bytes);
	AtiR100VisibleWriterProbe writer_probe(
	    "r100-hidden-copy32", dst_offset, dst_pitch, 4u,
	    dst_x, dst_y, width, height);
	for (uint32_t row = 0; row < height; ++row)
		memcpy(vram + dst_first + (uint64_t)row * dst_pitch,
		       snapshot + row * row_bytes, row_bytes);
	if (probe.enabled) {
		for (unsigned box = 0; box < 2u; ++box) {
			const ArtifactOverlap &overlap = overlaps[box];
			if (!overlap.active)
				continue;
			const uint64_t after_crc = ati_r100_hidden_rect_hash(
			    vram + dst_offset, dst_pitch, overlap.left, overlap.top,
			    overlap.width, overlap.height);
			if (probe.reserve_box_line())
				fprintf(stderr,
				        "[R100-HIDDEN-HASH] BOX surface=%u copy="
				        "src=(%u,%u) dst=(%u,%u) size=%ux%u "
				        "box=%u overlap=(%u,%u %ux%u) "
				        "src_crc=%016llx before_crc=%016llx "
				        "after_crc=%016llx after_eq_src=%u\n",
				        surface, src_x, src_y, dst_x, dst_y, width, height,
				        overlap.id, overlap.left, overlap.top,
				        overlap.width, overlap.height,
				        (unsigned long long)overlap.src_crc,
				        (unsigned long long)overlap.before_crc,
				        (unsigned long long)after_crc,
				        after_crc == overlap.src_crc ? 1u : 0u);
		}
	}
	return true;
}

static bool ati_r100_mono15(void *, uint32_t dst_offset,
                            uint32_t dst_pitch, uint16_t dst_x,
                            uint16_t dst_y, uint16_t width,
                            uint16_t height, const uint32_t *row_words,
                            uint32_t row_count, uint16_t foreground,
                            uint16_t background, uint8_t host_swap,
                            uint8_t dst_endian)
{
	if (!ati_apertures_on || !fb_aperture_mapped || row_words == NULL ||
	    dst_offset != 0x01ffb000u || dst_pitch != 64u ||
	    dst_x != 0u || dst_y != 0u || width != 32u || height != 32u ||
	    row_count != 32u || foreground != 0xffffu || background != 0u ||
	    host_swap != 0u || dst_endian != 1u ||
	    (uint64_t)dst_offset + (uint64_t)height * dst_pitch >
	        PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	/* This is stage one of the cursor upload: source bit 31 is the left edge
	 * and becomes ARGB1555 bit 15. Explicit high/low stores preserve guest byte
	 * order; the following masked color stage deliberately leaves bit 15 alone. */
	for (uint32_t row = 0; row < row_count; ++row) {
		uint8_t *dst = vram + dst_offset + (uint64_t)row * dst_pitch;
		for (uint32_t column = 0; column < width; ++column) {
			const uint16_t pixel =
			    (row_words[row] & (0x80000000u >> column))
			        ? foreground : background;
			dst[column * 2u] = (uint8_t)(pixel >> 8);
			dst[column * 2u + 1u] = (uint8_t)pixel;
		}
	}
	return true;
}

static bool ati_r100_mono32(void *, uint32_t dst_offset,
                            uint32_t dst_pitch, uint16_t dst_x,
                            uint16_t dst_y, uint16_t width,
                            uint16_t height, const uint32_t *row_words,
                            uint32_t row_count, uint32_t foreground,
                            uint32_t background, uint8_t host_swap,
                            uint8_t dst_endian)
{
	const bool exact8 = width == 8u && row_words != NULL &&
	                    row_words[0] == 0xffffffffu;
	const bool exact16 = width == 16u && row_words != NULL &&
	                     row_words[0] == 0xffffc0ffu;
	const bool small_row = dst_offset == 0x01f79000u &&
	                       dst_pitch == 128u && dst_x == 0u && dst_y == 0u &&
	                       height == 1u && row_count == 1u &&
	                       (exact8 || exact16);
	const bool cursor_mask = dst_offset == 0x01ffa000u &&
	                         dst_pitch == 128u && dst_x == 0u && dst_y == 0u &&
	                         width == 32u && height == 32u && row_count == 32u;
	if (!ati_apertures_on || !fb_aperture_mapped || row_words == NULL ||
	    (!small_row && !cursor_mask) ||
	    foreground != 0xffffffffu || background != 0u ||
	    host_swap != 0u || dst_endian != 2u ||
	    (uint64_t)dst_offset + (uint64_t)(dst_y + height - 1u) * dst_pitch +
	        (uint64_t)(dst_x + width) * 4u >
	        PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	/* RRG-G04500-C DP_BYTE_PIX_ORDER=0 makes HOST_DATA bit 31 the left edge.
	 * The 32x32 form intentionally writes FF/00 into the whole ARGB pixel; the
	 * following write-masked colour upload preserves its high key byte. */
	for (uint32_t row = 0; row < height; ++row) {
		uint8_t *dst = vram + dst_offset +
		    (uint64_t)(dst_y + row) * dst_pitch + (uint32_t)dst_x * 4u;
		for (uint32_t column = 0; column < width; ++column) {
			const uint32_t pixel =
			    (row_words[row] & (0x80000000u >> column))
			        ? foreground : background;
			dst[column * 4u] = (uint8_t)(pixel >> 24);
			dst[column * 4u + 1u] = (uint8_t)(pixel >> 16);
			dst[column * 4u + 2u] = (uint8_t)(pixel >> 8);
			dst[column * 4u + 3u] = (uint8_t)pixel;
		}
	}
	return true;
}

static bool ati_r100_hostdata32(void *, uint32_t dst_offset,
                                uint32_t dst_pitch, uint16_t dst_x,
                                uint16_t dst_y, uint16_t width,
                                uint16_t height, const uint32_t *words,
                                uint32_t word_count, uint32_t write_mask,
                                uint8_t host_swap, uint8_t dst_endian)
{
	if (!ati_apertures_on || !fb_aperture_mapped || words == NULL ||
	    dst_offset != 0x01ffa000u || dst_pitch != 128u ||
	    dst_x != 0u || dst_y != 0u || width != 32u || height != 32u ||
	    word_count != 1024u || write_mask != 0x00ffffffu ||
	    host_swap != 2u || dst_endian != 2u ||
	    (uint64_t)dst_offset + (uint64_t)height * dst_pitch >
	        PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	uint32_t source[32u * 32u];
	/* RBBM_GUICNTL mode 2 reverses each CP dword. Snapshot and canonicalize all
	 * pixels before touching VRAM so the callback has no partial-failure seam. */
	for (uint32_t i = 0; i < word_count; ++i)
		source[i] = ati_r100_swap_dword(words[i], host_swap);
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	for (uint32_t row = 0; row < height; ++row) {
		uint8_t *dst = vram + dst_offset + (uint64_t)row * dst_pitch;
		for (uint32_t column = 0; column < width; ++column) {
			uint8_t *p = dst + column * 4u;
			const uint32_t old = ((uint32_t)p[0] << 24) |
			    ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
			const uint32_t merged = (old & ~write_mask) |
			    (source[row * width + column] & write_mask);
			p[0] = (uint8_t)(merged >> 24);
			p[1] = (uint8_t)(merged >> 16);
			p[2] = (uint8_t)(merged >> 8);
			p[3] = (uint8_t)merged;
		}
	}
	return true;
}

static bool ati_r100_trans_blt32(void *, uint32_t src_offset,
                                 uint32_t src_pitch, uint32_t dst_offset,
                                 uint32_t dst_pitch, uint16_t src_x,
                                 uint16_t src_y, uint16_t dst_x,
                                 uint16_t dst_y, uint16_t width,
                                 uint16_t height, uint32_t compare_mask,
                                 uint32_t source_reference,
                                 uint8_t src_endian, uint8_t dst_endian)
{
	if (width == 0u || height == 0u)
		return false;
	const uint64_t src_begin = (uint64_t)src_offset +
	    (uint64_t)src_y * src_pitch + (uint32_t)src_x * 4u;
	const uint64_t src_end = src_begin +
	    (uint64_t)(height - 1u) * src_pitch + (uint32_t)width * 4u;
	const uint64_t dst_begin = (uint64_t)dst_offset +
	    (uint64_t)dst_y * dst_pitch + (uint32_t)dst_x * 4u;
	const uint64_t dst_end = dst_begin +
	    (uint64_t)(height - 1u) * dst_pitch + (uint32_t)width * 4u;
	if (!ati_apertures_on || !fb_aperture_mapped ||
	    src_offset != 0x01ffa000u || src_pitch != 128u ||
	    dst_offset != 0x00008000u || dst_pitch != 2560u ||
	    src_x != 0u || src_y != 0u || width != 32u || height != 32u ||
	    (uint32_t)dst_x + width > 640u ||
	    (uint32_t)dst_y + height > 480u ||
	    compare_mask != 0xff000000u || source_reference != 0u ||
	    src_endian != 2u || dst_endian != 2u ||
	    (uint32_t)width * 4u > src_pitch ||
	    (uint32_t)(dst_x + width) * 4u > dst_pitch ||
	    src_end > PCI_ATI_DISPLAY_APER_SIZE ||
	    dst_end > PCI_ATI_DISPLAY_APER_SIZE ||
	    !(src_end <= dst_begin || dst_end <= src_begin))
		return false;
	AtiR100VisibleWriterProbe writer_probe(
	    "r100-trans-blt32", dst_offset, dst_pitch, 4u,
	    dst_x, dst_y, width, height);
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	uint32_t source[32u * 32u];
	/* The ATI RRG and X.Org both define comparator value 4 as EQ_COLOR. Read
	 * canonical guest ARGB before applying FF000000: zero-key pixels copy while
	 * the mask-expanded FF surround preserves the existing screen. */
	for (uint32_t row = 0; row < height; ++row) {
		const uint8_t *p = vram + src_begin + (uint64_t)row * src_pitch;
		for (uint32_t column = 0; column < width; ++column) {
			const uint8_t *pixel = p + column * 4u;
			source[row * width + column] = ((uint32_t)pixel[0] << 24) |
			    ((uint32_t)pixel[1] << 16) | ((uint32_t)pixel[2] << 8) |
			    pixel[3];
		}
	}
	for (uint32_t row = 0; row < height; ++row) {
		uint8_t *dst = vram + dst_begin + (uint64_t)row * dst_pitch;
		for (uint32_t column = 0; column < width; ++column) {
			const uint32_t pixel = source[row * width + column];
			if ((pixel & compare_mask) !=
			    (source_reference & compare_mask))
				continue;
			uint8_t *p = dst + column * 4u;
			p[0] = (uint8_t)(pixel >> 24);
			p[1] = (uint8_t)(pixel >> 16);
			p[2] = (uint8_t)(pixel >> 8);
			p[3] = (uint8_t)pixel;
		}
	}
	return true;
}

static bool ati_r100_trans_blt15(void *, uint32_t src_offset,
                                 uint32_t src_pitch, uint32_t dst_offset,
                                 uint32_t dst_pitch, uint16_t src_x,
                                 uint16_t src_y, uint16_t dst_x,
                                 uint16_t dst_y, uint16_t width,
                                 uint16_t height, uint32_t compare_mask,
                                 uint32_t source_reference,
                                 uint8_t src_endian, uint8_t dst_endian)
{
	if (width == 0u || height == 0u)
		return false;
	const uint64_t src_begin = (uint64_t)src_offset +
	    (uint64_t)src_y * src_pitch + (uint32_t)src_x * 2u;
	const uint64_t src_end = src_begin +
	    (uint64_t)(height - 1u) * src_pitch + (uint32_t)width * 2u;
	const uint64_t dst_begin = (uint64_t)dst_offset +
	    (uint64_t)dst_y * dst_pitch + (uint32_t)dst_x * 2u;
	const uint64_t dst_end = dst_begin +
	    (uint64_t)(height - 1u) * dst_pitch + (uint32_t)width * 2u;
	if (!ati_apertures_on || !fb_aperture_mapped ||
	    src_offset != 0x01ffb000u || src_pitch != 64u ||
	    dst_offset != 0x00008000u || dst_pitch != 1280u ||
	    src_x != 0u || src_y != 0u || width != 32u || height != 32u ||
	    (uint32_t)dst_x + width > 640u ||
	    (uint32_t)dst_y + height > 480u ||
	    compare_mask != 0x80008000u || source_reference != 0u ||
	    src_endian != 1u || dst_endian != 1u ||
	    (uint32_t)width * 2u > src_pitch ||
	    (uint32_t)(dst_x + width) * 2u > dst_pitch ||
	    src_end > PCI_ATI_DISPLAY_APER_SIZE ||
	    dst_end > PCI_ATI_DISPLAY_APER_SIZE ||
	    !(src_end <= dst_begin || dst_end <= src_begin))
		return false;
	AtiR100VisibleWriterProbe writer_probe(
	    "r100-trans-blt15", dst_offset, dst_pitch, 2u,
	    dst_x, dst_y, width, height);
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	uint16_t source[32u * 32u];
	/* Both endian latches are mode 1, so the logical ARGB1555 pixels are the
	 * big-endian words held by the classic Mac PixMaps. Snapshot first even
	 * though the exact ranges cannot overlap; that invariant prevents a future
	 * generalized caller from silently changing blit direction semantics. */
	for (uint32_t row = 0; row < height; ++row) {
		const uint8_t *p = vram + src_begin + (uint64_t)row * src_pitch;
		for (uint32_t column = 0; column < width; ++column)
			source[row * width + column] =
			    ((uint16_t)p[column * 2u] << 8) | p[column * 2u + 1u];
	}
	const uint16_t mask = (uint16_t)compare_mask;
	const uint16_t reference = (uint16_t)source_reference;
	for (uint32_t row = 0; row < height; ++row) {
		uint8_t *p = vram + dst_begin + (uint64_t)row * dst_pitch;
		for (uint32_t column = 0; column < width; ++column) {
			const uint16_t pixel = source[row * width + column];
			/* RRG p. 3-178 and X.Org agree that comparator value 4 is
			 * SRC_CMP_EQ_COLOR: the mask-created clear foreground copies. */
			if ((pixel & mask) != (reference & mask))
				continue;
			p[column * 2u] = (uint8_t)(pixel >> 8);
			p[column * 2u + 1u] = (uint8_t)pixel;
		}
	}
	return true;
}

static bool ati_pm4_get_agp_gart_base(void *, uint32_t *phys_addr)
{
	return PciConfigGetAgpGartBase(&newworld_machine.pci_agp_config(), phys_addr);
}

enum AtiPixelLedgerSourceKind {
	ATI_PIXEL_SOURCE_CONSTANT, ATI_PIXEL_SOURCE_COPY,
	ATI_PIXEL_SOURCE_HOST_WORD, ATI_PIXEL_SOURCE_UNKNOWN
};

struct AtiPixelLedgerWriter {
	const char *kind;
	AtiPixelLedgerSourceKind source_kind;
	uint32_t before[4], source[4];
	bool overlaps[4], armed;

	AtiPixelLedgerWriter(const char *writer_kind, AtiPixelLedgerSourceKind sk,
	    uint32_t dst_offset, uint32_t dst_pitch, uint32_t dst_x, uint32_t dst_y,
	    uint32_t width, uint32_t height, uint32_t src_offset = 0,
	    uint32_t src_pitch = 0, uint32_t src_x = 0, uint32_t src_y = 0,
	    uint32_t source_word = 0, uint32_t pixel_bytes = 4u)
	    : kind(writer_kind), source_kind(sk), armed(false)
	{
		if (!ati_pixel_ledger_enabled() || !fb_aperture_mapped)
			return;
		memset(before, 0, sizeof(before));
		memset(source, 0, sizeof(source));
		memset(overlaps, 0, sizeof(overlaps));
		armed = true;
		const uint8_t *vram = (const uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
		for (unsigned i = 0; i < 4; ++i) {
			const uint64_t off = ati_pixel_ledger_watch_offsets[i].load(std::memory_order_relaxed);
			if (off == 0u) continue;
			before[i] = ati_pixel_ledger_raw32(vram + off);
			if (off < dst_offset)
				continue;
			const uint64_t rel = off - dst_offset;
			const uint64_t row = dst_pitch ? rel / dst_pitch : 0;
			const uint64_t col = dst_pitch ? rel % dst_pitch : rel;
			overlaps[i] = (pixel_bytes == 2u || pixel_bytes == 4u) &&
			    row >= dst_y && row < (uint64_t)dst_y + height &&
			    col >= (uint64_t)dst_x * pixel_bytes &&
			    col + 4u <= ((uint64_t)dst_x + width) * pixel_bytes;
			if (!overlaps[i])
				continue;
			if (sk == ATI_PIXEL_SOURCE_COPY) {
				const uint64_t source_off = src_offset +
				    (row - dst_y + src_y) * src_pitch +
				    ((col / pixel_bytes) - dst_x + src_x) * pixel_bytes;
				if (source_off + 4u <= PCI_ATI_DISPLAY_APER_SIZE)
					source[i] = ati_pixel_ledger_raw32(vram + source_off);
			} else if (sk == ATI_PIXEL_SOURCE_CONSTANT) {
				source[i] = source_word;
			} else if (sk == ATI_PIXEL_SOURCE_HOST_WORD) {
				source[i] = ati_pixel_ledger_raw32((const uint8_t *)&source_word);
			}
		}
	}

	void accepted()
	{
		if (!armed)
			return;
		const uint8_t *vram = (const uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
		const uint64_t writer = ati_pixel_ledger_device_seq.fetch_add(
		    1u, std::memory_order_relaxed) + 1u;
		unsigned hits = 0;
		for (unsigned i = 0; i < 4; ++i) {
			if (!overlaps[i])
				continue;
			hits++;
			const uint32_t after = ati_pixel_ledger_raw32(
			    vram + ati_pixel_ledger_watch_offsets[i].load(std::memory_order_relaxed));
			const uint64_t obs = ati_pixel_ledger_observation_seq.fetch_add(
			    1u, std::memory_order_relaxed) + 1u;
			if (!ati_pixel_ledger_line())
				continue;
			fprintf(stderr,
			        "[RAGE128-PIXEL-DEVICE] obs=%llu writer=%llu kind=%s "
			        "watch=%u dst=[0x%08x,0x%08x) size=4 before-raw=%08x "
			        "source=%s:%08x after-raw=%08x decoded-after-xrgb=%08x "
			        "action=%llu pm4-launch=%llu pm4-decision=%llu\n",
			        (unsigned long long)obs, (unsigned long long)writer, kind, i,
			        ati_pixel_ledger_watch_offsets[i].load(std::memory_order_relaxed),
			        ati_pixel_ledger_watch_offsets[i].load(std::memory_order_relaxed) + 4u, before[i],
			        source_kind == ATI_PIXEL_SOURCE_UNKNOWN ? "UNKNOWN" : "raw",
			        source[i], after, after,
			        (unsigned long long)ati_repaint_action_id.load(std::memory_order_relaxed),
			        (unsigned long long)newworld_machine.ati_rage128_probe().pm4_launches,
			        (unsigned long long)newworld_machine.ati_rage128_probe().pm4_paint_decision_seq);
		}
		if (hits == 0 && ati_pixel_ledger_line())
			fprintf(stderr, "[RAGE128-PIXEL-DEVICE] writer=%llu kind=%s "
			        "control=FIRED overlap=0\n", (unsigned long long)writer, kind);
	}
};

static bool ati_pm4_mono_invert32(void *, uint32_t offset,
    uint32_t pitch_pixels, uint32_t x, uint32_t y, uint32_t width,
    uint32_t height, uint32_t bitmap0, uint32_t bitmap1)
{
	if (!ati_apertures_on || !fb_aperture_mapped) return false;
	// APER0/APER1 share backing. Dn with a full mask inverts all four bytes,
	// including scanout's unused byte; fill32's forced alpha zero is incorrect.
	return AtiPM4MonoInvert32((uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE),
	    PCI_ATI_DISPLAY_APER_SIZE, offset, pitch_pixels, x, y, width, height,
	    bitmap0, bitmap1);
}

static bool ati_pm4_mono_invert_any(void *, uint32_t offset,
    uint32_t pitch_pixels, uint32_t bytes_per_pixel, uint32_t x, uint32_t y,
    uint32_t width, uint32_t height, uint32_t bitmap0, uint32_t bitmap1)
{
	if (!ati_apertures_on || !fb_aperture_mapped) return false;
	return AtiPM4MonoInvert((uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE),
	    PCI_ATI_DISPLAY_APER_SIZE, offset, pitch_pixels, bytes_per_pixel, x, y,
	    width, height, bitmap0, bitmap1);
}

/* #2660 raster sink: the device executes ROP3 / mono-pattern PAINT and mono
 * or row-padded HOSTDATA on APER0 (shared with APER1 and scanout) through
 * ati_r128_raster.h, which bounds every write to this size. */
static bool ati_pm4_raster_vram(void *, uint8_t **base, size_t *size)
{
	if (!ati_apertures_on || !fb_aperture_mapped || base == NULL || size == NULL)
		return false;
	*base = ati_display_bar0_host();
	*size = PCI_ATI_DISPLAY_APER_SIZE;
	return true;
}

static bool ati_pm4_fill32(void *, uint32_t byte_offset,
                           uint32_t pitch_pixels, uint32_t x, uint32_t y,
                           uint32_t width, uint32_t height, uint32_t color)
{
	if (!ati_apertures_on || !fb_aperture_mapped ||
	    (color & 0xff000000u) != 0u ||
	    width == 0u || height == 0u ||
	    (uint64_t)x + width > pitch_pixels)
		return false;
	const uint64_t pitch_bytes = (uint64_t)pitch_pixels * 4u;
	const uint64_t first = (uint64_t)byte_offset +
	                       (uint64_t)y * pitch_bytes + (uint64_t)x * 4u;
	const uint64_t last = first + (uint64_t)(height - 1u) * pitch_bytes +
	                      (uint64_t)width * 4u;
	if (last > PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	AtiR100VisibleWriterProbe writer_probe(
	    "pm4-2d-paint32", byte_offset, (uint32_t)pitch_bytes, 4u,
	    x, y, width, height);
	/* APER0 and APER1 share this backing, so writing BAR0 also updates scanout.
	 * The measured native PixMap contract is big-endian xRGB8888 (00/R/G/B),
	 * while the PM4 parser supplies the logical 00RRGGBB brush value. In plain
	 * terms, store the same four color bytes a guest CPU read would see. */
	uint8_t *dst = ati_display_bar0_host() + first;
	AtiPixelLedgerWriter pixel_ledger("paint32", ATI_PIXEL_SOURCE_CONSTANT,
	    byte_offset, (uint32_t)pitch_bytes, x, y, width, height,
	    0, 0, 0, 0, color);
	const uint32_t fill_color = color & 0x00ffffffu;
	const uint64_t total_pixels = (uint64_t)width * height;
	if (x == 0u && width == pitch_pixels && total_pixels <= UINT32_MAX) {
		ati_r128_fill_span(dst, (uint32_t)total_pixels, 4u, fill_color);
	} else {
		for (uint32_t row = 0; row < height; ++row)
			ati_r128_fill_span(dst + (uint64_t)row * pitch_bytes, width, 4u, fill_color);
	}
	pixel_ledger.accepted();
	return true;
}

/* #2660 generalised solid fill for any stride and 1/2/4-byte pixels. Byte
 * order is the measured classic Mac VRAM layout the native PixMap reads:
 * 32 bpp big-endian 00RRGGBB (as ati_pm4_fill32), 16 bpp big-endian xRGB1555
 * (as ati_r100_paint15, whose DP_DST_ENDIAN swap yields this), 8 bpp the
 * palette index byte. Bounded to the ATI aperture like every sink. */
static bool ati_pm4_fill_any(void *, uint32_t byte_offset, uint32_t pitch_pixels,
                             uint32_t bytes_per_pixel, uint32_t x, uint32_t y,
                             uint32_t width, uint32_t height, uint32_t color)
{
	if (!ati_apertures_on || !fb_aperture_mapped || width == 0u || height == 0u ||
	    (bytes_per_pixel != 1u && bytes_per_pixel != 2u && bytes_per_pixel != 4u) ||
	    (uint64_t)x + width > pitch_pixels)
		return false;
	if (bytes_per_pixel == 4u)
		return ati_pm4_fill32(NULL, byte_offset, pitch_pixels, x, y, width,
		                      height, color);
	const uint64_t pitch_bytes = (uint64_t)pitch_pixels * bytes_per_pixel;
	const uint64_t first = (uint64_t)byte_offset + (uint64_t)y * pitch_bytes +
	                       (uint64_t)x * bytes_per_pixel;
	const uint64_t last = first + (uint64_t)(height - 1u) * pitch_bytes +
	                      (uint64_t)width * bytes_per_pixel;
	if (last > PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	AtiR100VisibleWriterProbe writer_probe(
	    "pm4-2d-fill-any", byte_offset, (uint32_t)pitch_bytes, bytes_per_pixel,
	    x, y, width, height);
	uint8_t *dst = ati_display_bar0_host() + first;
	const uint32_t fill_color = bytes_per_pixel == 1u ? (color & 0xffu) : (color & 0xffffu);
	const uint64_t total_pixels = (uint64_t)width * height;
	if (x == 0u && width == pitch_pixels && total_pixels <= UINT32_MAX) {
		ati_r128_fill_span(dst, (uint32_t)total_pixels, bytes_per_pixel, fill_color);
	} else {
		for (uint32_t row = 0; row < height; ++row)
			ati_r128_fill_span(dst + (uint64_t)row * pitch_bytes, width,
			                   bytes_per_pixel, fill_color);
	}
	return true;
}

static bool ati_pm4_default_hostdata(
    void *, uint32_t dst_offset, uint32_t dst_pitch_pixels,
    uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height,
    uint32_t clip_left, uint32_t clip_top, uint32_t clip_right,
    uint32_t clip_bottom, uint8_t bytes_per_pixel,
    const uint32_t *words, uint32_t word_count, uint8_t host_swap,
    AtiRage128DefaultHostdataResult *result)
{
	/* #2660: any bounded stride and 8 bpp, not only the measured 640 x 15/32
	 * bpp; the device model has already bounded the stride it passes. */
	if (!ati_apertures_on || !fb_aperture_mapped || words == NULL ||
	    result == NULL || dst_offset != 0x00008000u ||
	    dst_pitch_pixels < 320u || dst_pitch_pixels > 2048u ||
	    (bytes_per_pixel != 1u && bytes_per_pixel != 2u && bytes_per_pixel != 4u) ||
	    host_swap != bytes_per_pixel / 2u || width == 0u || height == 0u ||
	    clip_left >= clip_right || clip_top >= clip_bottom)
		return false;
	const uint64_t pixels = (uint64_t)width * height;
	const uint64_t expected_words = bytes_per_pixel == 2u
	    ? (pixels + 1u) / 2u
	    : bytes_per_pixel == 1u ? (pixels + 3u) / 4u : pixels;
	const uint64_t rect_right = (uint64_t)dst_x + width;
	const uint64_t rect_bottom = (uint64_t)dst_y + height;
	const uint32_t left = dst_x > clip_left ? dst_x : clip_left;
	const uint32_t top = dst_y > clip_top ? dst_y : clip_top;
	const uint32_t right = rect_right < clip_right
	    ? (uint32_t)rect_right : clip_right;
	const uint32_t bottom = rect_bottom < clip_bottom
	    ? (uint32_t)rect_bottom : clip_bottom;
	if (word_count != expected_words || left >= right || top >= bottom ||
	    right > dst_pitch_pixels)
		return false;
	const uint64_t pitch_bytes = (uint64_t)dst_pitch_pixels * bytes_per_pixel;
	const uint64_t row_bytes = (uint64_t)(right - left) * bytes_per_pixel;
	const uint64_t last = (uint64_t)dst_offset +
	    (uint64_t)(bottom - 1u) * pitch_bytes + (uint64_t)right * bytes_per_pixel;
	const uint64_t staged_bytes = (uint64_t)(bottom - top) * row_bytes;
	if (last > PCI_ATI_DISPLAY_APER_SIZE || staged_bytes > SIZE_MAX)
		return false;
	/* Gate heap staging and before/after FNV-1a readback hashing behind
	 * diagnostic flags so normal 2D HOSTDATA blits copy directly into VRAM
	 * after all bounds checks succeed. */
	static const bool hostdata_readback_env =
	    MachineEnvFlag("NS_M18_RAGE128PS_HOSTDATA_READBACK");
	const bool verify_readback = hostdata_readback_env ||
	    ati_pixel_ledger_enabled();
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	AtiRage128DefaultHostdataResult measured = {};
	std::unique_ptr<uint8_t[]> staged;
	if (verify_readback) {
		staged.reset(new (std::nothrow) uint8_t[(size_t)staged_bytes]);
		if (!staged)
			return false;
		/* HOST_DATA_SWAP_16/32 canonicalizes each CP dword once. Stage every output
		 * byte before touching VRAM, then copy only the explicit scissor intersection;
		 * an allocation/bounds failure therefore cannot leave a persuasive half-menu. */
		/* #2660: pixels are consumed from each host-data dword starting at its
		 * least significant end (the card's little-endian pixel order), after the
		 * DP_DATATYPE swap. For one 32-bit pixel per dword that is the whole word;
		 * for 16 bpp it is the low half first and for 8 bpp the low byte first.
		 * Taking the high half first, as this sink once did for every depth,
		 * exchanged each pair of 16-bit pixels: measured as mirrored-pair text
		 * in Thousands at 800x600. Each pixel is then stored big-endian, the
		 * classic Mac VRAM order the native PixMap scans out. */
		for (uint32_t y = top; y < bottom; ++y) {
			for (uint32_t x = left; x < right; ++x) {
				const uint64_t pixel_index = (uint64_t)(y - dst_y) * width + (x - dst_x);
				const uint64_t source_byte = pixel_index * bytes_per_pixel;
				const uint32_t value = ati_r100_swap_dword(
				    words[source_byte / 4u], host_swap);
				const uint32_t shift = (uint32_t)(source_byte & 3u) * 8u;
				const uint32_t pixel = bytes_per_pixel == 4u ? value
				    : bytes_per_pixel == 2u ? (value >> shift) & 0xffffu
				    : (value >> shift) & 0xffu;
				const uint64_t output_byte =
				    ((uint64_t)(y - top) * (right - left) + (x - left)) *
				        bytes_per_pixel;
				for (uint32_t byte = 0u; byte < bytes_per_pixel; ++byte)
					staged[output_byte + byte] = (uint8_t)(pixel >>
					    ((bytes_per_pixel - 1u - byte) * 8u));
			}
		}
		measured.expected_hash = measured.before_hash = measured.after_hash =
		    UINT64_C(14695981039346656037);
		measured.bytes_compared = staged_bytes;
		for (uint32_t row = 0u; row < bottom - top; ++row) {
			uint8_t *dst = vram + dst_offset + (uint64_t)(top + row) * pitch_bytes +
			    (uint64_t)left * bytes_per_pixel;
			const uint8_t *src = staged.get() + (uint64_t)row * row_bytes;
			for (uint64_t byte = 0u; byte < row_bytes; ++byte) {
				measured.expected_hash ^= src[byte];
				measured.expected_hash *= UINT64_C(1099511628211);
				measured.before_hash ^= dst[byte];
				measured.before_hash *= UINT64_C(1099511628211);
				measured.bytes_changed += dst[byte] != src[byte] ? 1u : 0u;
			}
		}
	}
	/* The Ps Finder path uses this default-destination packet family for menu
	 * and window chrome. Bracket it like the explicit paint/copy sinks so the
	 * run-selected pixel ledger and the independent menu-region positive control
	 * cannot report a silent zero while this accepted writer is active. Keep the
	 * source UNKNOWN: staged HOSTDATA is transformed and clipped, and a guessed
	 * source word would turn localization evidence into false causality. */
	AtiR100VisibleWriterProbe writer_probe(
	    "pm4-default-hostdata", dst_offset, (uint32_t)pitch_bytes,
	    bytes_per_pixel, left, top, right - left, bottom - top);
	AtiPixelLedgerWriter pixel_ledger("default-hostdata",
	    ATI_PIXEL_SOURCE_UNKNOWN,
	    dst_offset, (uint32_t)pitch_bytes, left, top,
	    right - left, bottom - top, 0u, 0u, 0u, 0u, 0u,
	    bytes_per_pixel);
	if (verify_readback) {
		for (uint32_t row = 0u; row < bottom - top; ++row)
			memcpy(vram + dst_offset + (uint64_t)(top + row) * pitch_bytes +
			           (uint64_t)left * bytes_per_pixel,
			       staged.get() + (uint64_t)row * row_bytes, (size_t)row_bytes);
		for (uint32_t row = 0u; row < bottom - top; ++row) {
			const uint8_t *dst = vram + dst_offset +
			    (uint64_t)(top + row) * pitch_bytes + (uint64_t)left * bytes_per_pixel;
			const uint8_t *src = staged.get() + (uint64_t)row * row_bytes;
			for (uint64_t byte = 0u; byte < row_bytes; ++byte) {
				measured.after_hash ^= dst[byte];
				measured.after_hash *= UINT64_C(1099511628211);
				measured.mismatched_bytes += dst[byte] != src[byte] ? 1u : 0u;
			}
		}
	} else {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
		/* host_swap == bytes_per_pixel / 2 is validated above: on a little-endian
		 * host the swap + big-endian VRAM store is the identity on `(const uint8_t *)words`
		 * for 8, 16, and 32 bpp. */
		const uint8_t *src_bytes = (const uint8_t *)words;
		for (uint32_t row = 0u; row < bottom - top; ++row) {
			const uint64_t src_off =
			    ((uint64_t)(top + row - dst_y) * width + (left - dst_x)) *
			    bytes_per_pixel;
			memcpy(vram + dst_offset + (uint64_t)(top + row) * pitch_bytes +
			           (uint64_t)left * bytes_per_pixel,
			       src_bytes + src_off, (size_t)row_bytes);
		}
#else
		for (uint32_t y = top; y < bottom; ++y) {
			uint8_t *dst = vram + dst_offset + (uint64_t)y * pitch_bytes +
			    (uint64_t)left * bytes_per_pixel;
			for (uint32_t x = left; x < right; ++x, dst += bytes_per_pixel) {
				const uint64_t pixel_index = (uint64_t)(y - dst_y) * width + (x - dst_x);
				const uint64_t source_byte = pixel_index * bytes_per_pixel;
				const uint32_t value = ati_r100_swap_dword(
				    words[source_byte / 4u], host_swap);
				const uint32_t shift = (uint32_t)(source_byte & 3u) * 8u;
				const uint32_t pixel = bytes_per_pixel == 4u ? value
				    : bytes_per_pixel == 2u ? (value >> shift) & 0xffffu
				    : (value >> shift) & 0xffu;
				ati_r128_store_pixel(dst, bytes_per_pixel, pixel);
			}
		}
#endif
	}
	*result = measured;
	const bool accepted = !verify_readback ||
	    (measured.after_hash == measured.expected_hash &&
	     measured.mismatched_bytes == 0u);
	/* Only a successful immediate readback is an accepted device write when
	 * readback verification is armed; otherwise the bounds-validated VRAM copy
	 * above commits directly. */
	if (accepted)
		pixel_ledger.accepted();
	return accepted;
}

static bool ati_pm4_copy32(void *, uint32_t src_offset,
                           uint32_t src_pitch_pixels, uint32_t dst_offset,
                           uint32_t dst_pitch_pixels, uint32_t pixel_bytes,
                           uint32_t src_x,
                           uint32_t src_y, uint32_t dst_x, uint32_t dst_y,
                           uint32_t width, uint32_t height)
{
	if (!ati_apertures_on || !fb_aperture_mapped ||
	    (pixel_bytes != 1u && pixel_bytes != 2u && pixel_bytes != 4u) || width == 0u ||
	    height == 0u || (uint64_t)src_x + width > src_pitch_pixels ||
	    (uint64_t)dst_x + width > dst_pitch_pixels)
		return false;
	const uint64_t src_pitch = (uint64_t)src_pitch_pixels * pixel_bytes;
	const uint64_t dst_pitch = (uint64_t)dst_pitch_pixels * pixel_bytes;
	const uint64_t src_first = (uint64_t)src_offset + src_y * src_pitch +
	                           (uint64_t)src_x * pixel_bytes;
	const uint64_t dst_first = (uint64_t)dst_offset + dst_y * dst_pitch +
	                           (uint64_t)dst_x * pixel_bytes;
	const uint64_t row_bytes = (uint64_t)width * pixel_bytes;
	const uint64_t src_last = src_first + (height - 1u) * src_pitch + row_bytes;
	const uint64_t dst_last = dst_first + (height - 1u) * dst_pitch + row_bytes;
	if (src_last > PCI_ATI_DISPLAY_APER_SIZE ||
	    dst_last > PCI_ATI_DISPLAY_APER_SIZE)
		return false;
	AtiR100VisibleWriterProbe writer_probe(
	    "pm4-2d-copy", dst_offset, (uint32_t)dst_pitch, pixel_bytes,
	    dst_x, dst_y, width, height);
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	AtiPixelLedgerWriter pixel_ledger("copy", ATI_PIXEL_SOURCE_COPY,
	    dst_offset, (uint32_t)dst_pitch, dst_x, dst_y, width, height,
	    src_offset, (uint32_t)src_pitch, src_x, src_y, 0u, pixel_bytes);
	/* A lower source can overlap a higher destination in ordinary BitBLTs.
	 * Walk bottom-up in that case; in plain terms, do not overwrite pixels we
	 * have not copied yet. Each row still uses memmove for horizontal overlap. */
	const bool backwards = dst_first > src_first && dst_first < src_last;
	for (uint32_t i = 0; i < height; ++i) {
		const uint32_t row = backwards ? height - 1u - i : i;
		memmove(vram + dst_first + (uint64_t)row * dst_pitch,
		        vram + src_first + (uint64_t)row * src_pitch,
		        (size_t)row_bytes);
	}
	pixel_ledger.accepted();
	return true;
}

struct AtiPM4PresentationCaptureState {
	uint64_t source_row_hash[480];
	uint32_t src_offset, src_pitch_pixels, dst_offset, dst_pitch_pixels;
	uint32_t pixel_bytes, width, height;
	bool before_valid;
};

static AtiPM4PresentationCaptureState ati_pm4_presentation_capture = {};

static uint64_t ati_pm4_presentation_hash_bytes(
	uint64_t hash, const uint8_t *bytes, uint64_t count,
	uint64_t *nonzero_bytes)
{
	for (uint64_t i = 0u; i < count; ++i) {
		hash ^= bytes[i];
		hash *= UINT64_C(1099511628211);
		if (nonzero_bytes != NULL)
			*nonzero_bytes += bytes[i] != 0u ? 1u : 0u;
	}
	return hash;
}

static bool ati_pm4_presentation_bounds(
	uint32_t offset, uint32_t pitch_pixels, uint32_t pixel_bytes,
	uint32_t width, uint32_t height, uint64_t *pitch_bytes,
	uint64_t *row_bytes)
{
	if (!ati_apertures_on || !fb_aperture_mapped || pitch_bytes == NULL ||
	    row_bytes == NULL || (pixel_bytes != 2u && pixel_bytes != 4u) ||
	    pitch_pixels == 0u || width == 0u || height == 0u ||
	    width > pitch_pixels)
		return false;
	*pitch_bytes = (uint64_t)pitch_pixels * pixel_bytes;
	*row_bytes = (uint64_t)width * pixel_bytes;
	if (offset > PCI_ATI_DISPLAY_APER_SIZE ||
	    *row_bytes > PCI_ATI_DISPLAY_APER_SIZE - offset)
		return false;
	/* Divide the remaining aperture before multiplying by height. This makes a
	 * hostile large height fail closed instead of wrapping a plausible `last`. */
	return (uint64_t)(height - 1u) <=
	    (PCI_ATI_DISPLAY_APER_SIZE - offset - *row_bytes) / *pitch_bytes;
}

static bool ati_pm4_presentation_census(
	void *, uint32_t offset, uint32_t pitch_pixels,
	uint32_t pixel_bytes, bool tiled, uint32_t width, uint32_t height,
	AtiRage128PresentationSurfaceCensus *result)
{
	uint64_t pitch_bytes = 0u, row_bytes = 0u;
	/* The present sink currently owns linear color targets. Reject a tiled
	 * descriptor rather than hashing it with linear addressing and reporting a
	 * convincing but unrelated surface. */
	if (result == NULL || tiled || !ati_pm4_presentation_bounds(
	        offset, pitch_pixels, pixel_bytes, width, height,
	        &pitch_bytes, &row_bytes))
		return false;
	const uint8_t *vram =
	    (const uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	AtiRage128PresentationSurfaceCensus census = {};
	census.hash = UINT64_C(14695981039346656037);
	census.bytes = row_bytes * height;
	for (uint32_t row = 0u; row < height; ++row)
		census.hash = ati_pm4_presentation_hash_bytes(
		    census.hash, vram + offset + (uint64_t)row * pitch_bytes,
		    row_bytes, &census.nonzero_bytes);
	*result = census;
	return true;
}

static uint64_t ati_pm4_presentation_now_seconds(void *)
{
	struct timespec now = {};
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0u;
	return (uint64_t)now.tv_sec;
}

static bool ati_pm4_presentation_capture_copy(
	void *, bool after_copy, uint32_t src_offset,
	uint32_t src_pitch_pixels, uint32_t dst_offset,
	uint32_t dst_pitch_pixels, uint32_t pixel_bytes,
	uint32_t width, uint32_t height,
	AtiRage128PresentationCaptureResult *result)
{
	uint64_t src_pitch_bytes = 0u, src_row_bytes = 0u;
	uint64_t dst_pitch_bytes = 0u, dst_row_bytes = 0u;
	/* The device arms only the measured full-screen present. Keep the storage
	 * observer equally narrow so a widened command decoder cannot turn this
	 * bounded 480-row proof into an unbounded allocation or guessed relation. */
	if (result == NULL || width != 640u || height != 480u ||
	    !ati_pm4_presentation_bounds(src_offset, src_pitch_pixels,
	        pixel_bytes, width, height, &src_pitch_bytes, &src_row_bytes) ||
	    !ati_pm4_presentation_bounds(dst_offset, dst_pitch_pixels,
	        pixel_bytes, width, height, &dst_pitch_bytes, &dst_row_bytes) ||
	    src_row_bytes != dst_row_bytes)
		return false;
	const uint8_t *vram =
	    (const uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	if (!after_copy) {
		AtiRage128PresentationCaptureResult before = {};
		before.source_before_hash = UINT64_C(14695981039346656037);
		before.destination_before_hash = UINT64_C(14695981039346656037);
		for (uint32_t row = 0u; row < height; ++row) {
			const uint8_t *source = vram + src_offset +
			    (uint64_t)row * src_pitch_bytes;
			const uint8_t *destination = vram + dst_offset +
			    (uint64_t)row * dst_pitch_bytes;
			ati_pm4_presentation_capture.source_row_hash[row] =
			    ati_pm4_presentation_hash_bytes(
			        UINT64_C(14695981039346656037), source,
			        src_row_bytes, NULL);
			before.source_before_hash = ati_pm4_presentation_hash_bytes(
			    before.source_before_hash, source, src_row_bytes,
			    &before.source_nonzero_bytes);
			before.destination_before_hash = ati_pm4_presentation_hash_bytes(
			    before.destination_before_hash, destination, dst_row_bytes,
			    NULL);
		}
		ati_pm4_presentation_capture.src_offset = src_offset;
		ati_pm4_presentation_capture.src_pitch_pixels = src_pitch_pixels;
		ati_pm4_presentation_capture.dst_offset = dst_offset;
		ati_pm4_presentation_capture.dst_pitch_pixels = dst_pitch_pixels;
		ati_pm4_presentation_capture.pixel_bytes = pixel_bytes;
		ati_pm4_presentation_capture.width = width;
		ati_pm4_presentation_capture.height = height;
		ati_pm4_presentation_capture.before_valid = true;
		before.valid = true;
		*result = before;
		return true;
	}
	if (!ati_pm4_presentation_capture.before_valid ||
	    ati_pm4_presentation_capture.src_offset != src_offset ||
	    ati_pm4_presentation_capture.src_pitch_pixels != src_pitch_pixels ||
	    ati_pm4_presentation_capture.dst_offset != dst_offset ||
	    ati_pm4_presentation_capture.dst_pitch_pixels != dst_pitch_pixels ||
	    ati_pm4_presentation_capture.pixel_bytes != pixel_bytes ||
	    ati_pm4_presentation_capture.width != width ||
	    ati_pm4_presentation_capture.height != height)
		return false;
	result->destination_after_hash = UINT64_C(14695981039346656037);
	result->row_equal = true;
	result->rows_compared = 0u;
	for (uint32_t row = 0u; row < height; ++row) {
		const uint8_t *destination = vram + dst_offset +
		    (uint64_t)row * dst_pitch_bytes;
		const uint64_t row_hash = ati_pm4_presentation_hash_bytes(
		    UINT64_C(14695981039346656037), destination,
		    dst_row_bytes, NULL);
		result->destination_after_hash = ati_pm4_presentation_hash_bytes(
		    result->destination_after_hash, destination, dst_row_bytes, NULL);
		result->row_equal &= row_hash ==
		    ati_pm4_presentation_capture.source_row_hash[row];
		result->rows_compared++;
	}
	ati_pm4_presentation_capture.before_valid = false;
	result->valid = true;
	return true;
}

static bool ati_pm4_frame_lifecycle_publish_cb(
	void *, const AtiRage128FrameLifecycleIdentity *identity)
{
	return ati_frame_lifecycle_publish(identity);
}

static const uint32_t ATI_TEXTURE_UPLOAD_HISTORY_CAP = 1024u;
static AtiRage128TextureUploadHistoryRecord
    ati_texture_upload_history[ATI_TEXTURE_UPLOAD_HISTORY_CAP] = {};
static uint64_t ati_texture_upload_total = 0u;
static uint64_t ati_texture_upload_overwritten = 0u;

/* Retain the exact physical bytes of each bounded upload while its descriptor
 * remains in history. A later sampler can then distinguish "sparse at upload"
 * from "changed after upload" without reconstructing guest texture state from
 * a digest. The cap is the largest admitted 256x256x16 surface; anything larger
 * remains honest unmeasured evidence. */
enum { ATI_TEXTURE_UPLOAD_SNAPSHOT_BYTES_MAX = 256u * 256u * 2u };
struct AtiTextureUploadSnapshot {
	uint64_t seq, extent_begin;
	std::vector<uint8_t> bytes;
};
static AtiTextureUploadSnapshot
    ati_texture_upload_snapshots[ATI_TEXTURE_UPLOAD_HISTORY_CAP];

static void ati_texture_store_upload(AtiRage128TextureUploadHistoryRecord record,
                                     const uint8_t *vram)
{
	AtiRage128StoreTextureUpload(ati_texture_upload_history,
	    ATI_TEXTURE_UPLOAD_HISTORY_CAP, &ati_texture_upload_total,
	    &ati_texture_upload_overwritten, record);
	const uint64_t seq = ati_texture_upload_total;
	AtiTextureUploadSnapshot &snapshot =
	    ati_texture_upload_snapshots[(seq - 1u) % ATI_TEXTURE_UPLOAD_HISTORY_CAP];
	snapshot.seq = 0u;
	snapshot.extent_begin = 0u;
	snapshot.bytes.clear();
	const uint64_t size = record.extent_end > record.extent_begin
	    ? record.extent_end - record.extent_begin : 0u;
	if (vram == NULL || !record.equal || size == 0u ||
	    size > ATI_TEXTURE_UPLOAD_SNAPSHOT_BYTES_MAX ||
	    record.extent_end > PCI_ATI_DISPLAY_APER_SIZE)
		return;
	snapshot.bytes.assign(vram + record.extent_begin, vram + record.extent_end);
	snapshot.seq = seq;
	snapshot.extent_begin = record.extent_begin;
}

static std::atomic<uint64_t> ati_texture_upload_source_nonzero(0u);
static std::atomic<uint64_t> ati_texture_upload_readback_mismatch(0u);
static std::atomic<uint64_t> ati_texture_upload_lower138(0u);
static std::atomic<uint64_t> ati_texture_provenance_joined(0u);
static std::atomic<uint64_t> ati_texture_provenance_nojoin(0u);
static std::atomic<uint64_t> ati_texture_provenance_joined_lower138(0u);
static std::atomic<uint64_t> ati_texture_provenance_joined_lower138_equal(0u);
static std::atomic<uint64_t> ati_texture_surface_nonzero(0u);
static std::atomic<uint64_t> ati_texture_surface_zero(0u);
static std::atomic<uint64_t> ati_texture_surface_oob(0u);
static std::atomic<bool> ati_texture_provenance_report_registered(false);

struct AtiLargeHostdataPending {
	bool armed;
	uint16_t next_y, rows;
	uint32_t descriptor;
	uint64_t producer_seq;
	uint64_t source_hash;
	uint32_t source_nonzero16, source_words16;
};

static AtiLargeHostdataPending ati_large_hostdata_pending = {};
static std::atomic<uint64_t> ati_texture_large_body(0u);
static std::atomic<uint64_t> ati_texture_large_tail(0u);
static std::atomic<uint64_t> ati_texture_large_pair(0u);
static std::atomic<uint64_t> ati_texture_large_reject(0u);
static std::atomic<uint64_t> ati_texture_large256_body(0u);
static std::atomic<uint64_t> ati_texture_large256_tail(0u);
static std::atomic<uint64_t> ati_texture_large256_pair(0u);

struct AtiTextureBilinearProvenance {
	uint8_t slot;
	uint8_t mode;
	uint8_t tap_count;
	uint32_t encoded;
	uint32_t x[4], y[4];
	uint64_t address[4];
	uint32_t raw[4], decoded[4];
};

static void ati_texture_provenance_report(void)
{
	const uint64_t retained = ati_texture_upload_total < ATI_TEXTURE_UPLOAD_HISTORY_CAP
	    ? ati_texture_upload_total : ATI_TEXTURE_UPLOAD_HISTORY_CAP;
	fprintf(stderr,
	        "[ATI-TEX-PROVENANCE] uploads=%llu retained=%llu overwritten=%llu "
	        "source_nonzero=%llu readback_mismatch=%llu lower138=%llu "
	        "samples_joined=%llu samples_nojoin=%llu joined_lower138=%llu "
	        "joined_lower138_equal=%llu surfaces_nonzero=%llu surfaces_zero=%llu "
	        "surfaces_oob=%llu large={body:%llu,tail:%llu,pair:%llu,reject:%llu} "
	        "large256={body:%llu,tail:%llu,pair:%llu}\n",
	        (unsigned long long)ati_texture_upload_total,
	        (unsigned long long)retained,
	        (unsigned long long)ati_texture_upload_overwritten,
	        (unsigned long long)ati_texture_upload_source_nonzero.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_upload_readback_mismatch.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_upload_lower138.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_provenance_joined.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_provenance_nojoin.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_provenance_joined_lower138.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_provenance_joined_lower138_equal.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_surface_nonzero.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_surface_zero.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_surface_oob.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_texture_large_body.load(std::memory_order_relaxed),
	        (unsigned long long)ati_texture_large_tail.load(std::memory_order_relaxed),
	        (unsigned long long)ati_texture_large_pair.load(std::memory_order_relaxed),
	        (unsigned long long)ati_texture_large_reject.load(std::memory_order_relaxed),
	        (unsigned long long)ati_texture_large256_body.load(std::memory_order_relaxed),
	        (unsigned long long)ati_texture_large256_tail.load(std::memory_order_relaxed),
	        (unsigned long long)ati_texture_large256_pair.load(std::memory_order_relaxed));
}

static void ati_texture_provenance_register_report(void)
{
	bool expected = false;
	if (ati_texture_provenance_report_registered.compare_exchange_strong(
	        expected, true, std::memory_order_relaxed))
		atexit(ati_texture_provenance_report);
}

static bool ati_pm4_hostdata32(void *, uint32_t dst_pitch_offset,
                               uint32_t dst_x, uint32_t dst_y,
                               uint32_t width, uint32_t height,
	                               const uint32_t *raster_words,
	                               uint32_t raster_word_count,
	                               bool host_big_endian, uint64_t producer_seq,
	                               uint8_t producer_kind)
{
	const bool large_body = producer_kind ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_BODY_EXPERIMENT;
	const bool large_tail = producer_kind ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_TAIL_EXPERIMENT;
	const bool large256_body = producer_kind ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_BODY_EXPERIMENT;
	const bool large256_tail = producer_kind ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_TAIL_EXPERIMENT;
	const bool large_chunk = large_body || large_tail ||
	    large256_body || large256_tail;
	if (!large_chunk)
		ati_large_hostdata_pending.armed = false;
	/* #2852 G3D-E1 default-off general explicit-form upload. The device has
	 * already required the complete Apple setup form and 10+NUMBER layout;
	 * AtiRage128UploadHostdata16Rect preflights every transformed texel against
	 * the aperture before its first store, so a refusal leaves VRAM unchanged.
	 * No provenance history is appended: this arm is not a measured family. */
	if (producer_kind == ATI_RAGE128_HOSTDATA_PRODUCER_GENERAL16_EXPERIMENT) {
		if (!ati_apertures_on || !fb_aperture_mapped || raster_words == NULL ||
		    !host_big_endian)
			return false;
		uint8_t *general_vram =
		    (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
		return AtiRage128UploadHostdata16Rect(general_vram,
		    PCI_ATI_DISPLAY_APER_SIZE, dst_pitch_offset, dst_x, dst_y, width,
		    height, raster_words, raster_word_count, host_big_endian);
	}
	if (!ati_apertures_on || !fb_aperture_mapped || raster_words == NULL ||
	    dst_x != 0u || (!large_chunk && dst_y != 0u))
		return false;
	const uint32_t dst_pitch_pixels =
	    ((dst_pitch_offset >> 21u) & 0x03ffu) * 8u;
	const uint32_t dst_base = (dst_pitch_offset & 0x001fffffu) * 32u;
	if (large_chunk) {
		const bool exact_shape = host_big_endian && width == 256u &&
		    ((large_body && dst_y == 0u && height == 126u &&
		         raster_word_count == 16128u) ||
		     (large_tail && dst_y == 126u && height == 2u &&
		         raster_word_count == 256u) ||
		     (large256_body && dst_y == 126u && height == 126u &&
		         raster_word_count == 16128u) ||
		     (large256_tail && dst_y == 252u && height == 4u &&
		         raster_word_count == 512u));
		const bool continuation = !large_body;
		const uint32_t full_height = large256_body || large256_tail ? 256u : 128u;
		AtiRage128TextureUploadDescriptor bounded = {};
		const bool descriptor_valid = AtiRage128DecodeHostdata16Descriptor(
		        dst_pitch_offset, 256u, full_height, &bounded) && bounded.tiled &&
		    bounded.pitch_pixels == 256u && (bounded.base & 0xffu) == 0u &&
		    bounded.extent_begin == bounded.base &&
		    bounded.extent_end == (uint64_t)bounded.base + full_height * 512u &&
		    bounded.extent_end <= PCI_ATI_DISPLAY_APER_SIZE;
		AtiRage128TextureWordCensus source = {};
		const bool source_valid = exact_shape && descriptor_valid &&
		    AtiRage128CensusHostdata16(
		    raster_words, raster_word_count, width * height, host_big_endian,
		    &source);
		if (!source_valid || (continuation &&
		        (!ati_large_hostdata_pending.armed ||
		         ati_large_hostdata_pending.descriptor != dst_pitch_offset ||
		         ati_large_hostdata_pending.next_y != dst_y ||
		         producer_seq <= ati_large_hostdata_pending.producer_seq))) {
			ati_large_hostdata_pending.armed = false;
			ati_texture_large_reject.fetch_add(1u, std::memory_order_relaxed);
			return false;
		}
		uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
		if (!AtiRage128UploadHostdata16Rect(vram, PCI_ATI_DISPLAY_APER_SIZE,
		        dst_pitch_offset, dst_x, dst_y, width, height, raster_words,
		        raster_word_count, host_big_endian)) {
			ati_large_hostdata_pending.armed = false;
			ati_texture_large_reject.fetch_add(1u, std::memory_order_relaxed);
			return false;
		}
		if (large_body) {
			ati_large_hostdata_pending.armed = true;
			ati_large_hostdata_pending.descriptor = dst_pitch_offset;
			ati_large_hostdata_pending.next_y = 126u;
			ati_large_hostdata_pending.rows = 0u;
			ati_large_hostdata_pending.source_hash =
			    UINT64_C(14695981039346656037);
			ati_large_hostdata_pending.source_nonzero16 = 0u;
			ati_large_hostdata_pending.source_words16 = 0u;
		}
		uint64_t source_hash = ati_large_hostdata_pending.source_hash;
		uint32_t source_nonzero = ati_large_hostdata_pending.source_nonzero16;
		for (uint32_t pixel = 0u; pixel < width * height; ++pixel) {
			const uint32_t word = raster_words[pixel / 2u];
			uint16_t value = (pixel & 1u) != 0u
			    ? (uint16_t)(word >> 16u) : (uint16_t)word;
			value = AtiRage128Hostdata16(value, host_big_endian);
			source_hash = AtiRage128TextureHash16(source_hash, value);
			source_nonzero += value != 0u ? 1u : 0u;
		}
		ati_large_hostdata_pending.source_hash = source_hash;
		ati_large_hostdata_pending.source_nonzero16 = source_nonzero;
		ati_large_hostdata_pending.source_words16 += source.words16;
		ati_large_hostdata_pending.rows += (uint16_t)height;
		ati_large_hostdata_pending.producer_seq = producer_seq;
		if (large_body || large256_body) {
			ati_large_hostdata_pending.next_y = large_body ? 126u : 252u;
			(large_body ? ati_texture_large_body : ati_texture_large256_body)
			    .fetch_add(1u, std::memory_order_relaxed);
			ati_texture_provenance_register_report();
			return true;
		}

		/* Apple emits exactly 126+2 or 126+126+4 logical rows. Hash in that
		 * row-major order, but read back only after the shared tiled uploader has
		 * assembled the full surface; no partial chunk may enter history. */
		AtiRage128TextureUploadDescriptor full_descriptor = {};
		AtiRage128TextureWordCensus full_readback = {};
		const bool full_valid = AtiRage128DecodeHostdata16Descriptor(
		        dst_pitch_offset, 256u, full_height, &full_descriptor) &&
		    ati_large_hostdata_pending.rows == full_height &&
		    AtiRage128CensusUploadSurface16(vram, PCI_ATI_DISPLAY_APER_SIZE,
		        &full_descriptor, 256u, full_height, &full_readback) &&
		    full_readback.oob16 == 0u &&
		    full_readback.words16 == ati_large_hostdata_pending.source_words16 &&
		    full_readback.hash == source_hash &&
		    full_readback.nonzero16 == source_nonzero;
		AtiRage128TextureUploadHistoryRecord record = {};
		record.producer_seq = producer_seq;
		record.producer_kind = large256_tail
		    ? ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_PAIR_EXPERIMENT
		    : ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_PAIR_EXPERIMENT;
		record.base = full_descriptor.base;
		record.pitch_pixels = full_descriptor.pitch_pixels;
		record.extent_begin = full_descriptor.extent_begin;
		record.extent_end = full_descriptor.extent_end;
		record.tiled = full_descriptor.tiled;
		record.host_big_endian = host_big_endian;
		record.source_hash = source_hash;
		record.source_nonzero16 = source_nonzero;
		record.source_words16 = ati_large_hostdata_pending.source_words16;
		record.readback_hash = full_readback.hash;
		record.readback_nonzero16 = full_readback.nonzero16;
		record.readback_valid = full_valid;
		record.equal = full_valid;
		ati_large_hostdata_pending.armed = false;
		(large256_tail ? ati_texture_large256_tail : ati_texture_large_tail)
		    .fetch_add(1u, std::memory_order_relaxed);
		if (!record.equal) {
			ati_texture_large_reject.fetch_add(1u, std::memory_order_relaxed);
			return false;
		}
		ati_texture_store_upload(record, vram);
		ati_texture_upload_source_nonzero.fetch_add(1u,
		    std::memory_order_relaxed);
		(large256_tail ? ati_texture_large256_pair : ati_texture_large_pair)
		    .fetch_add(1u, std::memory_order_relaxed);
		ati_texture_provenance_register_report();
		return true;
	}
	const bool measured128 = width == 128u && height == 128u &&
	    raster_word_count == 8192u && dst_pitch_pixels == 128u &&
	    (dst_pitch_offset & 0x80000000u) != 0u;
	const bool measured64 = width == 64u && height == 64u &&
	    raster_word_count == 2048u && dst_pitch_pixels == 64u &&
	    (dst_pitch_offset & 0x80000000u) != 0u &&
	    (dst_base & 0xffu) == 0u && dst_base <= PCI_ATI_DISPLAY_APER_SIZE - 8192u;
	/* HOSTDATA authors a linear 32x128/pitch32 allocation; TEX later views the
	 * same contiguous 8 KiB as 128x32/pitch128. Sharing this producer predicate
	 * with the sink test prevents sampler geometry from rejecting real packets. */
	const bool measuredLinear32x128 = AtiRage128IsLinear32x128Hostdata(
	    dst_pitch_offset, width, height, raster_word_count, producer_kind,
	    PCI_ATI_DISPLAY_APER_SIZE);
	const bool measuredTiled256x64 = AtiRage128IsTiled256x64Hostdata(
	    dst_pitch_offset, width, height, raster_word_count, producer_kind,
	    PCI_ATI_DISPLAY_APER_SIZE);
	const bool measured32 = width == 32u && height == 32u &&
	    raster_word_count == 512u && dst_pitch_pixels == 32u &&
	    (dst_pitch_offset & 0x80000000u) == 0u &&
	    (dst_base & 0xffu) == 0u && dst_base <= PCI_ATI_DISPLAY_APER_SIZE - 2048u;
	const bool measuredLower16 = width == 32u && height == 8u &&
	    raster_word_count == 128u && dst_pitch_pixels == 32u &&
	    (dst_pitch_offset & 0x80000000u) == 0u &&
	    (dst_base & 0xffu) == 0u && dst_base <= PCI_ATI_DISPLAY_APER_SIZE - 512u;
	if (!measured128 && !measured64 && !measuredLinear32x128 &&
	    !measuredTiled256x64 &&
	    !measured32 && !measuredLower16)
		return false;
	/* RRG-G04500-C gives a 64-byte by 16-line destination tile and says
	 * HOST_BIG_ENDIAN_EN swaps bytes within each 16-bit word. Apply exactly
	 * those two transforms. Checkerboarding/SURFACE translation is omitted
	 * because neither public source documents it; inventing it would make a
	 * plausible-looking but ungrounded texture. Runs 140043/140904 independently
	 * joined packet-authored 64/TEX6 and 32/TEX5 surfaces, so allocation address
	 * is bounded here rather than frozen to one launch. */
	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	const bool accepted = AtiRage128UploadHostdata16(
	    vram,
	    PCI_ATI_DISPLAY_APER_SIZE, dst_pitch_offset, width, height,
	    raster_words, raster_word_count, host_big_endian);
	if (!accepted)
		return false;

	AtiRage128TextureWordCensus source = {}, readback = {};
	AtiRage128TextureUploadDescriptor descriptor = {};
	const bool source_valid = AtiRage128CensusHostdata16(
	    raster_words, raster_word_count, width * height, host_big_endian,
	    &source);
	const bool descriptor_valid = AtiRage128DecodeHostdata16Descriptor(
	    dst_pitch_offset, width, height, &descriptor);
	const bool readback_valid = descriptor_valid &&
	    AtiRage128CensusUploadSurface16(vram, PCI_ATI_DISPLAY_APER_SIZE,
	        &descriptor, width, height, &readback);
	AtiRage128TextureUploadHistoryRecord record = {};
	record.producer_seq = producer_seq;
	record.producer_kind = producer_kind;
	if (descriptor_valid) {
		record.base = descriptor.base;
		record.pitch_pixels = descriptor.pitch_pixels;
		record.extent_begin = descriptor.extent_begin;
		record.extent_end = descriptor.extent_end;
		record.tiled = descriptor.tiled;
	}
	record.host_big_endian = host_big_endian;
	record.source_hash = source.hash;
	record.source_nonzero16 = source.nonzero16;
	record.source_words16 = source.words16;
	record.readback_hash = readback.hash;
	record.readback_nonzero16 = readback.nonzero16;
	record.readback_valid = readback_valid;
	record.equal = source_valid && readback_valid && readback.oob16 == 0u &&
	    source.words16 == readback.words16 && source.hash == readback.hash &&
	    source.nonzero16 == readback.nonzero16;
	/* The new rectangular family is licensed only by complete immediate
	 * readback. Do not leave a plausible provenance record when scatter or
	 * endian handling differs from the packet's full logical source. */
	if ((measuredLinear32x128 || measuredTiled256x64) && !record.equal)
		return false;
	/* The current authentic run produced 967 uploads before its first useful
	 * sample. Keep 1024 descriptors because TEX6..TEX0 can refer to older slabs
	 * outside the newest TEX7 upload. Physical offset slots ascend while image
	 * assignment is reverse, so neither mip order nor opcode 0x9a is inferred
	 * from recency. Payload bytes are deliberately not retained. */
	ati_texture_store_upload(record, vram);
	if (producer_kind == ATI_RAGE128_HOSTDATA_PRODUCER_LOWER_138_EXPERIMENT)
		ati_texture_upload_lower138.fetch_add(1u, std::memory_order_relaxed);
	if (source_valid && source.nonzero16 != 0u)
		ati_texture_upload_source_nonzero.fetch_add(1u,
		    std::memory_order_relaxed);
	if (!record.equal)
		ati_texture_upload_readback_mismatch.fetch_add(1u,
		    std::memory_order_relaxed);
	ati_texture_provenance_register_report();
	return record.equal;
}

static AtiRage128ProbeDepthClearDisposition ati_pm4_depth_clear_cpu(
    void *, uint32_t byte_offset, uint32_t pitch_pixels,
    uint32_t bytes_per_pixel, bool tiled,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height,
    uint32_t depth)
{
	if (!ati_apertures_on || !fb_aperture_mapped)
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	/* Generalized op=9a depth clear for 16/32-bpp tiled and linear Z. Keep the
	 * memory sink independently bounded and atomic so a late aperture failure
	 * cannot leave a partial Z clear. */
	const bool accepted = AtiRage128ClearDepth(
	    (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE),
	    PCI_ATI_DISPLAY_APER_SIZE, byte_offset, pitch_pixels, bytes_per_pixel,
	    tiled, x, y, width, height, depth);
	return accepted ? ATI_RAGE128_DEPTH_CLEAR_EXECUTED
	                : ATI_RAGE128_DEPTH_CLEAR_REJECTED;
}

struct Vertex3D {
	float x, y, z;
	float rhw;
	uint32_t color;
	float u, v;
	float f;
};

/* Bounded logarithmic texture diagnostics are process-wide so the source
 * contract can still delimit ati_pm4_prim32_cpu at the next declaration. */
static std::atomic<uint64_t> ati_texture_draw_sequence(0u);
static std::atomic<uint64_t> ati_texture_sample_count(0u);
static std::atomic<uint64_t> ati_texture_sample_nonzero(0u);
static std::atomic<uint64_t> ati_texture_sample_oob(0u);
static std::atomic<uint64_t> ati_texture_state_rejected(0u);

/* Filter 0/0 has its own cadence: a busy 5/5 stream must not consume the
 * first/power-of-two samples and make the newly licensed nearest path invisible. */
static std::atomic<uint64_t> ati_nearest00_admitted(0u);
static std::atomic<uint64_t> ati_nearest00_attempted(0u);
static std::atomic<uint64_t> ati_nearest00_valid(0u);
static std::atomic<uint64_t> ati_nearest00_nonzero(0u);
static std::atomic<uint64_t> ati_nearest00_oob(0u);
static std::atomic<uint64_t> ati_nearest00_invalid(0u);
static std::atomic<uint64_t> ati_nearest00_joined(0u);
static std::atomic<uint64_t> ati_nearest00_nojoin(0u);
static std::atomic<bool> ati_nearest00_report_registered(false);

static void ati_nearest00_report(void)
{
	/* Each counter is atomic and monotonic. Report attempted before terminal
	 * counts so an overlapping point sample appears as inflight, not loss. */
	const uint64_t admitted = ati_nearest00_admitted.load(std::memory_order_acquire);
	const uint64_t attempted = ati_nearest00_attempted.load(std::memory_order_acquire);
	const uint64_t valid = ati_nearest00_valid.load(std::memory_order_acquire);
	const uint64_t oob = ati_nearest00_oob.load(std::memory_order_acquire);
	const uint64_t invalid = ati_nearest00_invalid.load(std::memory_order_acquire);
	const uint64_t completed = valid + oob + invalid;
	const uint64_t inflight = attempted >= completed ? attempted - completed : 0u;
	fprintf(stderr,
	        "[ATI-NEAREST00-SUMMARY] admitted=%llu attempted=%llu "
	        "valid=%llu nonzero=%llu oob=%llu invalid=%llu "
	        "completed=%llu inflight=%llu "
	        "trace_joined=%llu trace_nojoin=%llu snapshot=live-atomic\n",
	        (unsigned long long)admitted, (unsigned long long)attempted,
	        (unsigned long long)valid,
	        (unsigned long long)ati_nearest00_nonzero.load(std::memory_order_acquire),
	        (unsigned long long)oob, (unsigned long long)invalid,
	        (unsigned long long)completed,
	        (unsigned long long)inflight,
	        (unsigned long long)ati_nearest00_joined.load(std::memory_order_acquire),
	        (unsigned long long)ati_nearest00_nojoin.load(std::memory_order_acquire));
}

/* Depth is the first post-admission stage capable of rejecting an otherwise
 * valid Ps fragment. Keep exact totals plus logarithmic exemplars without
 * changing the address, compare, or delayed-write rules being diagnosed. */
static std::atomic<uint64_t> ati_depth_covered(0u);
static std::atomic<uint64_t> ati_depth_tested(0u);
static std::atomic<uint64_t> ati_depth_passed(0u);
static std::atomic<uint64_t> ati_depth_rejected(0u);
static std::atomic<uint64_t> ati_depth_written(0u);
static std::atomic<uint64_t> ati_depth_stored_zero(0u);
static std::atomic<uint64_t> ati_depth_stored_ffff(0u);
static std::atomic<uint64_t> ati_depth_stored_other(0u);
static std::atomic<bool> ati_depth_report_registered(false);
/* Per-call rasterizer outcomes for the precursor window. These are plain locals
 * published once per primitive: a per-fragment atomic in the inner loop would
 * cost the default render path, which no diagnostic is allowed to do. */
struct AtiPrimCallStats {
	uint64_t packet_calls;
	uint64_t triangles_clipped, triangles_degenerate, triangles_rastered;
	uint64_t fragments_covered, fragments_color, fragments_depth_written;
	uint64_t texture_fragments, texture_taps, texture_taps_nonzero;
	uint64_t texture_raw_hash;
	uint32_t texture_raw_min, texture_raw_max;
	uint64_t output_rgb_hash;
	uint32_t output_rgb_min, output_rgb_max;
	uint64_t paired_texture_rgb_hash;
	uint32_t paired_texture_rgb_min, paired_texture_rgb_max;
	uint32_t paired_color_fragments;
	uint32_t target_pixel_texture_rgb, target_pixel_output_rgb;
	uint32_t target_pixel_stored;
	uint32_t target_pixel_texture_rgba, target_pixel_fragment_rgba;
	uint32_t target_pixel_combined_rgba, target_pixel_destination_rgba;
	uint32_t target_pixel_output_rgba, target_pixel_misc_3d_state;
	uint32_t global_tex_cntl;
	bool texture_requested, texture_descriptor_valid, texture_enabled;
	bool target_pixel_written;
	uint32_t raster_min_x, raster_max_x, raster_min_y, raster_max_y;
	uint32_t mip_mask;
	/* The exact storage the sampler read, accumulated from decoded texel
	 * addresses. A guessed span at a packed register value would describe
	 * unrelated memory. */
	uint64_t texture_addr_min, texture_addr_max;
	bool raster_valid, texture_addr_valid;
};
static thread_local AtiPrimCallStats ati_prim_call_stats = {};
/* Set only by the device's pre-sink precursor callback, which the device issues
 * only while the default-off observer is bound. With the diagnostic disabled the
 * rasterizer skips every statistic below, so the default render path really does
 * pay nothing rather than merely avoiding atomics. */
static thread_local bool ati_prim_call_stats_active = false;

static void ati_precursor_prim_observe(void *, unsigned phase,
	uint64_t packet_seq, const AtiRage128PrecursorTarget *target)
{
	if (target == NULL)
		return;
	/* The pre-phase only arms the sink's per-call statistics and names the
	 * candidate. Nothing is hashed before the sink runs: the span worth hashing
	 * is the one the primitive actually writes, and that is unknown until it
	 * has written it. */
	if (phase == ATI_RAGE128_PRECURSOR_PRIM_PRE) {
		ati_prim_call_stats_active = true;
		return;
	}
	/* Disarm before doing any work here, so a sink invoked without a pre-phase
	 * (the diagnostic being off) can never inherit a stale armed flag. */
	ati_prim_call_stats_active = false;
	const uint8_t *vram =
	    (const uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	const AtiPrimCallStats stats = ati_prim_call_stats;
	AtiPrecursorPrimEvidence evidence = {};
	evidence.packet_seq = packet_seq;
	evidence.target_dst_base = target->dst_base;
	evidence.target_format = target->format;
	evidence.target_control = target->control;
	evidence.target_tex_cntl = target->tex_cntl;
	evidence.target_tex_combine = target->tex_combine;
	evidence.target_tex_size_pitch = target->tex_size_pitch;
	evidence.target_tex_format = target->tex_format;
	evidence.target_global_tex_cntl = stats.global_tex_cntl;
	evidence.target_texture_requested = stats.texture_requested ? 1u : 0u;
	evidence.target_texture_descriptor_valid =
	    stats.texture_descriptor_valid ? 1u : 0u;
	evidence.target_texture_enabled = stats.texture_enabled ? 1u : 0u;
	evidence.accepted = phase == ATI_RAGE128_PRECURSOR_PRIM_ACCEPTED;
	evidence.triangles_clipped = stats.triangles_clipped;
	evidence.triangles_degenerate = stats.triangles_degenerate;
	evidence.triangles_rastered = stats.triangles_rastered;
	evidence.fragments_covered = stats.fragments_covered;
	evidence.fragments_color = stats.fragments_color;
	evidence.fragments_depth_written = stats.fragments_depth_written;
	evidence.texture_fragments = stats.texture_fragments;
	evidence.texture_mip_mask = stats.mip_mask;
	evidence.texture_taps = stats.texture_taps;
	evidence.texture_taps_nonzero = stats.texture_taps_nonzero;
	evidence.texture_raw_hash = stats.texture_raw_hash;
	evidence.texture_raw_min = stats.texture_raw_min;
	evidence.texture_raw_max = stats.texture_raw_max;
	evidence.output_rgb_hash = stats.output_rgb_hash;
	evidence.output_rgb_min = stats.output_rgb_min;
	evidence.output_rgb_max = stats.output_rgb_max;
	evidence.paired_texture_rgb_hash = stats.paired_texture_rgb_hash;
	evidence.paired_texture_rgb_min = stats.paired_texture_rgb_min;
	evidence.paired_texture_rgb_max = stats.paired_texture_rgb_max;
	evidence.paired_color_fragments = stats.paired_color_fragments;
	evidence.target_pixel_written = stats.target_pixel_written;
	evidence.target_pixel_texture_rgb = stats.target_pixel_texture_rgb;
	evidence.target_pixel_output_rgb = stats.target_pixel_output_rgb;
	evidence.target_pixel_stored = stats.target_pixel_stored;
	evidence.target_pixel_texture_rgba = stats.target_pixel_texture_rgba;
	evidence.target_pixel_fragment_rgba = stats.target_pixel_fragment_rgba;
	evidence.target_pixel_combined_rgba = stats.target_pixel_combined_rgba;
	evidence.target_pixel_destination_rgba = stats.target_pixel_destination_rgba;
	evidence.target_pixel_output_rgba = stats.target_pixel_output_rgba;
	evidence.target_pixel_misc_3d_state = stats.target_pixel_misc_3d_state;
	if (stats.raster_valid) {
		evidence.raster_min_x = stats.raster_min_x;
		evidence.raster_max_x = stats.raster_max_x;
		evidence.raster_min_y = stats.raster_min_y;
		evidence.raster_max_y = stats.raster_max_y;
		evidence.raster_base = target->dst_base;
		evidence.raster_pixel_bytes = target->bytes_per_pixel;
		evidence.raster_pitch_bytes =
		    target->dst_pitch_pixels * target->bytes_per_pixel;
		evidence.raster_hashed = true;
		if (!ati_precursor_raster_read(vram, &evidence,
		        &evidence.raster_hash_after, &evidence.raster_bytes,
		        &evidence.raster_after))
			evidence.raster_hashed = false;
	}
	/* Hash exactly the storage the sampler read. The mip offsets are packed
	 * registers, not byte addresses, so the decoded tap addresses — not a span
	 * at a raw register value — are the only honest source evidence. */
	if (stats.texture_fragments == 0u) {
		evidence.texture_none = true;
	} else if (stats.texture_addr_valid &&
	    stats.texture_addr_max > stats.texture_addr_min &&
	    stats.texture_addr_max <= PCI_ATI_DISPLAY_APER_SIZE &&
	    stats.texture_addr_max - stats.texture_addr_min <=
	        ATI_PRECURSOR_TEXTURE_SPAN_MAX) {
		evidence.texture_addr_min = stats.texture_addr_min;
		evidence.texture_addr_max = stats.texture_addr_max;
		evidence.texture_source_bytes =
		    stats.texture_addr_max - stats.texture_addr_min;
		uint64_t digest = UINT64_C(14695981039346656037);
		for (uint64_t i = 0u; i < evidence.texture_source_bytes; ++i) {
			const uint8_t byte = vram[stats.texture_addr_min + i];
			digest ^= byte;
			digest *= UINT64_C(1099511628211);
			evidence.texture_source_nonzero += byte != 0u ? 1u : 0u;
		}
		evidence.texture_source_hash = digest;
		evidence.texture_source_hashed = true;
		/* Provenance is joined on an address the sampler actually decoded, so a
		 * packed register value can no longer masquerade as a byte address. */
		const AtiRage128TextureUploadHistoryRecord *upload =
		    AtiRage128FindNewestCoveringUpload(ati_texture_upload_history,
		        ATI_TEXTURE_UPLOAD_HISTORY_CAP, stats.texture_addr_min,
		        (uint32_t)evidence.texture_source_bytes);
		if (upload != NULL) {
			evidence.texture_upload_joined = true;
			evidence.texture_upload_seq = upload->seq;
			evidence.texture_upload_hash = upload->source_hash;
			evidence.texture_upload_source_nonzero = upload->source_nonzero16;
			evidence.texture_upload_source_words = upload->source_words16;
			evidence.texture_upload_producer_kind = upload->producer_kind;
			const AtiTextureUploadSnapshot &snapshot =
			    ati_texture_upload_snapshots[
			        (upload->seq - 1u) % ATI_TEXTURE_UPLOAD_HISTORY_CAP];
			const uint64_t offset = stats.texture_addr_min >=
			        snapshot.extent_begin
			    ? stats.texture_addr_min - snapshot.extent_begin : UINT64_MAX;
			if (snapshot.seq == upload->seq && offset != UINT64_MAX &&
			    offset <= snapshot.bytes.size() &&
			    evidence.texture_source_bytes <= snapshot.bytes.size() - offset) {
				const uint8_t *uploaded = snapshot.bytes.data() + offset;
				uint64_t upload_digest = UINT64_C(14695981039346656037);
				for (uint64_t i = 0u; i < evidence.texture_source_bytes; ++i) {
					upload_digest ^= uploaded[i];
					upload_digest *= UINT64_C(1099511628211);
					evidence.texture_upload_range_nonzero +=
					    uploaded[i] != 0u ? 1u : 0u;
				}
				evidence.texture_upload_range_hash = upload_digest;
				evidence.texture_upload_range_hashed = true;
				/* Hashes are reported for diagnosis, but only exact bytes license
				 * the claim that the sampled range still came from this upload. */
				evidence.texture_upload_range_equal = memcmp(uploaded,
				    vram + stats.texture_addr_min,
				    evidence.texture_source_bytes) == 0;
			}
		}
	}
	evidence.valid = true;
	pthread_mutex_lock(&ati_precursor_prim_mutex);
	ati_precursor_prim_ring[packet_seq % ATI_PRECURSOR_PRIM_SLOTS] = evidence;
	ati_precursor_prim_total++;
	const bool writes_panel_probe = evidence.accepted &&
	    evidence.raster_hashed && evidence.target_pixel_written;
	if (writes_panel_probe) {
		ati_region_prim_ring[ati_region_prim_total % ATI_REGION_PRIM_SLOTS] =
		    evidence;
		ati_region_prim_total++;
	}
	pthread_mutex_unlock(&ati_precursor_prim_mutex);
}

static bool ati_depth_logarithmic(uint64_t count)
{
	return count != 0u && (count & (count - 1u)) == 0u;
}

static void ati_depth_report(void)
{
	fprintf(stderr,
	        "[ATI-DEPTH] summary covered=%llu tested=%llu pass=%llu "
	        "reject=%llu fragment_write=%llu stored=%llu/%llu/%llu\n",
	        (unsigned long long)ati_depth_covered.load(std::memory_order_relaxed),
	        (unsigned long long)ati_depth_tested.load(std::memory_order_relaxed),
	        (unsigned long long)ati_depth_passed.load(std::memory_order_relaxed),
	        (unsigned long long)ati_depth_rejected.load(std::memory_order_relaxed),
	        (unsigned long long)ati_depth_written.load(std::memory_order_relaxed),
	        (unsigned long long)ati_depth_stored_zero.load(std::memory_order_relaxed),
	        (unsigned long long)ati_depth_stored_ffff.load(std::memory_order_relaxed),
	        (unsigned long long)ati_depth_stored_other.load(std::memory_order_relaxed));
}

static bool ati_depth_observe_test(uint64_t address, int32_t x, int32_t y,
                                   uint32_t incoming, uint32_t stored,
	                               uint32_t func, bool passed,
	                               uint32_t z_offset, uint32_t z_pitch,
	                               uint32_t z_sten_cntl,
	                               uint32_t texture_cntl,
	                               uint32_t z_mask)
{
	const uint64_t tested = ati_depth_tested.fetch_add(
	    1u, std::memory_order_relaxed) + 1u;
	if (stored == 0u)
		ati_depth_stored_zero.fetch_add(1u, std::memory_order_relaxed);
	else if (stored == z_mask)
		ati_depth_stored_ffff.fetch_add(1u, std::memory_order_relaxed);
	else
		ati_depth_stored_other.fetch_add(1u, std::memory_order_relaxed);
	std::atomic<uint64_t> &result = passed ? ati_depth_passed
	                                      : ati_depth_rejected;
	result.fetch_add(1u, std::memory_order_relaxed);
	if (ati_depth_logarithmic(tested)) {
		fprintf(stderr,
		        "[ATI-DEPTH] test=%llu covered=%llu pass=%llu reject=%llu "
		        "fragment_write=%llu stored=%llu/%llu/%llu tuple=%08llx/%d,%d/"
		        "%04x/%04x/f%u/%c ctx=%08x/%08x/%08x/%08x\n",
		        (unsigned long long)tested,
		        (unsigned long long)ati_depth_covered.load(
		            std::memory_order_relaxed),
		        (unsigned long long)ati_depth_passed.load(
		            std::memory_order_relaxed),
		        (unsigned long long)ati_depth_rejected.load(
		            std::memory_order_relaxed),
		        (unsigned long long)ati_depth_written.load(
		            std::memory_order_relaxed),
		        (unsigned long long)ati_depth_stored_zero.load(
		            std::memory_order_relaxed),
		        (unsigned long long)ati_depth_stored_ffff.load(
		            std::memory_order_relaxed),
		        (unsigned long long)ati_depth_stored_other.load(
		            std::memory_order_relaxed),
		        (unsigned long long)address, x, y, incoming, stored, func,
		        passed ? 'P' : 'R', z_offset, z_pitch, z_sten_cntl,
		        texture_cntl);
	}
	return passed;
}

enum AtiPrimRejectReason {
	ATI_PRIM_REJECT_PRECONDITION = 0,
	ATI_PRIM_REJECT_CONTEXT,
	ATI_PRIM_REJECT_TOPOLOGY,
	ATI_PRIM_REJECT_SCISSOR,
	ATI_PRIM_REJECT_DST_FORMAT,
	ATI_PRIM_REJECT_VC_FORMAT,
	ATI_PRIM_REJECT_VERTEX_SHAPE,
	ATI_PRIM_REJECT_DST_SURFACE,
	ATI_PRIM_REJECT_Z_STATE,
	ATI_PRIM_REJECT_BLEND_STATE,
	ATI_PRIM_REJECT_TEXTURE_STATE,
	ATI_PRIM_REJECT_TEXTURE_MODE,
	ATI_PRIM_REJECT_VERTEX_85,
	ATI_PRIM_REJECT_VERTEX_87,
	ATI_PRIM_REJECT_COUNT
};

enum AtiPrimTextureRejectSubreason {
	ATI_PRIM_TEXTURE_REJECT_DESCRIPTOR = 0,
	ATI_PRIM_TEXTURE_REJECT_ADDRESS_MODE,
	ATI_PRIM_TEXTURE_REJECT_FILTER,
	ATI_PRIM_TEXTURE_REJECT_COMBINE,
	ATI_PRIM_TEXTURE_REJECT_BOTH,
	ATI_PRIM_TEXTURE_REJECT_SUBREASONS
};

static_assert(ATI_PRIM_REJECT_COUNT == ATI_RAGE128_PRIM_SINK_REASONS,
              "primitive sink reason ABI changed");
static AtiRage128PrimSinkLedger ati_prim_sink_ledger = {};
static pthread_mutex_t ati_prim_sink_ledger_mutex = PTHREAD_MUTEX_INITIALIZER;
static std::atomic<uint64_t> ati_prim_sink_entered(0u);
static std::atomic<bool> ati_prim_sink_report_registered(false);
static std::atomic<uint64_t> ati_pm4_host_attempted(0u);
static std::atomic<uint64_t> ati_pm4_host_handled(0u);
static std::atomic<uint64_t> ati_pm4_host_fallback(0u);
static std::atomic<uint64_t>
    ati_pm4_host_fallback_reasons[ATI_PM4_HOST_FALLBACK_COUNT];
static std::atomic<uint64_t>
    ati_pm4_host_state_masks[ATI_PM4_HOST_STATE_COMBINATIONS];
static bool ati_pm4_host_compare = false;
static bool ati_pm4_host_defer = false;
static bool ati_pm4_host_defer_compare = false;
static bool ati_pm4_host_defer_flushing = false;
static bool ati_pm4_host_async_census = false;
static bool ati_pm4_host_async = false;
static bool ati_pm4_host_async_compare = false;
static bool ati_pm4_host_async_chain_census = false;
static bool ati_pm4_host_async_chain = false;
static const size_t ATI_PM4_HOST_DEFER_MAX = 64u;
static const size_t ATI_PM4_HOST_ASYNC_CHAIN_MAX = 4u;
struct AtiPM4HostOwnedCommand {
	AtiPM4HostCommandKind kind;
	AtiPM4HostOwnedRenderRequest draw;
	AtiPM4HostDepthClear16Request depth_clear16;
	AtiPM4HostDepthClearRequest depth_clear;
};
static std::vector<AtiPM4HostOwnedCommand> ati_pm4_host_defer_queue;
static std::vector<AtiPM4HostOwnedCommand> ati_pm4_host_async_pending;
static std::atomic<uint64_t> ati_pm4_host_defer_enqueued(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_executed(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_queued(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_flushes(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_cpu_fallback(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_ownership_fallback(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_max_depth(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_capacity_flushes(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_internal_flushes(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_submitted(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_retired(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_retire_fallback(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_commands(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_appended(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_max_batches(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_ownership_us(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_retire_us(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_max_ownership_us(0u);
static std::atomic<uint64_t> ati_pm4_host_async_exec_max_retire_us(0u);
static uint64_t ati_pm4_host_async_exec_submit_us = 0u;
static size_t ati_pm4_host_async_exec_pending_batches = 0u;
static const uint64_t ATI_PM4_HOST_ASYNC_COMPARE_LIMIT = 16u;
static std::vector<uint8_t> ati_pm4_host_async_compare_clone;
static uint8_t *ati_pm4_host_async_compare_live = NULL;
static size_t ati_pm4_host_async_compare_vram_size = 0u;
static bool ati_pm4_host_async_compare_armed = false;
static std::atomic<uint64_t> ati_pm4_host_async_compare_sources(0u);
static std::atomic<uint64_t> ati_pm4_host_async_compare_completed(0u);
static std::atomic<uint64_t> ati_pm4_host_async_compare_matched(0u);
static std::atomic<uint64_t> ati_pm4_host_async_compare_mismatched(0u);
static std::atomic<uint64_t> ati_pm4_host_async_compare_replay_failed(0u);
static std::atomic<uint64_t> ati_pm4_host_async_compare_retire_failed(0u);
static std::atomic<uint64_t> ati_pm4_host_async_compare_alloc_failed(0u);
static std::atomic<uint64_t> ati_pm4_host_async_compare_diff_bytes(0u);
static std::atomic<uint64_t> ati_pm4_host_async_compare_first(UINT64_MAX);
static std::atomic<uint32_t> ati_pm4_host_async_compare_first_async(0u);
static std::atomic<uint32_t> ati_pm4_host_async_compare_first_sync(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_batch_attempts(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_batch_handled(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_batch_draws(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_batch_fallback(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_mixed_attempts(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_mixed_handled(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_mixed_commands(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_mixed_clears(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_mixed_fallback(0u);
static std::atomic<uint64_t>
    ati_pm4_host_defer_batch_reasons[ATI_PM4_HOST_FALLBACK_COUNT];
static const uint64_t ATI_PM4_HOST_DEFER_COMPARE_LIMIT = 16u;
static std::atomic<uint64_t> ati_pm4_host_defer_compare_completed(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_compare_matched(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_compare_mismatched(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_compare_diff_bytes(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_compare_alloc_failed(0u);
static std::atomic<uint64_t> ati_pm4_host_defer_compare_first(UINT64_MAX);
static std::atomic<uint64_t>
    ati_pm4_host_defer_breaks[ATI_RAGE128_PRIM_FLUSH_REASONS];
static std::atomic<uint64_t> ati_pm4_host_defer_barrier_types[4];
static std::atomic<uint64_t> ati_pm4_host_defer_barrier_type0[2048];
static std::atomic<uint64_t> ati_pm4_host_defer_barrier_type0_dwords[2048];
static std::atomic<uint64_t> ati_pm4_host_defer_barrier_type0_one_reg[2048];
static std::atomic<uint32_t> ati_pm4_host_defer_barrier_type0_first[2048];
static std::atomic<uint64_t> ati_pm4_host_defer_barrier_type0_value_changes[2048];
static const unsigned ATI_PM4_HOST_BARRIER_VALUE_SLOTS = 4u;
static std::atomic<uint32_t>
    ati_pm4_host_defer_barrier_type0_values[2048][ATI_PM4_HOST_BARRIER_VALUE_SLOTS];
static std::atomic<uint32_t>
    ati_pm4_host_defer_barrier_type0_second_values[2048][ATI_PM4_HOST_BARRIER_VALUE_SLOTS];
static std::atomic<uint32_t>
    ati_pm4_host_defer_barrier_type0_last_values[2048][ATI_PM4_HOST_BARRIER_VALUE_SLOTS];
static std::atomic<uint64_t>
    ati_pm4_host_defer_barrier_type0_value_counts[2048][ATI_PM4_HOST_BARRIER_VALUE_SLOTS];
static std::atomic<uint64_t> ati_pm4_host_defer_barrier_type0_value_overflow[2048];
static std::atomic<uint64_t> ati_pm4_host_defer_barrier_type3[256];
/* Observer-only shadow of a future submit/retire split. A capacity flush is the
 * one current boundary after which another fully owned command can be parsed
 * without first needing the completed pixels. Keep the active window on the
 * emulator thread: this measures opportunity and cannot create GPU ownership. */
static bool ati_pm4_host_async_window_active = false;
static uint64_t ati_pm4_host_async_window_start_us = 0u;
static uint64_t ati_pm4_host_async_sources = 0u;
static uint64_t ati_pm4_host_async_closed = 0u;
static uint64_t ati_pm4_host_async_window_commands = 0u;
static uint64_t ati_pm4_host_async_commands = 0u;
static uint64_t ati_pm4_host_async_nonempty = 0u;
static uint64_t ati_pm4_host_async_max_commands = 0u;
static uint64_t ati_pm4_host_async_elapsed_us = 0u;
static uint64_t ati_pm4_host_async_max_elapsed_us = 0u;
static uint64_t ati_pm4_host_async_closes[ATI_RAGE128_PRIM_FLUSH_REASONS + 2u];
/* A second independent submission cannot safely snapshot stale guest color/Z.
 * Measure ordered capacity runs first: only consecutive handled capacity
 * flushes, with no real parser barrier between them, can justify extending one
 * Metal ownership chain instead of inventing parallel framebuffer authority. */
static uint64_t ati_pm4_host_async_chain_sources = 0u;
static uint64_t ati_pm4_host_async_chain_closed = 0u;
static uint64_t ati_pm4_host_async_chain_batches = 0u;
static uint64_t ati_pm4_host_async_chain_closed_batches = 0u;
static uint64_t ati_pm4_host_async_chain_current = 0u;
static uint64_t ati_pm4_host_async_chain_max = 0u;
static uint64_t ati_pm4_host_async_chain_lengths[4];
static const uint64_t ATI_PM4_HOST_COMPARE_LIMIT = 16u;
static std::atomic<uint64_t> ati_pm4_host_compare_completed(0u);
static std::atomic<uint64_t> ati_pm4_host_compare_matched(0u);
static std::atomic<uint64_t> ati_pm4_host_compare_mismatched(0u);
static std::atomic<uint64_t> ati_pm4_host_compare_cpu_rejected(0u);
static std::atomic<uint64_t> ati_pm4_host_compare_nearest(0u);
static std::atomic<uint64_t> ati_pm4_host_compare_trilinear(0u);
static std::atomic<uint64_t> ati_pm4_host_compare_diff_bytes(0u);
static std::atomic<uint64_t> ati_pm4_host_compare_first_address(UINT64_MAX);
static std::atomic<uint32_t> ati_pm4_host_compare_first_before(0u);
static std::atomic<uint32_t> ati_pm4_host_compare_first_metal(0u);
static std::atomic<uint32_t> ati_pm4_host_compare_first_cpu(0u);
static std::atomic<uint64_t>
    ati_prim_texture_reject_counts[ATI_PRIM_TEXTURE_REJECT_SUBREASONS];

struct AtiPrimRejectTuple {
	uint32_t format, control, vertex_words;
	uint16_t context_valid;
	uint32_t context[ATI_RAGE128_3D_CONTEXT_DWORDS];
	uint32_t prim_tex_cntl, prim_tex_combine, tex_size_pitch;
	uint16_t tex_offset_valid;
	uint32_t tex_offset0;
};

struct AtiPrimRejectExemplar {
	AtiPrimRejectTuple tuple;
	uint32_t detail[4];
	bool valid;
	uint8_t mutation;
};

static AtiPrimRejectExemplar ati_prim_reject_first[ATI_PRIM_REJECT_COUNT];

static const char *ati_prim_reject_name(AtiPrimRejectReason reason)
{
	static const char *const names[ATI_PRIM_REJECT_COUNT] = {
	    "precondition", "context", "topology", "scissor", "dst-format",
	    "vc-format", "vertex-shape", "dst-surface", "z-state",
	    "blend-state", "texture-state", "texture-mode", "vertex-85",
	    "vertex-87"
	};
	return (unsigned)reason < ATI_PRIM_REJECT_COUNT ? names[reason] : "invalid";
}

static void ati_pm4_host_compare_report(void)
{
	fprintf(stderr,
	        "[ATI-HOST-3D-COMPARE] per_filter_limit=%llu completed=%llu matched=%llu "
	        "mismatched=%llu cpu_rejected=%llu filters=%llu/%llu diff_bytes=%llu "
	        "first=%016llx/%02x/%02x/%02x oracle=cpu snapshot=full-vram\n",
	        (unsigned long long)ATI_PM4_HOST_COMPARE_LIMIT,
	        (unsigned long long)ati_pm4_host_compare_completed.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_compare_matched.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_compare_mismatched.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_compare_cpu_rejected.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_compare_nearest.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_compare_trilinear.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_compare_diff_bytes.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_compare_first_address.load(
	            std::memory_order_acquire),
	        ati_pm4_host_compare_first_before.load(std::memory_order_acquire),
	        ati_pm4_host_compare_first_metal.load(std::memory_order_acquire),
	        ati_pm4_host_compare_first_cpu.load(std::memory_order_acquire));
}

static void ati_pm4_host_async_census_report(void)
{
	const uint64_t open = ati_pm4_host_async_window_active ? 1u : 0u;
	fprintf(stderr,
	        "[ATI-HOST-3D-ASYNC-CENSUS] enabled=%u sources=%llu closed=%llu "
	        "open=%llu conserve=%u commands=%llu nonempty=%llu max_commands=%llu "
	        "elapsed_us=%llu max_elapsed_us=%llu "
	        "closes=%llu/%llu/%llu/%llu/%llu observer=shadow-capacity-window\n",
	        ati_pm4_host_async_census ? 1u : 0u,
	        (unsigned long long)ati_pm4_host_async_sources,
	        (unsigned long long)ati_pm4_host_async_closed,
	        (unsigned long long)open,
	        ati_pm4_host_async_sources == ati_pm4_host_async_closed + open ? 1u : 0u,
	        (unsigned long long)ati_pm4_host_async_commands,
	        (unsigned long long)ati_pm4_host_async_nonempty,
	        (unsigned long long)ati_pm4_host_async_max_commands,
	        (unsigned long long)ati_pm4_host_async_elapsed_us,
	        (unsigned long long)ati_pm4_host_async_max_elapsed_us,
	        (unsigned long long)ati_pm4_host_async_closes[0],
	        (unsigned long long)ati_pm4_host_async_closes[1],
	        (unsigned long long)ati_pm4_host_async_closes[2],
	        (unsigned long long)ati_pm4_host_async_closes[3],
	        (unsigned long long)ati_pm4_host_async_closes[4]);
}

static void ati_pm4_host_async_compare_report(void)
{
	const uint64_t sources = ati_pm4_host_async_compare_sources.load(
	    std::memory_order_acquire);
	const uint64_t completed = ati_pm4_host_async_compare_completed.load(
	    std::memory_order_acquire);
	const uint64_t replay_failed = ati_pm4_host_async_compare_replay_failed.load(
	    std::memory_order_acquire);
	const uint64_t retire_failed = ati_pm4_host_async_compare_retire_failed.load(
	    std::memory_order_acquire);
	const uint64_t pending = ati_pm4_host_async_compare_armed ? 1u : 0u;
	fprintf(stderr,
	        "[ATI-HOST-3D-ASYNC-COMPARE] enabled=%u limit=%llu sources=%llu "
	        "completed=%llu matched=%llu mismatched=%llu replay_failed=%llu "
	        "retire_failed=%llu pending=%llu conserve=%u result_conserve=%u "
	        "alloc_failed=%llu diff_bytes=%llu first=%016llx/%02x/%02x "
	        "oracle=sync-metal snapshot=full-vram authority=async\n",
	        ati_pm4_host_async_compare ? 1u : 0u,
	        (unsigned long long)ATI_PM4_HOST_ASYNC_COMPARE_LIMIT,
	        (unsigned long long)sources,
	        (unsigned long long)completed,
	        (unsigned long long)ati_pm4_host_async_compare_matched.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_async_compare_mismatched.load(
	            std::memory_order_acquire),
	        (unsigned long long)replay_failed,
	        (unsigned long long)retire_failed,
	        (unsigned long long)pending,
	        sources == completed + replay_failed + retire_failed + pending ? 1u : 0u,
	        completed == ati_pm4_host_async_compare_matched.load(
	            std::memory_order_relaxed) +
	            ati_pm4_host_async_compare_mismatched.load(
	                std::memory_order_relaxed) ? 1u : 0u,
	        (unsigned long long)ati_pm4_host_async_compare_alloc_failed.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_async_compare_diff_bytes.load(
	            std::memory_order_acquire),
	        (unsigned long long)ati_pm4_host_async_compare_first.load(
	            std::memory_order_acquire),
	        ati_pm4_host_async_compare_first_async.load(std::memory_order_acquire),
	        ati_pm4_host_async_compare_first_sync.load(std::memory_order_acquire));
}

static void ati_pm4_host_async_chain_census_report(void)
{
	const uint64_t open = ati_pm4_host_async_chain_current != 0u ? 1u : 0u;
	fprintf(stderr,
	        "[ATI-HOST-3D-ASYNC-CHAIN] enabled=%u sources=%llu closed=%llu "
	        "open=%llu conserve=%u batches=%llu closed_batches=%llu "
	        "open_batches=%llu batch_conserve=%u max=%llu lengths=%llu/%llu/%llu/%llu "
	        "observer=handled-consecutive-capacity\n",
	        ati_pm4_host_async_chain_census ? 1u : 0u,
	        (unsigned long long)ati_pm4_host_async_chain_sources,
	        (unsigned long long)ati_pm4_host_async_chain_closed,
	        (unsigned long long)open,
	        ati_pm4_host_async_chain_sources ==
	            ati_pm4_host_async_chain_closed + open ? 1u : 0u,
	        (unsigned long long)ati_pm4_host_async_chain_batches,
	        (unsigned long long)ati_pm4_host_async_chain_closed_batches,
	        (unsigned long long)ati_pm4_host_async_chain_current,
	        ati_pm4_host_async_chain_batches ==
	            ati_pm4_host_async_chain_closed_batches +
	                ati_pm4_host_async_chain_current ? 1u : 0u,
	        (unsigned long long)ati_pm4_host_async_chain_max,
	        (unsigned long long)ati_pm4_host_async_chain_lengths[0],
	        (unsigned long long)ati_pm4_host_async_chain_lengths[1],
	        (unsigned long long)ati_pm4_host_async_chain_lengths[2],
	        (unsigned long long)ati_pm4_host_async_chain_lengths[3]);
}

static void ati_pm4_host_defer_report(void)
{
	const uint64_t enqueued = ati_pm4_host_defer_enqueued.load(
	    std::memory_order_acquire);
	const uint64_t executed = ati_pm4_host_defer_executed.load(
	    std::memory_order_acquire);
	const uint64_t queued = ati_pm4_host_defer_queued.load(
	    std::memory_order_acquire);
	const uint64_t batch_fallback = ati_pm4_host_defer_batch_fallback.load(
	    std::memory_order_relaxed);
	const uint64_t batch_state = ati_pm4_host_defer_batch_reasons[
	    ATI_PM4_HOST_FALLBACK_STATE].load(std::memory_order_relaxed);
	const uint64_t batch_resource = ati_pm4_host_defer_batch_reasons[
	    ATI_PM4_HOST_FALLBACK_RESOURCE].load(std::memory_order_relaxed);
	const uint64_t batch_command = ati_pm4_host_defer_batch_reasons[
	    ATI_PM4_HOST_FALLBACK_COMMAND].load(std::memory_order_relaxed);
	const uint64_t packet_breaks = ati_pm4_host_defer_breaks[
	    ATI_RAGE128_PRIM_FLUSH_PACKET].load(std::memory_order_relaxed);
	const uint64_t async_submitted = ati_pm4_host_async_exec_submitted.load(
	    std::memory_order_relaxed);
	const uint64_t async_appended = ati_pm4_host_async_exec_appended.load(
	    std::memory_order_relaxed);
	const uint64_t async_commands = ati_pm4_host_async_exec_commands.load(
	    std::memory_order_relaxed);
	const uint64_t barrier_type_sum =
	    ati_pm4_host_defer_barrier_types[0].load(std::memory_order_relaxed) +
	    ati_pm4_host_defer_barrier_types[1].load(std::memory_order_relaxed) +
	    ati_pm4_host_defer_barrier_types[2].load(std::memory_order_relaxed) +
	    ati_pm4_host_defer_barrier_types[3].load(std::memory_order_relaxed);
	fprintf(stderr,
	        "[ATI-HOST-3D-DEFER] enabled=%u enqueued=%llu executed=%llu "
	        "queued=%llu conserve=%u flushes=%llu cpu_fallback=%llu "
	        "ownership_fallback=%llu max_depth=%llu limit=%zu capacity_flushes=%llu "
	        "internal_flushes=%llu batch=%llu/%llu/%llu/%llu "
	        "batch_reasons=%llu/%llu/%llu/%llu "
	        "mixed=%llu/%llu/%llu/%llu/%llu "
	        "compare=%llu/%llu/%llu/%llu/%llu first=%016llx "
	        "breaks=%llu/%llu/%llu barrier_types=%llu/%llu/%llu/%llu "
	        "barrier_conserve=%u\n",
	        ati_pm4_host_defer ? 1u : 0u,
	        (unsigned long long)enqueued,
	        (unsigned long long)executed,
	        (unsigned long long)queued,
	        enqueued == executed + queued ? 1u : 0u,
	        (unsigned long long)ati_pm4_host_defer_flushes.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_cpu_fallback.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_ownership_fallback.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_max_depth.load(
	            std::memory_order_relaxed),
	        ATI_PM4_HOST_DEFER_MAX,
	        (unsigned long long)ati_pm4_host_defer_capacity_flushes.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_internal_flushes.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_batch_attempts.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_batch_handled.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_batch_draws.load(
	            std::memory_order_relaxed),
	        (unsigned long long)batch_fallback,
	        (unsigned long long)batch_state,
	        (unsigned long long)batch_resource,
	        (unsigned long long)batch_command,
	        (unsigned long long)(batch_fallback - batch_state -
	            batch_resource - batch_command),
	        (unsigned long long)ati_pm4_host_defer_mixed_attempts.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_mixed_handled.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_mixed_commands.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_mixed_clears.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_mixed_fallback.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_compare_completed.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_compare_matched.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_compare_mismatched.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_compare_diff_bytes.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_compare_alloc_failed.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_compare_first.load(
	            std::memory_order_relaxed),
	        (unsigned long long)packet_breaks,
	        (unsigned long long)ati_pm4_host_defer_breaks[
	            ATI_RAGE128_PRIM_FLUSH_REJECT].load(std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_breaks[
	            ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT].load(
	                std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_barrier_types[0].load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_barrier_types[1].load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_barrier_types[2].load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_defer_barrier_types[3].load(
	            std::memory_order_relaxed),
	        barrier_type_sum == packet_breaks ? 1u : 0u);
	fprintf(stderr,
	        "[ATI-HOST-3D-ASYNC] enabled=%u pending=%zu submitted=%llu "
	        "retired=%llu retire_fallback=%llu commands=%llu conserve=%u "
	        "chain=%u appended=%llu pending_batches=%zu max_batches=%llu "
	        "command_conserve=%u "
	        "ownership_us=%llu retire_us=%llu max=%llu/%llu\n",
	        ati_pm4_host_async ? 1u : 0u,
	        ati_pm4_host_async_pending.size(),
	        (unsigned long long)ati_pm4_host_async_exec_submitted.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_async_exec_retired.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_async_exec_retire_fallback.load(
	            std::memory_order_relaxed),
	        (unsigned long long)async_commands,
	        async_submitted ==
	            ati_pm4_host_async_exec_retired.load(std::memory_order_relaxed) +
	            (ati_pm4_host_async_pending.empty() ? 0u : 1u) ? 1u : 0u,
	        ati_pm4_host_async_chain ? 1u : 0u,
	        (unsigned long long)ati_pm4_host_async_exec_appended.load(
	            std::memory_order_relaxed),
	        ati_pm4_host_async_exec_pending_batches,
	        (unsigned long long)ati_pm4_host_async_exec_max_batches.load(
	            std::memory_order_relaxed),
	        async_commands ==
	            (async_submitted + async_appended) * ATI_PM4_HOST_DEFER_MAX ? 1u : 0u,
	        (unsigned long long)ati_pm4_host_async_exec_ownership_us.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_async_exec_retire_us.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_async_exec_max_ownership_us.load(
	            std::memory_order_relaxed),
	        (unsigned long long)ati_pm4_host_async_exec_max_retire_us.load(
	            std::memory_order_relaxed));
	for (unsigned reg = 0u; reg < 2048u; ++reg) {
		const uint64_t count = ati_pm4_host_defer_barrier_type0[reg].load(
		    std::memory_order_relaxed);
		if (count != 0u)
			fprintf(stderr,
			        "[ATI-HOST-3D-BARRIER] type=0 reg=%04x count=%llu "
			        "dwords=%llu one_reg=%llu first=%08x changes=%llu\n",
			        reg * 4u, (unsigned long long)count,
			        (unsigned long long)ati_pm4_host_defer_barrier_type0_dwords[reg].load(
			            std::memory_order_relaxed),
			        (unsigned long long)ati_pm4_host_defer_barrier_type0_one_reg[reg].load(
			            std::memory_order_relaxed),
			        ati_pm4_host_defer_barrier_type0_first[reg].load(
			            std::memory_order_relaxed),
			        (unsigned long long)ati_pm4_host_defer_barrier_type0_value_changes[reg].load(
			            std::memory_order_relaxed));
		for (unsigned slot = 0u; slot < ATI_PM4_HOST_BARRIER_VALUE_SLOTS; ++slot) {
			const uint64_t value_count =
			    ati_pm4_host_defer_barrier_type0_value_counts[reg][slot].load(
			        std::memory_order_acquire);
			if (value_count != 0u)
				fprintf(stderr,
				        "[ATI-HOST-3D-BARRIER-VALUE] reg=%04x first=%08x "
				        "second=%08x last=%08x "
				        "count=%llu\n",
				        reg * 4u,
				        ati_pm4_host_defer_barrier_type0_values[reg][slot].load(
				            std::memory_order_relaxed),
				        ati_pm4_host_defer_barrier_type0_second_values[reg][slot].load(
				            std::memory_order_relaxed),
				        ati_pm4_host_defer_barrier_type0_last_values[reg][slot].load(
				            std::memory_order_relaxed),
				        (unsigned long long)value_count);
		}
		const uint64_t value_overflow =
		    ati_pm4_host_defer_barrier_type0_value_overflow[reg].load(
		        std::memory_order_relaxed);
		if (value_overflow != 0u)
			fprintf(stderr,
			        "[ATI-HOST-3D-BARRIER-VALUE] reg=%04x overflow=%llu "
			        "slots=%u\n",
			        reg * 4u, (unsigned long long)value_overflow,
			        ATI_PM4_HOST_BARRIER_VALUE_SLOTS);
	}
	for (unsigned opcode = 0u; opcode < 256u; ++opcode) {
		const uint64_t count = ati_pm4_host_defer_barrier_type3[opcode].load(
		    std::memory_order_relaxed);
		if (count != 0u)
			fprintf(stderr, "[ATI-HOST-3D-BARRIER] type=3 opcode=%02x count=%llu\n",
			        opcode, (unsigned long long)count);
	}
}

static void ati_prim_sink_report(void)
{
	pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
	uint64_t reason_sum = 0u;
	uint64_t mutation_sum = 0u;
	for (unsigned i = 0u; i < ATI_PRIM_REJECT_COUNT; ++i)
	{
		reason_sum += ati_prim_sink_ledger.reason[i];
		for (unsigned mutation = 0u; mutation < 4u; ++mutation)
			mutation_sum += ati_prim_sink_ledger.mutation[i][mutation];
	}
	uint64_t texture_sub_sum = 0u;
	for (unsigned i = 0u; i < ATI_PRIM_TEXTURE_REJECT_SUBREASONS; ++i)
		texture_sub_sum += ati_prim_texture_reject_counts[i].load(
		    std::memory_order_relaxed);
	const uint64_t calls = ati_prim_sink_ledger.calls;
	const uint64_t accepted = ati_prim_sink_ledger.accepted;
	const uint64_t rejected = ati_prim_sink_ledger.rejected;
	const uint64_t entered = ati_prim_sink_entered.load(std::memory_order_acquire);
	const uint64_t inflight = entered >= calls ? entered - calls : 0u;
	const uint64_t host_attempted = ati_pm4_host_attempted.load(
	    std::memory_order_relaxed);
	const uint64_t host_handled = ati_pm4_host_handled.load(
	    std::memory_order_relaxed);
	const uint64_t host_fallback = ati_pm4_host_fallback.load(
	    std::memory_order_relaxed);
	const uint64_t host_completed = host_handled + host_fallback;
	const uint64_t host_inflight = host_attempted >= host_completed
	    ? host_attempted - host_completed : 0u;
	uint64_t host_reason_sum = 0u;
	for (unsigned i = 1u; i < ATI_PM4_HOST_FALLBACK_COUNT; ++i)
		host_reason_sum += ati_pm4_host_fallback_reasons[i].load(
		    std::memory_order_relaxed);
	uint64_t host_state_sum = 0u;
	for (unsigned i = 1u; i < ATI_PM4_HOST_STATE_COMBINATIONS; ++i)
		host_state_sum += ati_pm4_host_state_masks[i].load(
		    std::memory_order_relaxed);
	/* Device sink rejection is the callback-false ledger; total device rejection
	 * also includes failures before the callback. Exit may overlap the owner
	 * thread, so device parity has no truthful atexit snapshot and stays unknown. */
	fprintf(stderr,
	        "[ATI-PRIM-SINK] entered=%llu completed=%llu inflight=%llu "
	        "calls=%llu accepted=%llu rejected=%llu "
	        "reason_sum=%llu conserve=%u mutation_sum=%llu mutation_conserve=%u "
	        "texture_sub_sum=%llu texture_conserve=%u "
	        "device_parity=unknown-atexit reasons={",
	        (unsigned long long)entered, (unsigned long long)calls,
	        (unsigned long long)inflight,
	        (unsigned long long)calls, (unsigned long long)accepted,
	        (unsigned long long)rejected, (unsigned long long)reason_sum,
	        AtiRage128PrimSinkConserves(&ati_prim_sink_ledger) ? 1u : 0u,
	        (unsigned long long)mutation_sum,
	        mutation_sum == rejected ? 1u : 0u,
	        (unsigned long long)texture_sub_sum,
	        texture_sub_sum == ati_prim_sink_ledger.reason[
	            ATI_PRIM_REJECT_TEXTURE_STATE]
	            ? 1u : 0u);
	for (unsigned i = 0u; i < ATI_PRIM_REJECT_COUNT; ++i)
		fprintf(stderr, "%s%s:%llu", i ? "," : "",
		        ati_prim_reject_name((AtiPrimRejectReason)i),
		        (unsigned long long)ati_prim_sink_ledger.reason[i]);
	fprintf(stderr, "} texture_sub={descriptor:%llu,address-mode:%llu,filter:%llu,combine:%llu,both:%llu} "
	        "host={requested:%s,platform:%s,resolved:%s,attempted:%llu,completed:%llu,inflight:%llu,"
	        "handled:%llu,fallback:%llu,conserve:%u,"
	        "reason_sum:%llu,reason_conserve:%u,reasons:{",
	        (unsigned long long)ati_prim_texture_reject_counts[
	            ATI_PRIM_TEXTURE_REJECT_DESCRIPTOR].load(std::memory_order_relaxed),
	        (unsigned long long)ati_prim_texture_reject_counts[
	            ATI_PRIM_TEXTURE_REJECT_ADDRESS_MODE].load(std::memory_order_relaxed),
	        (unsigned long long)ati_prim_texture_reject_counts[
	            ATI_PRIM_TEXTURE_REJECT_FILTER].load(std::memory_order_relaxed),
	        (unsigned long long)ati_prim_texture_reject_counts[
	            ATI_PRIM_TEXTURE_REJECT_COMBINE].load(std::memory_order_relaxed),
	        (unsigned long long)ati_prim_texture_reject_counts[
	            ATI_PRIM_TEXTURE_REJECT_BOTH].load(std::memory_order_relaxed),
	        AtiPM4HostBackendName(ati_pm4_host_backend),
	        AtiPM4HostPlatformName(ati_pm4_host_backend),
	        AtiPM4HostBackendName(AtiPM4HostBackendResolve(ati_pm4_host_backend)),
	        (unsigned long long)host_attempted,
	        (unsigned long long)host_completed,
	        (unsigned long long)host_inflight,
	        (unsigned long long)host_handled,
	        (unsigned long long)host_fallback,
	        host_attempted == host_completed + host_inflight ? 1u : 0u,
	        (unsigned long long)host_reason_sum,
	        host_reason_sum == host_fallback ? 1u : 0u);
	for (unsigned i = 1u; i < ATI_PM4_HOST_FALLBACK_COUNT; ++i)
		fprintf(stderr, "%s%s:%llu", i > 1u ? "," : "",
		        AtiPM4HostFallbackReasonName((AtiPM4HostFallbackReason)i),
		        (unsigned long long)ati_pm4_host_fallback_reasons[i].load(
		            std::memory_order_relaxed));
	fprintf(stderr, "},state_sum:%llu,state_conserve:%u,state_masks:{",
	        (unsigned long long)host_state_sum,
	        host_state_sum == ati_pm4_host_fallback_reasons[
	            ATI_PM4_HOST_FALLBACK_STATE].load(std::memory_order_relaxed)
	            ? 1u : 0u);
	for (unsigned i = 1u; i < ATI_PM4_HOST_STATE_COMBINATIONS; ++i)
		fprintf(stderr, "%s%x:%llu", i > 1u ? "," : "", i,
		        (unsigned long long)ati_pm4_host_state_masks[i].load(
		            std::memory_order_relaxed));
	fprintf(stderr, "}}\n");
	for (unsigned i = 0u; i < ATI_PRIM_REJECT_COUNT; ++i) {
		const AtiPrimRejectExemplar &first = ati_prim_reject_first[i];
		if (!first.valid)
			continue;
		const AtiPrimRejectTuple &tuple = first.tuple;
		fprintf(stderr,
		        "[ATI-PRIM-SINK-FIRST] reason=%s fmt=%08x ctl=%08x words=%u "
		        "valid=%03x dst=%08x gmc=%08x tex=%08x misc=%08x "
		        "prim=%08x/%08x/%08x off=%04x/%08x "
		        "detail=%08x/%08x/%08x/%08x mutation=%u "
		        "classes=%llu/%llu/%llu/%llu\n",
		        ati_prim_reject_name((AtiPrimRejectReason)i), tuple.format,
		        tuple.control, tuple.vertex_words, tuple.context_valid,
		        tuple.context[ATI_RAGE128_CTX_DST_PITCH_OFFSET],
		        tuple.context[ATI_RAGE128_CTX_GUI_MASTER_CNTL],
		        tuple.context[ATI_RAGE128_CTX_TEX_CNTL],
		        tuple.context[ATI_RAGE128_CTX_MISC_3D_STATE],
		        tuple.prim_tex_cntl, tuple.prim_tex_combine,
		        tuple.tex_size_pitch, tuple.tex_offset_valid, tuple.tex_offset0,
		        first.detail[0], first.detail[1], first.detail[2],
		        first.detail[3], (unsigned)first.mutation,
		        (unsigned long long)ati_prim_sink_ledger.mutation[i][0],
		        (unsigned long long)ati_prim_sink_ledger.mutation[i][1],
		        (unsigned long long)ati_prim_sink_ledger.mutation[i][2],
			        (unsigned long long)ati_prim_sink_ledger.mutation[i][3]);
	}
	pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
}

extern "C" bool NSATIRage128PsCountersSnapshot(
	NSATIRage128PsCounterSnapshot *snapshot)
{
	if (snapshot == NULL)
		return false;
	memset(snapshot, 0, sizeof(*snapshot));
	snapshot->abi_version = 1u;
	snapshot->struct_size = sizeof(*snapshot);
	if (!ati_frame_lifecycle_enabled())
		return false;
	static_assert(NS_ATI_RAGE128PS_SINK_REASONS == ATI_PRIM_REJECT_COUNT,
	    "Rage128Ps live counter reason ABI changed");
	/* Hold both ledgers at the RFB cut so a primitive completion cannot land on
	 * one side of the snapshot while its resulting frame copy lands on another. */
	pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
	pthread_mutex_lock(&ati_frame_lifecycle_mutex);
	snapshot->sink_entered = ati_prim_sink_entered.load(std::memory_order_acquire);
	snapshot->sink_calls = ati_prim_sink_ledger.calls;
	snapshot->sink_accepted = ati_prim_sink_ledger.accepted;
	snapshot->sink_rejected = ati_prim_sink_ledger.rejected;
	for (unsigned i = 0u; i < ATI_PRIM_REJECT_COUNT; ++i) {
		snapshot->sink_reason[i] = ati_prim_sink_ledger.reason[i];
		snapshot->sink_reason_sum += ati_prim_sink_ledger.reason[i];
	}
	snapshot->copy_callbacks = ati_frame_lifecycle_copy_callbacks;
	snapshot->copy_invalid = ati_frame_lifecycle_copy_invalid;
	snapshot->copy_published = ati_frame_lifecycle_published;
	snapshot->sink_conserve =
	    snapshot->sink_calls == snapshot->sink_accepted + snapshot->sink_rejected &&
	    snapshot->sink_reason_sum == snapshot->sink_rejected;
	snapshot->valid = 1u;
	pthread_mutex_unlock(&ati_frame_lifecycle_mutex);
	pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
	return true;
}

static bool ati_pm4_prim_reject(AtiPrimRejectReason reason,
	                            const AtiPrimRejectTuple &tuple,
	                            uint32_t detail0 = 0u, uint32_t detail1 = 0u,
	                            uint32_t detail2 = 0u, uint32_t detail3 = 0u,
	                            uint8_t mutation = 0u)
{
	/* Reject telemetry must never wrap into a false zero during a long game.
	 * Logarithmic emission keeps the evidence bounded while retaining first and
	 * late-phase state tuples for failures whose guest-authored state changes. */
	pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
	bool first = false;
	AtiRage128PrimSinkReject(&ati_prim_sink_ledger, reason, mutation, &first);
	const uint64_t count = ati_prim_sink_ledger.reason[reason];
	if (first) {
		/* The mutex publishes the terminal count and immutable exemplar together;
		 * an overlapping exit observer cannot see a partial reject record. */
		ati_prim_reject_first[reason].tuple = tuple;
		ati_prim_reject_first[reason].detail[0] = detail0;
		ati_prim_reject_first[reason].detail[1] = detail1;
		ati_prim_reject_first[reason].detail[2] = detail2;
		ati_prim_reject_first[reason].detail[3] = detail3;
		ati_prim_reject_first[reason].mutation = mutation & 3u;
		ati_prim_reject_first[reason].valid = true;
	}
	const bool should_log = count == 1u || (count & (count - 1u)) == 0u;
	pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
	if (!should_log)
		return false;
	fprintf(stderr,
	        "[ATI-PRIM-REJECT] reason=%s count=%llu fmt=%08x ctl=%08x "
	        "words=%u valid=%03x dst=%08x gmc=%08x sc=%08x/%08x "
	        "z=%08x/%08x/%08x tex=%08x misc=%08x "
	        "prim=%08x/%08x/%08x off=%04x/%08x detail=%08x/%08x/%08x/%08x mutation=%u\n",
	        ati_prim_reject_name(reason), (unsigned long long)count,
	        tuple.format, tuple.control, tuple.vertex_words,
	        tuple.context_valid,
	        tuple.context[ATI_RAGE128_CTX_DST_PITCH_OFFSET],
	        tuple.context[ATI_RAGE128_CTX_GUI_MASTER_CNTL],
	        tuple.context[ATI_RAGE128_CTX_SC_TOP_LEFT],
	        tuple.context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT],
	        tuple.context[ATI_RAGE128_CTX_Z_OFFSET],
	        tuple.context[ATI_RAGE128_CTX_Z_PITCH],
	        tuple.context[ATI_RAGE128_CTX_Z_STEN_CNTL],
	        tuple.context[ATI_RAGE128_CTX_TEX_CNTL],
	        tuple.context[ATI_RAGE128_CTX_MISC_3D_STATE],
	        tuple.prim_tex_cntl, tuple.prim_tex_combine,
	        tuple.tex_size_pitch, tuple.tex_offset_valid, tuple.tex_offset0,
	        detail0, detail1, detail2, detail3, (unsigned)(mutation & 3u));
	return false;
}

static bool ati_pm4_prim32_cpu(void *, uint32_t format, uint32_t control,
                           const uint32_t *vertex_words, uint32_t copy_words,
	                           const uint32_t *context,
	                           uint16_t context_valid,
	                           uint32_t scale_3d_cntl,
	                           uint32_t fpu_setup,
	                           bool fpu_setup_valid,
	                           uint32_t constant_color,
	                           bool constant_color_valid,
	                           uint32_t mc_src1_cntl,
	                           bool mc_src1_cntl_valid,
	                           uint32_t prim_tex_cntl,
	                           uint32_t prim_tex_combine,
	                           uint32_t tex_size_pitch,
	                           const uint32_t *tex_offsets,
	                           uint16_t tex_offset_valid,
	                           const uint8_t *fog_table,
	                           bool fog_table_valid)
{
	/* The CPU renderer remains the complete fallback for setup modes the bounded
	 * host lane declines. Retain the authored value in this ABI even though the
	 * legacy oracle's broader behavior is unchanged in this slice. */
	(void)fpu_setup;
	(void)fpu_setup_valid;
	/* The admitted combine words do not select this register. Retain it in the
	 * shared ABI so a future constant-factor mode cannot guess prior state. */
	(void)constant_color;
	(void)constant_color_valid;
	(void)mc_src1_cntl;
	(void)mc_src1_cntl_valid;
	ati_prim_sink_entered.fetch_add(1u, std::memory_order_release);
	/* Mutation is a bitset: color=1, Z=2. Late vertex/mode rejects can follow
	 * completed earlier triangles, so "callback false" is not synonymous with
	 * "surface untouched"; preserve that distinction without changing writes. */
	bool sink_color_written = false;
	bool sink_z_written = false;
	/* Hoisted once per call: a loop-invariant flag the branch predictor resolves
	 * for free, versus resetting and updating statistics no one will read. The
	 * device's observer reads these immediately after this synchronous sink
	 * returns, so they are this primitive's own work. */
	const bool stats_on = ati_prim_call_stats_active;
	AtiPrimCallStats &call_stats = ati_prim_call_stats;
	if (stats_on)
		call_stats = AtiPrimCallStats();
	bool report_expected = false;
	if (ati_prim_sink_report_registered.compare_exchange_strong(
	        report_expected, true, std::memory_order_relaxed))
		atexit(ati_prim_sink_report);
	bool expected = false;
	if (ati_depth_report_registered.compare_exchange_strong(
	        expected, true, std::memory_order_relaxed))
		atexit(ati_depth_report);
	AtiPrimRejectTuple reject_tuple = {};
	reject_tuple.format = format;
	reject_tuple.control = control;
	reject_tuple.vertex_words = copy_words;
	reject_tuple.context_valid = context_valid;
	if (context != NULL)
		memcpy(reject_tuple.context, context, sizeof(reject_tuple.context));
	reject_tuple.prim_tex_cntl = prim_tex_cntl;
	reject_tuple.prim_tex_combine = prim_tex_combine;
	reject_tuple.tex_size_pitch = tex_size_pitch;
	reject_tuple.tex_offset_valid = tex_offset_valid;
	reject_tuple.tex_offset0 = tex_offsets != NULL ? tex_offsets[0] : 0u;
	if (!ati_apertures_on || !fb_aperture_mapped || copy_words < 7u)
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_PRECONDITION,
		                            reject_tuple);
	if (!AtiRage128ContextReady(context, context_valid))
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_CONTEXT, reject_tuple);
	if (!AtiRage128Scale3DStateSupported(scale_3d_cntl))
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_CONTEXT, reject_tuple,
		                            scale_3d_cntl);
	if (!AtiRage128IsTriangleListControl(control))
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_TOPOLOGY, reject_tuple);
	const uint32_t dst_pitch_offset =
	    context[ATI_RAGE128_CTX_DST_PITCH_OFFSET];
	const uint32_t gui_master_cntl =
	    context[ATI_RAGE128_CTX_GUI_MASTER_CNTL];
	const uint32_t sc_top_left = context[ATI_RAGE128_CTX_SC_TOP_LEFT];
	const uint32_t sc_bottom_right =
	    context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT];
	const uint32_t texture_cntl = context[ATI_RAGE128_CTX_TEX_CNTL];
	const uint32_t misc_3d_state = context[ATI_RAGE128_CTX_MISC_3D_STATE];
	const uint32_t sc_left = sc_top_left & 0x3fffu;
	const uint32_t sc_top = (sc_top_left >> 16u) & 0x3fffu;
	const uint32_t sc_right = sc_bottom_right & 0x3fffu;
	const uint32_t sc_bottom = (sc_bottom_right >> 16u) & 0x3fffu;
	if (sc_left > sc_right || sc_top > sc_bottom)
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_SCISSOR, reject_tuple);

	const uint32_t vc_format = (format & 0x000000ffu);
	const uint32_t dst_datatype = (gui_master_cntl >> 8) & 0x0fu;
	const uint32_t pixel_bytes = dst_datatype == 3u ? 2u :
	                             dst_datatype == 6u ? 4u : 0u;
	if (pixel_bytes == 0u)
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_DST_FORMAT, reject_tuple,
		                            dst_datatype);
	uint32_t dwords_per_vertex = 0u;
	if (vc_format == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST)
		dwords_per_vertex = 7u;
	else if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST)
		dwords_per_vertex = 10u;
	else
		dwords_per_vertex = AtiRage128VCFormatDwords(vc_format);
	if (dwords_per_vertex == 0u)
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_VC_FORMAT, reject_tuple,
		                            vc_format);

	if (copy_words % dwords_per_vertex != 0u)
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_VERTEX_SHAPE,
		                            reject_tuple, dwords_per_vertex);
	const uint32_t vertex_count = copy_words / dwords_per_vertex;
	if (vertex_count < 3u)
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_VERTEX_SHAPE,
		                            reject_tuple, dwords_per_vertex,
		                            vertex_count);

	/* RRG-G04500-C DST_PITCH_OFFSET_C: bits 20:0 are a 32-byte
	 * offset and bits 30:21 are pitch in groups of eight pixels. Using
	 * 64-byte/64-pixel units put valid Ps triangles on the wrong offscreen
	 * surface with a pitch four times wider than the guest requested. */
	/* Clean-room Rage 128 Pro offscreen render target support (per hardware
	 * DST_PITCH_OFFSET + SC_* contract; scenario lead codingncaffeine/OpenPowerMac):
	 * offscreen VRAM targets size their pitch/bounds by the scissor extent,
	 * which can be narrower than the display framebuffer or lie high in VRAM. */
	const uint32_t render_width = sc_right + 1u;
	const uint32_t render_height = sc_bottom + 1u;
	const uint64_t dst_byte_offset =
	    (uint64_t)(dst_pitch_offset & 0x001fffffu) * 32u;
	const uint32_t dst_pitch_pixels =
	    ((dst_pitch_offset >> 21) & 0x03ffu) * 8u;
	const uint32_t framebuffer_width = ati_live_framebuffer_width.load(
	    std::memory_order_acquire);
	const uint32_t framebuffer_height = ati_live_framebuffer_height.load(
	    std::memory_order_acquire);
	(void)framebuffer_width;
	(void)framebuffer_height;
	const uint64_t dst_pitch_bytes =
	    (uint64_t)dst_pitch_pixels * pixel_bytes;
	if (dst_pitch_pixels == 0u || sc_right >= dst_pitch_pixels ||
	    dst_byte_offset > PCI_ATI_DISPLAY_APER_SIZE ||
	    dst_pitch_bytes * render_height >
	        PCI_ATI_DISPLAY_APER_SIZE - dst_byte_offset)
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_DST_SURFACE,
		                            reject_tuple, dst_pitch_pixels,
		                            render_width, render_height,
		                            (uint32_t)dst_byte_offset);
	AtiR100VisibleWriterProbe writer_probe(
	    "pm4-3d-prim32", (uint32_t)dst_byte_offset,
	    (uint32_t)dst_pitch_bytes, pixel_bytes, 0u, 0u, render_width,
	    render_height,
	    vertex_count / 3u);

	uint8_t *vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
	/* Blending/texturing has no single source word. Exact before/after bytes are
	 * still useful, but source remains UNKNOWN so this cannot license causality. */
	AtiPixelLedgerWriter pixel_ledger("prim32", ATI_PIXEL_SOURCE_UNKNOWN,
	    (uint32_t)dst_byte_offset, (uint32_t)dst_pitch_bytes,
	    0u, 0u, render_width, render_height,
	    0u, 0u, 0u, 0u, 0u, pixel_bytes);

	const bool z_test_enabled = (texture_cntl & 0x00000001u) != 0u;
	const bool z_write_enabled = (texture_cntl & 0x00000002u) != 0u;
	const bool z_active = z_test_enabled || z_write_enabled;
	const uint32_t z_offset = z_active
	    ? context[ATI_RAGE128_CTX_Z_OFFSET] : 0u;
	const uint32_t z_pitch_reg = z_active
	    ? context[ATI_RAGE128_CTX_Z_PITCH] : 0u;
	const uint32_t z_sten_cntl = z_active
	    ? context[ATI_RAGE128_CTX_Z_STEN_CNTL] : 0u;
	const uint32_t z_pitch_pixels = (z_pitch_reg & 0x0000ffffu) * 8u;
	const bool z_tiled = (z_pitch_reg & 0x00010000u) != 0u;
	uint32_t z_func = 0u, z_bytes = 2u, z_mask = 0x0000ffffu;
	const bool z_format_valid = !z_active ||
	    AtiRage128DecodeZState(z_sten_cntl, &z_func, NULL, &z_bytes, &z_mask);
	const bool z_bounds_valid = !z_active || (z_format_valid &&
	    AtiRage128ZSurfaceFitsScissor(z_offset, z_pitch_pixels, z_bytes, z_tiled,
	                                  sc_left, sc_top, sc_right, sc_bottom,
	                                  PCI_ATI_DISPLAY_APER_SIZE));
	/* Admit Rage 128 16/24/32-bit Z (linear and tiled) with stencil disabled.
	 * Reject reserved Z_PIX_WIDTH==3, stencil/unknown bits, and OOB Z before
	 * any color or depth write. */
	if (z_active && (!z_format_valid || !z_bounds_valid))
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_Z_STATE, reject_tuple,
		                            z_pitch_pixels, z_func, z_active, z_tiled);

	const bool alpha_enabled =
	    (texture_cntl & ATI_RAGE128_TEX_CNTL_ALPHA_EN) != 0u;
	if (!AtiRage128BlendStateSupported(texture_cntl, misc_3d_state))
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_BLEND_STATE,
		                            reject_tuple);
	const bool fog_enabled =
	    (texture_cntl & ATI_RAGE128_TEX_CNTL_FOG_EN) != 0u;
	const bool fog_table_enabled = fog_enabled &&
	    (misc_3d_state & ATI_RAGE128_MISC_FOG_TABLE) != 0u;
	if (fog_table_enabled && (!fog_table_valid || fog_table == NULL))
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_CONTEXT, reject_tuple,
		                            texture_cntl, misc_3d_state);

	/* SDK 6.6.3 separates global TEX_EN from the primary stage's datatype
	 * and size fields. The old low-nibble/bit-31 decode read filter bits and
	 * consequently forced every measured textured primitive down the flat-color path. */
	const uint32_t tex_w = 1u << (tex_size_pitch & 0x0fu);
	const uint32_t tex_h = 1u << ((tex_size_pitch >> 8u) & 0x0fu);
	const uint32_t tex_pitch = 1u << (tex_size_pitch & 0x0fu);
	const uint32_t tex_largest_exp = (tex_size_pitch >> 4u) & 0x0fu;
	const uint32_t tex_min_exp = (tex_size_pitch >> 12u) & 0x0fu;
	const uint32_t tex_pitch_exp = tex_size_pitch & 0x0fu;
	const uint32_t tex_height_exp = (tex_size_pitch >> 8u) & 0x0fu;
	/* Historical Mesa tag mesa_6_5_3, r128_texstate.c:r128SetTexImages,
	 * identifies TEX_PITCH as WidthLog2 and TEX_SIZE as max(width,height).
	 * Keeping those fields distinct prevents narrow Ps menu textures from
	 * being rejected and replaced by their diffuse-white fallback. */
	const bool tex_shape_valid = tex_largest_exp >= tex_min_exp &&
	    tex_largest_exp == (tex_pitch_exp > tex_height_exp
	        ? tex_pitch_exp : tex_height_exp);
	const uint32_t tex_fmt = (prim_tex_cntl >> 16u) & 0x0fu;
	const uint32_t texel_bytes = AtiRage128RenderTexelBytes(tex_fmt);
	const bool texture_requested = (texture_cntl & 0x00000010u) != 0u;
	const bool texture_descriptor_valid = texel_bytes != 0u &&
	                                      tex_shape_valid && tex_offsets != NULL;
	const bool tex_enabled = texture_requested && texture_descriptor_valid;
	if (stats_on) {
		call_stats.global_tex_cntl = texture_cntl;
		call_stats.texture_requested = texture_requested;
		call_stats.texture_descriptor_valid = texture_descriptor_valid;
		call_stats.texture_enabled = tex_enabled;
	}
	const uint32_t tex_min_filter = (prim_tex_cntl >> 1u) & 0x07u;
	const uint32_t tex_mag_filter = (prim_tex_cntl >> 4u) & 0x07u;
	const uint32_t tex_clamp_s = (prim_tex_cntl >> 8u) & 0x03u;
	const uint32_t tex_clamp_t = (prim_tex_cntl >> 11u) & 0x03u;
	const bool tex_cylindrical_s = (prim_tex_cntl & (1u << 10u)) != 0u;
	const bool tex_cylindrical_t = (prim_tex_cntl & (1u << 13u)) != 0u;
	const bool tex_perspective_disabled =
	    (prim_tex_cntl & (1u << 14u)) != 0u;
	/* TEX_EN is a guest request, not permission to fall back to diffuse color.
	 * Fail closed when its descriptor is unsupported so another malformed field
	 * cannot recreate the plausible white output that hid the 0x0551 bug. */
	const bool texture_descriptor_bad = texture_requested &&
	    !texture_descriptor_valid;
	const bool texture_address_bad = tex_enabled &&
	    !AtiRage128TexAddressModeSupported(prim_tex_cntl);
	const int tex_filter_kind = AtiRage128TexFilterDecode(prim_tex_cntl);
	const bool texture_nearest_largest = tex_enabled &&
		tex_min_filter == 0u && tex_mag_filter == 0u;
	const bool texture_bilinear_largest = tex_enabled && tex_filter_kind == 1;
	const bool texture_filter_bad = tex_enabled && tex_filter_kind < 0;
	const bool texture_combine_bad = tex_enabled &&
	    (!AtiRage128CombineSupported(prim_tex_combine) ||
	     (AtiRage128CombineUsesConstantColor(prim_tex_combine) &&
	      !constant_color_valid));
	const unsigned texture_bad_count =
	    (texture_descriptor_bad ? 1u : 0u) +
	    (texture_address_bad ? 1u : 0u) +
	    (texture_filter_bad ? 1u : 0u) +
	    (texture_combine_bad ? 1u : 0u);
	/* Reject unsupported sampler or combine state before any write. Silently
	 * approximating either can draw a plausible but incorrect frame. */
	if (texture_bad_count != 0u) {
		const uint64_t reject = ati_texture_state_rejected.fetch_add(
		    1u, std::memory_order_relaxed) + 1u;
		if (reject <= 16u || (reject & (reject - 1u)) == 0u)
			fprintf(stderr, "[ATI-TEX-REJECT] count=%llu descriptor=%u filter=%u/%u combine=%08x\n",
			        (unsigned long long)reject,
			        texture_descriptor_valid ? 1u : 0u,
			        tex_min_filter, tex_mag_filter, prim_tex_combine);
		const AtiPrimTextureRejectSubreason texture_subreason =
		    texture_descriptor_bad ? ATI_PRIM_TEXTURE_REJECT_DESCRIPTOR
		    : texture_address_bad ? ATI_PRIM_TEXTURE_REJECT_ADDRESS_MODE
		    : texture_filter_bad && texture_combine_bad
		        ? ATI_PRIM_TEXTURE_REJECT_BOTH
		    : texture_filter_bad ? ATI_PRIM_TEXTURE_REJECT_FILTER
		                         : ATI_PRIM_TEXTURE_REJECT_COMBINE;
		ati_prim_texture_reject_counts[texture_subreason].fetch_add(
		    1u, std::memory_order_relaxed);
		return ati_pm4_prim_reject(ATI_PRIM_REJECT_TEXTURE_STATE, reject_tuple,
		                            (tex_clamp_s << 16u) | tex_clamp_t,
		                            (tex_cylindrical_s ? 1u : 0u) |
		                                (tex_cylindrical_t ? 2u : 0u),
		                            (tex_min_filter << 16u) | tex_mag_filter,
		                            prim_tex_combine);
	}
	/* Trace one fragment from the first 16 draws and power-of-two draws after
	 * that. This bounded logarithmic sample reaches late game phases without a
	 * per-fragment log flood, and separates bad UV/addressing from empty or
	 * byte-swapped HOSTDATA texture storage on the next authentic run. */
	const uint64_t texture_draw = tex_enabled
	    ? ati_texture_draw_sequence.fetch_add(1u, std::memory_order_relaxed) + 1u
	    : 0u;
	const bool trace_texture_sample = texture_draw != 0u &&
	    (texture_draw <= 16u ||
	     (texture_draw & (texture_draw - 1u)) == 0u);
	bool traced_texture_sample = false;
	const uint64_t nearest00_draw = texture_nearest_largest
	    ? ati_nearest00_admitted.fetch_add(1u, std::memory_order_relaxed) + 1u
	    : 0u;
	const bool trace_nearest00 = nearest00_draw != 0u &&
	    (nearest00_draw <= 16u ||
	     (nearest00_draw & (nearest00_draw - 1u)) == 0u);
	bool traced_nearest00 = false;
	if (nearest00_draw != 0u) {
		bool expected = false;
		if (ati_nearest00_report_registered.compare_exchange_strong(
		        expected, true, std::memory_order_relaxed))
			atexit(ati_nearest00_report);
	}

	auto u2f = [](uint32_t w) -> float {
		float f;
		memcpy(&f, &w, sizeof(f));
		return f;
	};
	auto color_component = [](float value) -> uint8_t {
		if (value <= 0.0f) return 0u;
		if (value >= 1.0f) return 255u;
		return (uint8_t)(value * 255.0f + 0.5f);
	};
	auto decode_texel = [tex_fmt](const uint8_t *tex_ptr) {
		return AtiRage128DecodeTexel(tex_ptr, tex_fmt);
	};

	auto sample_bilinear = [&](uint8_t offset_index, uint32_t width,
	                           uint32_t height, uint32_t pitch,
	                           float u, float v, uint32_t *color,
	                           uint32_t *raw,
	                           AtiTextureBilinearProvenance *provenance) -> bool {
		const uint32_t encoded = tex_offsets[offset_index];
		if (provenance != NULL) {
			*provenance = {};
			provenance->slot = offset_index;
			provenance->encoded = encoded;
			provenance->mode = (uint8_t)(encoded >> 30u);
			provenance->tap_count = 4u;
		}
		const float sx = u * (float)width - 0.5f;
		const float sy = v * (float)height - 0.5f;
		/* S/T are guest floats and repeat mode permits values outside 0..1, but
		 * floor-to-int64 still requires a representable intermediate. Reject a
		 * corrupt huge coordinate rather than invoking an undefined conversion. */
		if (!AtiRage128FloatFinite(sx) || !AtiRage128FloatFinite(sy) ||
		    sx < -9.0e18f || sx > 9.0e18f ||
		    sy < -9.0e18f || sy > 9.0e18f)
			return false;
		const int64_t x0 = (int64_t)floorf(sx);
		const int64_t y0 = (int64_t)floorf(sy);
		const float fx = sx - (float)x0;
		const float fy = sy - (float)y0;
		auto resolve_texel_coord64 = [](int64_t coord, uint32_t dim,
		                                uint32_t clamp_mode) -> uint32_t {
			if (dim == 0u)
				return 0u;
			if (clamp_mode == 2u) {
				if (coord <= 0)
					return 0u;
				if (coord >= (int64_t)dim)
					return dim - 1u;
				return (uint32_t)coord;
			}
			if (clamp_mode == 1u) {
				const int64_t period = (int64_t)dim * 2;
				int64_t m = coord % period;
				if (m < 0)
					m += period;
				return (uint32_t)(m < (int64_t)dim ? m : period - 1 - m);
			}
			int64_t w = coord % (int64_t)dim;
			if (w < 0)
				w += (int64_t)dim;
			return (uint32_t)w;
		};
		uint32_t samples[2][2] = {};
		for (unsigned dy = 0u; dy < 2u; ++dy) {
			for (unsigned dx = 0u; dx < 2u; ++dx) {
				const uint32_t wx = resolve_texel_coord64(
				    x0 + (int64_t)dx, width, tex_clamp_s);
				const uint32_t wy = resolve_texel_coord64(
				    y0 + (int64_t)dy, height, tex_clamp_t);
				uint64_t address = 0u;
				if (!AtiRage128TextureByteAddress(encoded, pitch, texel_bytes,
				        wx, wy, &address))
					return false;
				if (address + texel_bytes > PCI_ATI_DISPLAY_APER_SIZE)
					return false;
				/* Provenance records the storage bytes after the existing bounds
				 * decision. Decoding remains the sole input to filtering, so this
				 * observation cannot change either raw_texel or the sampled color. */
				uint32_t storage_raw = 0u;
				if (!AtiRage128ReadTextureRaw(vram, PCI_ATI_DISPLAY_APER_SIZE,
				        address, texel_bytes, &storage_raw))
					return false;
				if (stats_on) {
				if (!call_stats.texture_addr_valid) {
					call_stats.texture_addr_valid = true;
					call_stats.texture_addr_min = address;
					call_stats.texture_addr_max = address + texel_bytes;
				} else {
					if (address < call_stats.texture_addr_min)
						call_stats.texture_addr_min = address;
					if (address + texel_bytes > call_stats.texture_addr_max)
						call_stats.texture_addr_max = address + texel_bytes;
				}
				++call_stats.texture_taps;
				call_stats.texture_taps_nonzero += storage_raw != 0u ? 1u : 0u;
				if (call_stats.texture_taps == 1u) {
					call_stats.texture_raw_hash = UINT64_C(14695981039346656037);
					call_stats.texture_raw_min = storage_raw;
					call_stats.texture_raw_max = storage_raw;
				} else {
					if (storage_raw < call_stats.texture_raw_min)
						call_stats.texture_raw_min = storage_raw;
					if (storage_raw > call_stats.texture_raw_max)
						call_stats.texture_raw_max = storage_raw;
				}
				for (uint32_t byte = 0u; byte < texel_bytes; ++byte) {
					call_stats.texture_raw_hash ^=
					    (uint8_t)(storage_raw >> (byte * 8u));
					call_stats.texture_raw_hash *= UINT64_C(1099511628211);
				}
				}
				samples[dy][dx] = decode_texel(vram + address);
				if (provenance != NULL) {
					const unsigned tap = dy * 2u + dx;
					provenance->x[tap] = (uint32_t)wx;
					provenance->y[tap] = (uint32_t)wy;
					provenance->address[tap] = address;
					provenance->raw[tap] = storage_raw;
					provenance->decoded[tap] = samples[dy][dx];
				}
			}
		}
		const uint32_t top = AtiRage128LerpRGBA(samples[0][0], samples[0][1], fx);
		const uint32_t bottom = AtiRage128LerpRGBA(samples[1][0], samples[1][1], fx);
		*color = AtiRage128LerpRGBA(top, bottom, fy);
		*raw = samples[0][0];
		return true;
	};
	auto sample_nearest = [&](uint8_t offset_index, uint32_t width,
	                          uint32_t height, uint32_t pitch,
	                          float u, float v, uint32_t *color,
	                          uint32_t *raw,
	                          AtiTextureBilinearProvenance *provenance,
	                          bool *aperture_oob) -> bool {
		if (aperture_oob != NULL)
			*aperture_oob = false;
		auto resolve_nearest_coord = [&](float coordinate, uint32_t dim,
		                                 uint32_t clamp_mode,
		                                 uint32_t *out) -> bool {
			if (clamp_mode == 0u)
				return AtiRage128NormalizedWrapTexel(
				    coordinate, dim, 0u, false, out);
			if (out == NULL || dim == 0u || (dim & (dim - 1u)) != 0u ||
			    clamp_mode > 2u || !AtiRage128FloatFinite(coordinate) ||
			    !(coordinate > -1048576.0f) || !(coordinate < 1048576.0f))
				return false;
			const double scaled = (double)coordinate * (double)dim;
			int64_t cell = (int64_t)scaled;
			if ((double)cell > scaled)
				--cell;
			*out = (uint32_t)AtiRage128TexelIndex(
			    (int32_t)cell, dim, clamp_mode);
			return true;
		};
		uint32_t x = 0u, y = 0u;
		if (!resolve_nearest_coord(u, width, tex_clamp_s, &x) ||
		    !resolve_nearest_coord(v, height, tex_clamp_t, &y))
			return false;
		const uint32_t encoded = tex_offsets[offset_index];
		uint64_t address = 0u;
		if (!AtiRage128TextureByteAddress(encoded, pitch, texel_bytes,
		        x, y, &address))
			return false;
		if (address + texel_bytes > PCI_ATI_DISPLAY_APER_SIZE) {
			if (aperture_oob != NULL)
				*aperture_oob = true;
			return false;
		}
		uint32_t storage_raw = 0u;
		if (!AtiRage128ReadTextureRaw(vram, PCI_ATI_DISPLAY_APER_SIZE,
		        address, texel_bytes, &storage_raw)) {
			if (aperture_oob != NULL)
				*aperture_oob = true;
			return false;
		}
		if (stats_on) {
		if (!call_stats.texture_addr_valid) {
			call_stats.texture_addr_valid = true;
			call_stats.texture_addr_min = address;
			call_stats.texture_addr_max = address + texel_bytes;
		} else {
			if (address < call_stats.texture_addr_min)
				call_stats.texture_addr_min = address;
			if (address + texel_bytes > call_stats.texture_addr_max)
				call_stats.texture_addr_max = address + texel_bytes;
		}
		++call_stats.texture_taps;
		call_stats.texture_taps_nonzero += storage_raw != 0u ? 1u : 0u;
		if (call_stats.texture_taps == 1u) {
			call_stats.texture_raw_hash = UINT64_C(14695981039346656037);
			call_stats.texture_raw_min = storage_raw;
			call_stats.texture_raw_max = storage_raw;
		} else {
			if (storage_raw < call_stats.texture_raw_min)
				call_stats.texture_raw_min = storage_raw;
			if (storage_raw > call_stats.texture_raw_max)
				call_stats.texture_raw_max = storage_raw;
		}
		for (uint32_t byte = 0u; byte < texel_bytes; ++byte) {
			call_stats.texture_raw_hash ^=
			    (uint8_t)(storage_raw >> (byte * 8u));
			call_stats.texture_raw_hash *= UINT64_C(1099511628211);
		}
		}
		*color = decode_texel(vram + address);
		*raw = storage_raw;
		if (provenance != NULL) {
			*provenance = {};
			provenance->slot = offset_index;
			provenance->encoded = encoded;
			provenance->mode = (uint8_t)(encoded >> 30u);
			/* Point sampling reads one storage location. Keeping an explicit tap
			 * count prevents the upload join from inventing three address-zero taps. */
			provenance->tap_count = 1u;
			provenance->x[0] = x;
			provenance->y[0] = y;
			provenance->address[0] = address;
			provenance->raw[0] = storage_raw;
			provenance->decoded[0] = *color;
		}
		return true;
	};

	AtiRage128LargestMipSelection nearest_mip = {};
	if ((texture_nearest_largest || texture_bilinear_largest) &&
	    (!AtiRage128SelectLargestMip(tex_size_pitch, tex_offset_valid,
	         &nearest_mip) ||
	     (tex_offsets[nearest_mip.index] >> 30u) == 1u)) {
		/* Largest-map point (0/0) and bilinear (1/1, 2/2) never consult lambda
		 * or a smaller map. Reject only when the selected largest slot is
		 * absent or uses the unlicensed mode 1. */
		return ati_pm4_prim_reject(
		    ATI_PRIM_REJECT_TEXTURE_MODE, reject_tuple, nearest_mip.index,
		    tex_offsets[nearest_mip.index], tex_size_pitch, tex_offset_valid,
		    (sink_color_written ? 1u : 0u) | (sink_z_written ? 2u : 0u));
	}

	for (uint32_t i = 0u; i + 2u < vertex_count; i += 3u) {
		Vertex3D verts[3];
		/* Decode one complete triangle at a time. This removes the silent
		 * 64-vertex clamp without replacing it with another fixed-size buffer. */
		for (uint32_t j = 0u; j < 3u; ++j) {
			const uint32_t *vptr =
			    &vertex_words[(i + j) * dwords_per_vertex];
			verts[j].x = u2f(vptr[0]);
			verts[j].y = u2f(vptr[1]);
			verts[j].z = u2f(vptr[2]);
			verts[j].f = 1.0f;
			if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST ||
			    vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG_ST ||
			    vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG ||
			    vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA) {
				const bool has_rhw = (vc_format & 0x01u) != 0u;
				const bool has_fog = (vc_format & 0x20u) != 0u;
				const bool has_st = (vc_format & 0x80u) != 0u;
				const uint32_t color_base = has_rhw ? 4u : 3u;
				verts[j].rhw = has_rhw ? u2f(vptr[3]) : 1.0f;
				const float components[4] = {
				    u2f(vptr[color_base + 0u]), u2f(vptr[color_base + 1u]),
				    u2f(vptr[color_base + 2u]), u2f(vptr[color_base + 3u])
				};
				if (has_fog)
					verts[j].f = u2f(vptr[color_base + 4u]);
				const uint32_t st_base = color_base + 4u + (has_fog ? 1u : 0u);
				verts[j].u = has_st ? u2f(vptr[st_base + 0u]) : 0.0f;
				verts[j].v = has_st ? u2f(vptr[st_base + 1u]) : 0.0f;
				const uint32_t vertex_reject = AtiRage128Vertex3DRejectMask(
				    verts[j].x, verts[j].y, verts[j].z, verts[j].rhw,
				    verts[j].u, verts[j].v, components, 4u);
				if (vertex_reject != 0u || !AtiRage128FloatFinite(verts[j].f))
					return ati_pm4_prim_reject(ATI_PRIM_REJECT_VERTEX_87,
					                            reject_tuple,
					                            ((i + j) << 16u) | vertex_reject, vptr[0],
					                            vptr[1], has_rhw ? vptr[3] : 0x3f800000u,
					                            (sink_color_written ? 1u : 0u) |
					                                (sink_z_written ? 2u : 0u));
				const uint8_t b = color_component(components[0]);
				const uint8_t g = color_component(components[1]);
				const uint8_t r = color_component(components[2]);
				const uint8_t a = color_component(components[3]);
				verts[j].color = ((uint32_t)a << 24) |
				                 ((uint32_t)r << 16) |
				                 ((uint32_t)g << 8) | b;
			} else {
				verts[j].rhw = u2f(vptr[3]);
				verts[j].color = vptr[4];
				verts[j].u = u2f(vptr[5]);
				verts[j].v = u2f(vptr[6]);
				if (!AtiRage128ValidateVertex3D(
				        verts[j].x, verts[j].y, verts[j].z, verts[j].rhw,
				        verts[j].u, verts[j].v, NULL, 0u))
					return ati_pm4_prim_reject(ATI_PRIM_REJECT_VERTEX_85,
					                            reject_tuple, i + j, vptr[0],
					                            vptr[1], vptr[3],
					                            (sink_color_written ? 1u : 0u) |
					                                (sink_z_written ? 2u : 0u));
			}
		}
		const Vertex3D &v0 = verts[0];
		const Vertex3D &v1 = verts[1];
		const Vertex3D &v2 = verts[2];

		float min_x_f = v0.x < v1.x ? (v0.x < v2.x ? v0.x : v2.x) : (v1.x < v2.x ? v1.x : v2.x);
		float max_x_f = v0.x > v1.x ? (v0.x > v2.x ? v0.x : v2.x) : (v1.x > v2.x ? v1.x : v2.x);
		float min_y_f = v0.y < v1.y ? (v0.y < v2.y ? v0.y : v2.y) : (v1.y < v2.y ? v1.y : v2.y);
		float max_y_f = v0.y > v1.y ? (v0.y > v2.y ? v0.y : v2.y) : (v1.y > v2.y ? v1.y : v2.y);

		int32_t min_x = 0, max_x = 0, min_y = 0, max_y = 0;
		if (!AtiRage128ClipTriangleScissor(
		        min_x_f, max_x_f, min_y_f, max_y_f,
		        render_width, render_height,
		        sc_top_left, sc_bottom_right,
		        &min_x, &max_x, &min_y, &max_y)) {
			if (stats_on) ++call_stats.triangles_clipped;
			continue;
		}

		float area = (v1.x - v0.x) * (v2.y - v0.y) - (v1.y - v0.y) * (v2.x - v0.x);
		if (!AtiRage128FloatFinite(area) || area == 0.0f) {
			if (stats_on) ++call_stats.triangles_degenerate;
			continue;
		}
		if (stats_on) ++call_stats.triangles_rastered;
			float inv_area = 1.0f / area;
			const float dl0dx = -(v2.y - v1.y) * inv_area;
			const float dl1dx = -(v0.y - v2.y) * inv_area;
			const float dl2dx = -(v1.y - v0.y) * inv_area;
			const float dl0dy = (v2.x - v1.x) * inv_area;
			const float dl1dy = (v0.x - v2.x) * inv_area;
			const float dl2dy = (v1.x - v0.x) * inv_area;
			const float dsdx = dl0dx * v0.u + dl1dx * v1.u + dl2dx * v2.u;
			const float dsdy = dl0dy * v0.u + dl1dy * v1.u + dl2dy * v2.u;
			const float dtdx = dl0dx * v0.v + dl1dx * v1.v + dl2dx * v2.v;
			const float dtdy = dl0dy * v0.v + dl1dy * v1.v + dl2dy * v2.v;
			const float drdx = dl0dx * v0.rhw + dl1dx * v1.rhw + dl2dx * v2.rhw;
			const float drdy = dl0dy * v0.rhw + dl1dy * v1.rhw + dl2dy * v2.rhw;
			if (!AtiRage128FloatFinite(inv_area) ||
			    !AtiRage128FloatFinite(dsdx) ||
			    !AtiRage128FloatFinite(dsdy) ||
			    !AtiRage128FloatFinite(dtdx) ||
			    !AtiRage128FloatFinite(dtdy) ||
			    !AtiRage128FloatFinite(drdx) ||
			    !AtiRage128FloatFinite(drdy))
				continue;

		for (int py = min_y; py <= max_y; ++py) {
			float pY = (float)py + 0.5f;
			for (int px = min_x; px <= max_x; ++px) {
				float pX = (float)px + 0.5f;

				float w0 = (v2.x - v1.x) * (pY - v1.y) - (v2.y - v1.y) * (pX - v1.x);
				float w1 = (v0.x - v2.x) * (pY - v2.y) - (v0.y - v2.y) * (pX - v2.x);
				float w2 = (v1.x - v0.x) * (pY - v0.y) - (v1.y - v0.y) * (pX - v0.x);

				if ((w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
				    (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f)) {
					float l0 = w0 * inv_area;
					float l1 = w1 * inv_area;
					float l2 = w2 * inv_area;

					float z = l0 * v0.z + l1 * v1.z + l2 * v2.z;
					if (!AtiRage128FloatFinite(z))
						continue;
					const uint32_t fragment_z = AtiRage128QuantizeZ(z, z_mask);
					ati_depth_covered.fetch_add(1u, std::memory_order_relaxed);
					if (stats_on) ++call_stats.fragments_covered;

					uint64_t z_address = 0u;
					if (z_active) {
						const uint64_t z_relative = AtiRage128ZByteOffset(
						    z_pitch_pixels, z_bytes, z_tiled,
						    (uint32_t)px, (uint32_t)py);
						z_address = (uint64_t)z_offset + z_relative;
						if (z_address + z_bytes > PCI_ATI_DISPLAY_APER_SIZE)
							continue;
						const uint32_t z_buf = AtiRage128ReadZ(
						    vram + z_address, z_bytes, z_mask);
						if (z_test_enabled) {
							const bool depth_passed = AtiRage128DepthCompare(
							    z_func, fragment_z, z_buf);
							if (!ati_depth_observe_test(z_address, px, py, fragment_z,
							        z_buf, z_func, depth_passed, z_offset,
							        z_pitch_reg, z_sten_cntl, texture_cntl, z_mask))
								continue;
						}
					}

					/* SDK F.24 and the live Ps stream supply perspective-weighted S/T
					 * beside RHW. Interpolate those numerators directly and divide once;
					 * weighting them again made every distant texture sample texel zero. */
					const float interpolated_rhw =
					    l0 * v0.rhw + l1 * v1.rhw + l2 * v2.rhw;
					const float interpolated_s =
					    l0 * v0.u + l1 * v1.u + l2 * v2.u;
					const float interpolated_t =
					    l0 * v0.v + l1 * v1.v + l2 * v2.v;
					float u = 0.0f, v = 0.0f;
					if (!AtiRage128ResolveTextureCoordinate(interpolated_s,
					        interpolated_rhw, tex_perspective_disabled, &u) ||
					    !AtiRage128ResolveTextureCoordinate(interpolated_t,
					        interpolated_rhw, tex_perspective_disabled, &v))
						continue;

					const auto interp_channel = [&](unsigned shift) -> uint8_t {
						const float component = l0 * (float)((v0.color >> shift) & 0xffu) +
						    l1 * (float)((v1.color >> shift) & 0xffu) +
						    l2 * (float)((v2.color >> shift) & 0xffu);
						return (uint8_t)(component <= 0.0f ? 0u :
						    component >= 255.0f ? 255u : component + 0.5f);
					};
					const uint32_t fragment_color =
					    ((uint32_t)interp_channel(24u) << 24u) |
					    ((uint32_t)interp_channel(16u) << 16u) |
					    ((uint32_t)interp_channel(8u) << 8u) |
					    interp_channel(0u);
					uint32_t pixel_color = fragment_color;
					uint32_t sampled_texture_color = 0u;
					uint32_t sampled_texture_rgba = 0u;
					bool sampled_texture = false;
					if (tex_enabled) {
						AtiRage128MipSelection mip = {};
						float lambda = 0.0f;
						uint32_t first = 0u, second = 0u, raw_texel = 0u, ignored_raw = 0u;
						AtiTextureBilinearProvenance first_provenance = {};
						AtiTextureBilinearProvenance *capture_provenance =
						    (trace_texture_sample && !traced_texture_sample) ||
						        (trace_nearest00 && !traced_nearest00)
						    ? &first_provenance : NULL;
						uint32_t texture_color = 0u;
						if (texture_nearest_largest) {
							mip.first_index = mip.second_index = (uint8_t)nearest_mip.index;
							mip.first_width = mip.second_width = (uint16_t)nearest_mip.width;
							mip.first_height = mip.second_height = (uint16_t)nearest_mip.height;
							mip.first_pitch = mip.second_pitch = (uint16_t)nearest_mip.pitch;
							/* Exact 0/0 is point sampling of the largest map. In particular,
							 * high derivatives do not authorize mip selection or interpolation. */
							ati_nearest00_attempted.fetch_add(1u, std::memory_order_release);
							bool nearest_aperture_oob = false;
							if (!sample_nearest(mip.first_index, mip.first_width,
							        mip.first_height, mip.first_pitch, u, v, &first,
							        &raw_texel, capture_provenance,
							        &nearest_aperture_oob)) {
								ati_texture_sample_oob.fetch_add(1u, std::memory_order_relaxed);
								(nearest_aperture_oob ? ati_nearest00_oob
								                      : ati_nearest00_invalid)
								    .fetch_add(1u, std::memory_order_release);
								return ati_pm4_prim_reject(
								    ATI_PRIM_REJECT_TEXTURE_MODE, reject_tuple,
								    mip.first_index, tex_offsets[mip.first_index],
								    mip.first_width, mip.first_height,
								    (sink_color_written ? 1u : 0u) |
								        (sink_z_written ? 2u : 0u));
							}
							ati_nearest00_valid.fetch_add(1u, std::memory_order_release);
							if (raw_texel != 0u)
								ati_nearest00_nonzero.fetch_add(1u, std::memory_order_relaxed);
							texture_color = first;
						} else if (texture_bilinear_largest) {
							mip.first_index = mip.second_index = (uint8_t)nearest_mip.index;
							mip.first_width = mip.second_width = (uint16_t)nearest_mip.width;
							mip.first_height = mip.second_height = (uint16_t)nearest_mip.height;
							mip.first_pitch = mip.second_pitch = (uint16_t)nearest_mip.pitch;
							if ((tex_offsets[mip.first_index] >> 30u) == 1u)
								return ati_pm4_prim_reject(
								    ATI_PRIM_REJECT_TEXTURE_MODE, reject_tuple,
								    mip.first_index, tex_offsets[mip.first_index],
								    mip.first_width, mip.first_height,
								    (sink_color_written ? 1u : 0u) |
								        (sink_z_written ? 2u : 0u));
							if (!sample_bilinear(mip.first_index, mip.first_width,
							        mip.first_height, mip.first_pitch, u, v, &first,
							        &raw_texel, capture_provenance)) {
								ati_texture_sample_oob.fetch_add(1u, std::memory_order_relaxed);
								continue;
							}
							texture_color = first;
						} else {
							float dudx = dsdx, dudy = dsdy, dvdx = dtdx, dvdy = dtdy;
							if (!tex_perspective_disabled) {
								const float rr = interpolated_rhw * interpolated_rhw;
								if (!(rr > 0.000000000001f)) continue;
								dudx = (dsdx * interpolated_rhw - interpolated_s * drdx) / rr;
								dudy = (dsdy * interpolated_rhw - interpolated_s * drdy) / rr;
								dvdx = (dtdx * interpolated_rhw - interpolated_t * drdx) / rr;
								dvdy = (dtdy * interpolated_rhw - interpolated_t * drdy) / rr;
							}
							const float rho_x = sqrtf((dudx * tex_w) * (dudx * tex_w) +
							                                (dvdx * tex_h) * (dvdx * tex_h));
							const float rho_y = sqrtf((dudy * tex_w) * (dudy * tex_w) +
							                                (dvdy * tex_h) * (dvdy * tex_h));
							const float rho = rho_x > rho_y ? rho_x : rho_y;
							if (!AtiRage128FloatFinite(rho))
								continue;
							/* TEX_CNTL_C carries a signed 4.4 LOD bias in its high byte.
							 * Apply it after the perspective footprint, as the SDK pipeline
							 * does, rather than shifting the chain's reverse register index. */
							const float lod_bias = (float)(int8_t)(texture_cntl >> 24u) / 16.0f;
							lambda = log2f(rho > 0.00000001f ? rho : 0.00000001f) + lod_bias;
							if (!AtiRage128FloatFinite(lambda))
								continue;
							if (!AtiRage128SelectMips(tex_size_pitch, lambda,
							        tex_offset_valid, &mip, tex_filter_kind == 3)) continue;
							/* Only selected mip offsets participate in this draw. The live
							 * register tail contains a mode-1 sentinel outside the authored
							 * chain; scanning every valid register rejected millions of
							 * otherwise mode-3 samples. An actually selected mode 1 remains
							 * fail-closed until its host-authored storage is characterized. */
							if ((tex_offsets[mip.first_index] >> 30u) == 1u ||
							    (tex_offsets[mip.second_index] >> 30u) == 1u)
								return ati_pm4_prim_reject(
								    ATI_PRIM_REJECT_TEXTURE_MODE,
								    reject_tuple, mip.first_index,
								    tex_offsets[mip.first_index], mip.second_index,
								    tex_offsets[mip.second_index],
								    (sink_color_written ? 1u : 0u) |
								        (sink_z_written ? 2u : 0u));
							if (!sample_bilinear(mip.first_index, mip.first_width,
							        mip.first_height, mip.first_pitch, u, v, &first,
							        &raw_texel, capture_provenance) ||
							    (tex_filter_kind != 3 &&
							     !sample_bilinear(mip.second_index, mip.second_width,
							         mip.second_height, mip.second_pitch, u, v, &second,
							         &ignored_raw, NULL))) {
								ati_texture_sample_oob.fetch_add(1u, std::memory_order_relaxed);
								continue;
							}
							texture_color = tex_filter_kind == 3 || lambda <= 0.0f ? first :
							    AtiRage128LerpRGBA(first, second, mip.blend);
						}
						/* Both sampler paths have produced a real texel here, so
						 * these are the mips the rasterizer actually chose by LOD
						 * — not the lowest authored offset. */
						if (stats_on) {
						++call_stats.texture_fragments;
						if (mip.first_index < 32u)
							call_stats.mip_mask |= 1u << mip.first_index;
						if (mip.second_index < 32u)
							call_stats.mip_mask |= 1u << mip.second_index;
						}
						/* Clean-room Rage 128 Pro TEX_CNTL_C bit 13 (0x2000) cutout:
						 * ARGB1555 alpha=0 discards fragment before AEN override,
						 * alpha test, blend, or Z write (scenario leads:
						 * codingncaffeine/OpenPowerMac, amcchord/ClassicMac d5ca30c534). */
						if ((texture_cntl &
						     ATI_RAGE128_TEX_CNTL_TEX_ALPHA_CUTOUT) != 0u &&
						    tex_fmt == 3u && ((texture_color >> 24u) & 0xffu) == 0u)
							continue;
						texture_color = AtiRage128ApplyTextureAlphaState(
						    scale_3d_cntl, texture_color);
						if (!AtiRage128CombineTextureWithConstant(prim_tex_combine,
						        texture_color, fragment_color,
						        constant_color, &pixel_color))
							continue;
						sampled_texture_color = texture_color & 0x00ffffffu;
						sampled_texture_rgba = texture_color;
						sampled_texture = true;
						if (trace_nearest00 && !traced_nearest00) {
							traced_nearest00 = true;
							AtiRage128TextureWordCensus nearest_surface = {};
							const bool nearest_surface_valid = texel_bytes == 2u &&
							    AtiRage128CensusTextureSurface16(vram,
							        PCI_ATI_DISPLAY_APER_SIZE,
							        first_provenance.encoded, mip.first_pitch,
							        mip.first_width, mip.first_height, &nearest_surface);
							/* Join the one actual point address, not upload recency. This proves
							 * 0/0 consumed authored storage without inspecting a smaller mip. */
							const AtiRage128TextureUploadHistoryRecord *join =
							    AtiRage128FindNewestCoveringUpload(
							        ati_texture_upload_history,
							        ATI_TEXTURE_UPLOAD_HISTORY_CAP,
							        first_provenance.address[0], texel_bytes);
							if (join == NULL) {
								ati_nearest00_nojoin.fetch_add(1u, std::memory_order_relaxed);
								fprintf(stderr,
								    "[ATI-NEAREST00] draw=%llu prim=%08x "
								    "largest={slot=%u encoded=%08x mode=%u whp=%u/%u/%u} "
								    "tap={count=%u xy=%u,%u address=%08llx raw=%08x "
								    "decoded=%08x} surface={valid=%u hash=%016llx "
								    "nonzero=%u words=%u oob=%u} join=nojoin\n",
								    (unsigned long long)nearest00_draw, prim_tex_cntl,
								    (unsigned)first_provenance.slot,
								    first_provenance.encoded,
								    (unsigned)first_provenance.mode,
								    mip.first_width, mip.first_height, mip.first_pitch,
								    (unsigned)first_provenance.tap_count,
								    first_provenance.x[0], first_provenance.y[0],
								    (unsigned long long)first_provenance.address[0],
								    first_provenance.raw[0], first_provenance.decoded[0],
								    nearest_surface_valid ? 1u : 0u,
								    (unsigned long long)nearest_surface.hash,
								    nearest_surface.nonzero16, nearest_surface.words16,
								    nearest_surface.oob16);
							} else {
								ati_nearest00_joined.fetch_add(1u, std::memory_order_relaxed);
								fprintf(stderr,
								    "[ATI-NEAREST00] draw=%llu prim=%08x "
								    "largest={slot=%u encoded=%08x mode=%u whp=%u/%u/%u} "
								    "tap={count=%u xy=%u,%u address=%08llx raw=%08x "
								    "decoded=%08x} surface={valid=%u hash=%016llx "
								    "nonzero=%u words=%u oob=%u} "
								    "join={seq=%llu age=%llu base=%08x "
								    "producer=%u producer_seq=%llu "
								    "extent=%08llx-%08llx source=%016llx/%u "
								    "readback=%016llx/%u valid=%u equal=%u}\n",
								    (unsigned long long)nearest00_draw, prim_tex_cntl,
								    (unsigned)first_provenance.slot,
								    first_provenance.encoded,
								    (unsigned)first_provenance.mode,
								    mip.first_width, mip.first_height, mip.first_pitch,
								    (unsigned)first_provenance.tap_count,
								    first_provenance.x[0], first_provenance.y[0],
								    (unsigned long long)first_provenance.address[0],
								    first_provenance.raw[0], first_provenance.decoded[0],
								    nearest_surface_valid ? 1u : 0u,
								    (unsigned long long)nearest_surface.hash,
								    nearest_surface.nonzero16, nearest_surface.words16,
								    nearest_surface.oob16,
								    (unsigned long long)join->seq,
								    (unsigned long long)(ati_texture_upload_total - join->seq),
								    join->base,
								    (unsigned)join->producer_kind,
								    (unsigned long long)join->producer_seq,
								    (unsigned long long)join->extent_begin,
								    (unsigned long long)join->extent_end,
								    (unsigned long long)join->source_hash,
								    join->source_nonzero16,
								    (unsigned long long)join->readback_hash,
								    join->readback_nonzero16,
								    join->readback_valid ? 1u : 0u,
								    join->equal ? 1u : 0u);
							}
						}
						if (trace_texture_sample && !traced_texture_sample) {
							traced_texture_sample = true;
							const uint64_t sample = ati_texture_sample_count.fetch_add(
							    1u, std::memory_order_relaxed) + 1u;
							uint64_t nonzero = ati_texture_sample_nonzero.load(
							    std::memory_order_relaxed);
							if (raw_texel != 0u)
								nonzero = ati_texture_sample_nonzero.fetch_add(
								    1u, std::memory_order_relaxed) + 1u;
							/* Census the entire selected first mip, independent of this
							 * fragment's S/T, so a zero tap cannot masquerade as a zero upload. */
							AtiRage128TextureWordCensus surface = {};
							const bool surface_valid = texel_bytes == 2u &&
							    AtiRage128CensusTextureSurface16(vram,
							        PCI_ATI_DISPLAY_APER_SIZE,
							        first_provenance.encoded, mip.first_pitch,
							        mip.first_width, mip.first_height, &surface);
							if (!surface_valid || surface.oob16 != 0u) {
								ati_texture_surface_oob.fetch_add(1u,
								    std::memory_order_relaxed);
							} else if (surface.nonzero16 != 0u) {
								ati_texture_surface_nonzero.fetch_add(1u,
								    std::memory_order_relaxed);
							} else {
								ati_texture_surface_zero.fetch_add(1u,
								    std::memory_order_relaxed);
							}
							fprintf(stderr,
							        "[ATI-TEX-SAMPLE] draw=%llu sample=%llu "
							        "uv=%g/%g lod=%g mip=%u/%u raw=%08x "
							        "nonzero=%llu/%llu oob=%llu first={slot=%u "
							        "encoded=%08x mode=%u surface=%016llx/%u/%u/%u}\n",
							        (unsigned long long)texture_draw,
							        (unsigned long long)sample, (double)u, (double)v,
							        (double)lambda, mip.first_index, mip.second_index,
							        raw_texel, (unsigned long long)nonzero,
							        (unsigned long long)sample,
							        (unsigned long long)ati_texture_sample_oob.load(
							            std::memory_order_relaxed),
							        (unsigned)first_provenance.slot,
							        first_provenance.encoded,
							        (unsigned)first_provenance.mode,
							        (unsigned long long)surface.hash,
							        surface.nonzero16, surface.words16, surface.oob16);
							for (unsigned tap = 0u;
							     tap < first_provenance.tap_count; ++tap) {
								/* Join by the exact sampled address, not global upload recency:
								 * a newer disjoint TEX7 slab must not hide an older mip upload. */
								const AtiRage128TextureUploadHistoryRecord *join =
								    AtiRage128FindNewestCoveringUpload(
								        ati_texture_upload_history,
								        ATI_TEXTURE_UPLOAD_HISTORY_CAP,
								        first_provenance.address[tap], texel_bytes);
								if (join == NULL) {
									ati_texture_provenance_nojoin.fetch_add(1u,
									    std::memory_order_relaxed);
									fprintf(stderr,
									    "[ATI-TEX-SAMPLE] draw=%llu tap=%u "
									    "xy=%u,%u address=%08llx raw=%08x "
									    "decoded=%08x join=nojoin\n",
									    (unsigned long long)texture_draw, tap,
									    first_provenance.x[tap], first_provenance.y[tap],
									    (unsigned long long)first_provenance.address[tap],
									    first_provenance.raw[tap],
									    first_provenance.decoded[tap]);
									continue;
								}
								ati_texture_provenance_joined.fetch_add(1u,
								    std::memory_order_relaxed);
								if (join->producer_kind ==
								    ATI_RAGE128_HOSTDATA_PRODUCER_LOWER_138_EXPERIMENT) {
									ati_texture_provenance_joined_lower138.fetch_add(
									    1u, std::memory_order_relaxed);
									if (join->equal)
										ati_texture_provenance_joined_lower138_equal.fetch_add(
										    1u, std::memory_order_relaxed);
								}
								fprintf(stderr,
								    "[ATI-TEX-SAMPLE] draw=%llu tap=%u xy=%u,%u "
								    "address=%08llx raw=%08x decoded=%08x "
								    "join={seq=%llu age=%llu base=%08x pitch=%u "
								    "producer=%u producer_seq=%llu "
								    "tiled=%u extent=%08llx-%08llx endian=%u "
								    "source=%016llx/%u readback=%016llx/%u "
								    "valid=%u equal=%u}\n",
								    (unsigned long long)texture_draw, tap,
								    first_provenance.x[tap], first_provenance.y[tap],
								    (unsigned long long)first_provenance.address[tap],
								    first_provenance.raw[tap],
								    first_provenance.decoded[tap],
								    (unsigned long long)join->seq,
								    (unsigned long long)(ati_texture_upload_total - join->seq),
								    join->base, join->pitch_pixels,
								    (unsigned)join->producer_kind,
								    (unsigned long long)join->producer_seq,
								    join->tiled ? 1u : 0u,
								    (unsigned long long)join->extent_begin,
								    (unsigned long long)join->extent_end,
								    join->host_big_endian ? 1u : 0u,
								    (unsigned long long)join->source_hash,
								    join->source_nonzero16,
								    (unsigned long long)join->readback_hash,
								    join->readback_nonzero16,
								    join->readback_valid ? 1u : 0u,
								    join->equal ? 1u : 0u);
							}
						}
					}

					if (fog_enabled) {
						float fog_factor =
						    l0 * v0.f + l1 * v1.f + l2 * v2.f;
						if (fog_table_enabled) {
							fog_factor = AtiRage128LookupFogTable(fog_table, z);
						}
						if (!AtiRage128FloatFinite(fog_factor))
							continue;
						pixel_color = AtiRage128ApplyFogRGBA(
						    pixel_color,
						    context[ATI_RAGE128_CTX_FOG_COLOR],
						    fog_factor);
					}
					if ((texture_cntl &
					     ATI_RAGE128_TEX_CNTL_ALPHA_TEST_EN) != 0u) {
						const uint32_t alpha_func = (misc_3d_state >> 24u) & 7u;
						const uint8_t alpha_ref =
						    (uint8_t)(misc_3d_state & 0xffu);
						const uint8_t frag_alpha =
						    (uint8_t)(pixel_color >> 24u);
						if (!AtiRage128AlphaCompare(
						        alpha_func, frag_alpha, alpha_ref))
							continue;
					}
					const uint32_t combined_color = pixel_color;
					uint32_t destination_color = 0u;
					uint64_t pixel_idx = dst_byte_offset +
					    ((uint64_t)py * dst_pitch_pixels + (uint64_t)px) *
					        pixel_bytes;
					if (pixel_idx + pixel_bytes <= PCI_ATI_DISPLAY_APER_SIZE) {
						uint8_t *dst_pixel = vram + pixel_idx;
						if (alpha_enabled) {
							uint32_t destination = 0u;
							if (pixel_bytes == 4u) {
								destination = ((uint32_t)dst_pixel[0] << 24u) |
								    ((uint32_t)dst_pixel[1] << 16u) |
								    ((uint32_t)dst_pixel[2] << 8u) | dst_pixel[3];
							} else {
								const uint16_t old =
								    ((uint16_t)dst_pixel[0] << 8u) | dst_pixel[1];
								destination = (old & 0x8000u ? 0xff000000u : 0u) |
								    (((old >> 10u) & 31u) * 255u / 31u << 16u) |
								    (((old >> 5u) & 31u) * 255u / 31u << 8u) |
								    ((old & 31u) * 255u / 31u);
							}
							destination_color = destination;
							/* Blend the texture-combine output before destination
							 * quantization. In plain terms, datatype 3 does not turn
							 * documented multiplicative/screen blends into overwrites. */
							if (!AtiRage128BlendRGBA(texture_cntl, misc_3d_state,
							        pixel_color, destination, &pixel_color))
								continue;
						}
						/* Commit depth only after every texture/combine check has
						 * succeeded, so a rejected fragment cannot occlude later work. */
						if (z_active && z_write_enabled) {
							AtiRage128WriteZ(vram + z_address, z_bytes, fragment_z);
							ati_depth_written.fetch_add(
							    1u, std::memory_order_relaxed);
							if (stats_on) ++call_stats.fragments_depth_written;
							sink_z_written = true;
						}
						if (pixel_bytes == 4u) {
							dst_pixel[0] = 0u;
							dst_pixel[1] = (uint8_t)(pixel_color >> 16);
							dst_pixel[2] = (uint8_t)(pixel_color >> 8);
							dst_pixel[3] = (uint8_t)pixel_color;
						} else {
							uint8_t r = (uint8_t)(pixel_color >> 16);
							uint8_t g = (uint8_t)(pixel_color >> 8);
							uint8_t b = (uint8_t)pixel_color;
							/* The live Mac RGB555 PixMap keeps bit 15 clear even
							 * though Rage names datatype 3 aRGB1555. Do not invent
							 * an alpha bit in pixels later presented as scanout. */
							const uint16_t packed = (uint16_t)(
							    ((uint16_t)(r >> 3) << 10) |
							    ((uint16_t)(g >> 3) << 5) | (b >> 3));
							dst_pixel[0] = (uint8_t)(packed >> 8);
							dst_pixel[1] = (uint8_t)packed;
						}
						sink_color_written = true;
						if (stats_on) {
						++call_stats.fragments_color;
						/* Census the color after texture/vertex combination and before
						 * packing. This is the last renderer-owned value, so a uniform
						 * result here cannot be blamed on scanout or VNC. */
						const uint32_t output_rgb = pixel_color & 0x00ffffffu;
						if (call_stats.fragments_color == 1u) {
							call_stats.output_rgb_hash =
							    UINT64_C(14695981039346656037);
							call_stats.output_rgb_min = output_rgb;
							call_stats.output_rgb_max = output_rgb;
						} else {
							if (output_rgb < call_stats.output_rgb_min)
								call_stats.output_rgb_min = output_rgb;
							if (output_rgb > call_stats.output_rgb_max)
								call_stats.output_rgb_max = output_rgb;
						}
						for (uint32_t byte = 0u; byte < 3u; ++byte) {
							call_stats.output_rgb_hash ^=
							    (uint8_t)(output_rgb >> (byte * 8u));
							call_stats.output_rgb_hash *= UINT64_C(1099511628211);
						}
						if (sampled_texture) {
							++call_stats.paired_color_fragments;
							if (call_stats.paired_color_fragments == 1u) {
								call_stats.paired_texture_rgb_hash =
								    UINT64_C(14695981039346656037);
								call_stats.paired_texture_rgb_min = sampled_texture_color;
								call_stats.paired_texture_rgb_max = sampled_texture_color;
							} else {
								if (sampled_texture_color < call_stats.paired_texture_rgb_min)
									call_stats.paired_texture_rgb_min = sampled_texture_color;
								if (sampled_texture_color > call_stats.paired_texture_rgb_max)
									call_stats.paired_texture_rgb_max = sampled_texture_color;
							}
							for (uint32_t byte = 0u; byte < 3u; ++byte) {
								call_stats.paired_texture_rgb_hash ^=
								    (uint8_t)(sampled_texture_color >> (byte * 8u));
								call_stats.paired_texture_rgb_hash *= UINT64_C(1099511628211);
							}
						}
						if ((uint32_t)px == ati_region_point_x &&
						    (uint32_t)py == ati_region_point_y) {
							uint32_t stored = 0u;
							for (uint32_t byte = 0u; byte < pixel_bytes; ++byte)
								stored = (stored << 8u) | dst_pixel[byte];
							call_stats.target_pixel_written = true;
							call_stats.target_pixel_texture_rgb =
							    sampled_texture ? sampled_texture_color : 0u;
							call_stats.target_pixel_output_rgb = output_rgb;
							call_stats.target_pixel_texture_rgba =
							    sampled_texture ? sampled_texture_rgba : 0u;
							call_stats.target_pixel_fragment_rgba = fragment_color;
							call_stats.target_pixel_combined_rgba = combined_color;
							call_stats.target_pixel_destination_rgba = destination_color;
							call_stats.target_pixel_output_rgba = pixel_color;
							call_stats.target_pixel_misc_3d_state = misc_3d_state;
							call_stats.target_pixel_stored = stored;
						}
						/* The written span, not the scissor rectangle. The
						 * scissor is commonly the whole screen, so hashing it
						 * per primitive would perturb the timing this observer
						 * exists to measure. */
						const uint32_t wx = (uint32_t)px, wy = (uint32_t)py;
						if (!call_stats.raster_valid) {
							call_stats.raster_valid = true;
							call_stats.raster_min_x = call_stats.raster_max_x = wx;
							call_stats.raster_min_y = call_stats.raster_max_y = wy;
						} else {
							if (wx < call_stats.raster_min_x) call_stats.raster_min_x = wx;
							if (wx > call_stats.raster_max_x) call_stats.raster_max_x = wx;
							if (wy < call_stats.raster_min_y) call_stats.raster_min_y = wy;
							if (wy > call_stats.raster_max_y) call_stats.raster_max_y = wy;
						}
						}
					}
				}
			}
		}
	}
	pixel_ledger.accepted();
	pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
	AtiRage128PrimSinkAccept(&ati_prim_sink_ledger);
	pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
	return true;
}

static void ati_pm4_host_record_fallback(
	const AtiPM4HostRenderRequest &request,
	AtiPM4HostFallbackReason fallback_reason)
{
	ati_pm4_host_fallback.fetch_add(1u, std::memory_order_relaxed);
	if ((unsigned)fallback_reason < ATI_PM4_HOST_FALLBACK_COUNT &&
	    fallback_reason != ATI_PM4_HOST_FALLBACK_NONE)
		ati_pm4_host_fallback_reasons[fallback_reason].fetch_add(
		    1u, std::memory_order_relaxed);
	if (fallback_reason == ATI_PM4_HOST_FALLBACK_SETUP) {
		static std::atomic<uint32_t> setup_logs{0u};
		const uint32_t n = setup_logs.fetch_add(1u, std::memory_order_relaxed);
		if (n < 4u)
			fprintf(stderr,
			        "[ATI-SETUP-FALLBACK] n=%u valid=%u fpu_setup=%08x\n",
			        n + 1u, request.fpu_setup_valid ? 1u : 0u,
			        request.fpu_setup);
	}
	if (fallback_reason == ATI_PM4_HOST_FALLBACK_STATE) {
		const uint32_t state_mask = AtiPM4HostUnsupportedStateMask(&request);
		if (state_mask < ATI_PM4_HOST_STATE_COMBINATIONS && state_mask != 0u)
			ati_pm4_host_state_masks[state_mask].fetch_add(
			    1u, std::memory_order_relaxed);
	}
}

static void ati_pm4_host_record_handled(void)
{
	ati_pm4_host_handled.fetch_add(1u, std::memory_order_relaxed);
	ati_prim_sink_entered.fetch_add(1u, std::memory_order_release);
	bool expected = false;
	if (ati_prim_sink_report_registered.compare_exchange_strong(
	        expected, true, std::memory_order_relaxed))
		atexit(ati_prim_sink_report);
	pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
	AtiRage128PrimSinkAccept(&ati_prim_sink_ledger);
	pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
}

static bool ati_pm4_host_execute_deferred(
	const AtiPM4HostOwnedCommand &owned)
{
	if (owned.kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR) {
		const AtiPM4HostDepthClearRequest &clear = owned.depth_clear;
		return AtiRage128ClearDepth(clear.vram, clear.vram_size,
		    clear.byte_offset, clear.pitch_pixels, clear.bytes_per_pixel,
		    clear.tiled, clear.x, clear.y, clear.width, clear.height,
		    clear.depth);
	}
	if (owned.kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16) {
		const AtiPM4HostDepthClear16Request &clear = owned.depth_clear16;
		return AtiRage128ClearDepth16(clear.vram, clear.vram_size,
		    clear.byte_offset, clear.pitch_pixels, clear.tiled, clear.x, clear.y,
		    clear.width, clear.height, clear.depth);
	}
	const AtiPM4HostRenderRequest request = owned.draw.View();
	ati_pm4_host_attempted.fetch_add(1u, std::memory_order_relaxed);
	AtiPM4HostFallbackReason fallback_reason = ATI_PM4_HOST_FALLBACK_NONE;
	if (AtiPM4HostRender(ati_pm4_host_backend, &request, &fallback_reason) ==
	    ATI_PM4_HOST_RENDER_HANDLED) {
		ati_pm4_host_record_handled();
		return true;
	}
	ati_pm4_host_record_fallback(request, fallback_reason);
	ati_pm4_host_defer_cpu_fallback.fetch_add(1u, std::memory_order_relaxed);
	AtiPM4HostFallbackReason cpu_reason = ATI_PM4_HOST_FALLBACK_NONE;
	if (AtiPM4HostRenderCpuOracle(&request, &cpu_reason) ==
	    ATI_PM4_HOST_RENDER_HANDLED) {
		ati_prim_sink_entered.fetch_add(1u, std::memory_order_release);
		bool expected = false;
		if (ati_prim_sink_report_registered.compare_exchange_strong(
		        expected, true, std::memory_order_relaxed))
			atexit(ati_prim_sink_report);
		pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
		AtiRage128PrimSinkAccept(&ati_prim_sink_ledger);
		pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
		return true;
	}
	return ati_pm4_prim32_cpu(NULL, request.format, request.control,
	    request.vertex_words, request.vertex_word_count, request.context,
	    request.context_valid, request.scale_3d_cntl, request.fpu_setup,
	    request.fpu_setup_valid, request.constant_color,
	    request.constant_color_valid, request.mc_src1_cntl,
	    request.mc_src1_cntl_valid, request.prim_tex_cntl,
	    request.prim_tex_combine,
	    request.tex_size_pitch, request.tex_offsets, request.tex_offset_valid,
	    request.fog_table, request.fog_table_valid);
}

static unsigned ati_pm4_host_async_close_index(
	AtiRage128ProbePrimFlushReason reason)
{
	if ((unsigned)reason < ATI_RAGE128_PRIM_FLUSH_REASONS)
		return (unsigned)reason;
	return (unsigned)reason == ATI_RAGE128_PRIM_FLUSH_REASONS ? 3u : 4u;
}

static void ati_pm4_host_async_close_window(
	AtiRage128ProbePrimFlushReason reason)
{
	if (!ati_pm4_host_async_census || !ati_pm4_host_async_window_active)
		return;
	const uint64_t now = GetTicks_usec();
	const uint64_t elapsed = now >= ati_pm4_host_async_window_start_us
	    ? now - ati_pm4_host_async_window_start_us : 0u;
	++ati_pm4_host_async_closed;
	ati_pm4_host_async_elapsed_us += elapsed;
	if (elapsed > ati_pm4_host_async_max_elapsed_us)
		ati_pm4_host_async_max_elapsed_us = elapsed;
	++ati_pm4_host_async_closes[ati_pm4_host_async_close_index(reason)];
	ati_pm4_host_async_window_active = false;
}

static void ati_pm4_host_async_open_capacity_window(void)
{
	if (!ati_pm4_host_async_census)
		return;
	ati_pm4_host_async_window_active = true;
	ati_pm4_host_async_window_start_us = GetTicks_usec();
	ati_pm4_host_async_window_commands = 0u;
	++ati_pm4_host_async_sources;
}

static void ati_pm4_host_async_record_owned_command(void)
{
	if (!ati_pm4_host_async_census || !ati_pm4_host_async_window_active)
		return;
	++ati_pm4_host_async_commands;
	if (++ati_pm4_host_async_window_commands == 1u)
		++ati_pm4_host_async_nonempty;
	if (ati_pm4_host_async_window_commands > ati_pm4_host_async_max_commands)
		ati_pm4_host_async_max_commands = ati_pm4_host_async_window_commands;
}

static void ati_pm4_host_async_chain_close(void)
{
	if (!ati_pm4_host_async_chain_census ||
	    ati_pm4_host_async_chain_current == 0u)
		return;
	++ati_pm4_host_async_chain_closed;
	ati_pm4_host_async_chain_closed_batches +=
	    ati_pm4_host_async_chain_current;
	const uint64_t slot = std::min<uint64_t>(
	    ati_pm4_host_async_chain_current, 4u) - 1u;
	++ati_pm4_host_async_chain_lengths[slot];
	ati_pm4_host_async_chain_current = 0u;
}

static void ati_pm4_host_async_chain_record(bool handled_capacity)
{
	if (!ati_pm4_host_async_chain_census)
		return;
	if (!handled_capacity) {
		ati_pm4_host_async_chain_close();
		return;
	}
	if (ati_pm4_host_async_chain_current == 0u)
		++ati_pm4_host_async_chain_sources;
	++ati_pm4_host_async_chain_current;
	++ati_pm4_host_async_chain_batches;
	if (ati_pm4_host_async_chain_current > ati_pm4_host_async_chain_max)
		ati_pm4_host_async_chain_max = ati_pm4_host_async_chain_current;
}

static bool ati_pm4_host_async_compare_prepare(void)
{
	if (!ati_pm4_host_async_compare ||
	    ati_pm4_host_async_compare_sources.load(std::memory_order_relaxed) >=
	        ATI_PM4_HOST_ASYNC_COMPARE_LIMIT)
		return false;
	uint8_t *vram = NULL;
	size_t vram_size = 0u;
	for (size_t i = 0u; i < ati_pm4_host_defer_queue.size(); ++i) {
		uint8_t *candidate = ati_pm4_host_defer_queue[i].kind ==
		        ATI_PM4_HOST_COMMAND_DRAW
		    ? ati_pm4_host_defer_queue[i].draw.vram
		    : ati_pm4_host_defer_queue[i].kind ==
		            ATI_PM4_HOST_COMMAND_DEPTH_CLEAR
		        ? ati_pm4_host_defer_queue[i].depth_clear.vram
		        : ati_pm4_host_defer_queue[i].depth_clear16.vram;
		const size_t candidate_size = ati_pm4_host_defer_queue[i].kind ==
		        ATI_PM4_HOST_COMMAND_DRAW
		    ? ati_pm4_host_defer_queue[i].draw.vram_size
		    : ati_pm4_host_defer_queue[i].kind ==
		            ATI_PM4_HOST_COMMAND_DEPTH_CLEAR
		        ? ati_pm4_host_defer_queue[i].depth_clear.vram_size
		        : ati_pm4_host_defer_queue[i].depth_clear16.vram_size;
		if (vram == NULL) {
			vram = candidate;
			vram_size = candidate_size;
		} else if (candidate != vram || candidate_size != vram_size) {
			ati_pm4_host_async_compare_alloc_failed.fetch_add(
			    1u, std::memory_order_relaxed);
			return false;
		}
	}
	if (vram == NULL || vram_size == 0u)
		return false;
	try {
		ati_pm4_host_async_compare_clone.assign(vram, vram + vram_size);
	} catch (const std::bad_alloc &) {
		ati_pm4_host_async_compare_alloc_failed.fetch_add(
		    1u, std::memory_order_relaxed);
		return false;
	} catch (const std::length_error &) {
		ati_pm4_host_async_compare_alloc_failed.fetch_add(
		    1u, std::memory_order_relaxed);
		return false;
	}
	ati_pm4_host_async_compare_live = vram;
	ati_pm4_host_async_compare_vram_size = vram_size;
	return true;
}

static void ati_pm4_host_async_compare_discard(void)
{
	ati_pm4_host_async_compare_clone.clear();
	ati_pm4_host_async_compare_live = NULL;
	ati_pm4_host_async_compare_vram_size = 0u;
	ati_pm4_host_async_compare_armed = false;
}

static void ati_pm4_host_async_compare_retired(bool retired)
{
	if (!ati_pm4_host_async_compare_armed)
		return;
	if (!retired) {
		ati_pm4_host_async_compare_retire_failed.fetch_add(
		    1u, std::memory_order_relaxed);
		ati_pm4_host_async_compare_discard();
		return;
	}

	const size_t command_count = ati_pm4_host_async_pending.size();
	/* This replay is a diagnostic oracle, not a second guest operation. Point
	 * every request at the submit-time clone and leave the retired async image
	 * authoritative; otherwise a passing observer could silently become the
	 * implementation it claims to check. */
	const bool saved_stats_active = ati_prim_call_stats_active;
	ati_prim_call_stats_active = false;
	AtiPM4HostFallbackReason reason = ATI_PM4_HOST_FALLBACK_NONE;
	AtiPM4HostRenderOutcome outcome = ATI_PM4_HOST_RENDER_HANDLED;
	for (size_t base = 0u; base < command_count &&
	     outcome == ATI_PM4_HOST_RENDER_HANDLED;
	     base += ATI_PM4_HOST_DEFER_MAX) {
		AtiPM4HostRenderRequest views[ATI_PM4_HOST_DEFER_MAX];
		const AtiPM4HostRenderRequest *requests[ATI_PM4_HOST_DEFER_MAX];
		AtiPM4HostCommand commands[ATI_PM4_HOST_DEFER_MAX] = {};
		const size_t chunk_count = std::min(
		    ATI_PM4_HOST_DEFER_MAX, command_count - base);
		size_t draw_count = 0u;
		bool has_clear = false;
		for (size_t i = 0u; i < chunk_count; ++i) {
			const AtiPM4HostOwnedCommand &owned =
			    ati_pm4_host_async_pending[base + i];
			commands[i].kind = owned.kind;
			if (owned.kind == ATI_PM4_HOST_COMMAND_DRAW) {
				views[i] = owned.draw.View();
				views[i].vram = ati_pm4_host_async_compare_clone.data();
				views[i].vram_size = ati_pm4_host_async_compare_clone.size();
				commands[i].draw = &views[i];
				requests[draw_count++] = &views[i];
			} else if (owned.kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR) {
				has_clear = true;
				commands[i].depth_clear = owned.depth_clear;
				commands[i].depth_clear.vram =
				    ati_pm4_host_async_compare_clone.data();
				commands[i].depth_clear.vram_size =
				    ati_pm4_host_async_compare_clone.size();
			} else {
				has_clear = true;
				commands[i].depth_clear16 = owned.depth_clear16;
				commands[i].depth_clear16.vram =
				    ati_pm4_host_async_compare_clone.data();
				commands[i].depth_clear16.vram_size =
				    ati_pm4_host_async_compare_clone.size();
			}
		}
		outcome = has_clear
		    ? AtiPM4HostRenderCommands(ati_pm4_host_backend, commands,
		          chunk_count, &reason)
		    : AtiPM4HostRenderBatch(ati_pm4_host_backend, requests, draw_count,
		          &reason);
	}
	ati_prim_call_stats_active = saved_stats_active;
	if (outcome != ATI_PM4_HOST_RENDER_HANDLED) {
		ati_pm4_host_async_compare_replay_failed.fetch_add(
		    1u, std::memory_order_relaxed);
		ati_pm4_host_async_compare_discard();
		return;
	}

	uint64_t diff_bytes = 0u;
	uint64_t first = UINT64_MAX;
	for (size_t i = 0u; i < ati_pm4_host_async_compare_vram_size; ++i) {
		if (ati_pm4_host_async_compare_live[i] ==
		    ati_pm4_host_async_compare_clone[i])
			continue;
		if (first == UINT64_MAX)
			first = i;
		++diff_bytes;
	}
	ati_pm4_host_async_compare_completed.fetch_add(1u, std::memory_order_relaxed);
	if (diff_bytes == 0u) {
		ati_pm4_host_async_compare_matched.fetch_add(
		    1u, std::memory_order_relaxed);
	} else {
		ati_pm4_host_async_compare_mismatched.fetch_add(
		    1u, std::memory_order_relaxed);
		ati_pm4_host_async_compare_diff_bytes.fetch_add(
		    diff_bytes, std::memory_order_relaxed);
		uint64_t expected = UINT64_MAX;
		if (ati_pm4_host_async_compare_first.compare_exchange_strong(
		        expected, first, std::memory_order_relaxed)) {
			ati_pm4_host_async_compare_first_async.store(
			    ati_pm4_host_async_compare_live[first],
			    std::memory_order_relaxed);
			ati_pm4_host_async_compare_first_sync.store(
			    ati_pm4_host_async_compare_clone[first],
			    std::memory_order_relaxed);
		}
	}
	ati_pm4_host_async_compare_discard();
}

static void ati_pm4_host_async_retire_pending(void)
{
	if (ati_pm4_host_async_pending.empty())
		return;
	const uint64_t retire_start = GetTicks_usec();
	const uint64_t ownership_us =
	    retire_start >= ati_pm4_host_async_exec_submit_us
	    ? retire_start - ati_pm4_host_async_exec_submit_us : 0u;
	AtiPM4HostFallbackReason reason = ATI_PM4_HOST_FALLBACK_NONE;
	const bool handled = AtiPM4HostRetireCommands(&reason) ==
	    ATI_PM4_HOST_RENDER_HANDLED;
	const uint64_t retire_end = GetTicks_usec();
	const uint64_t retire_us =
	    retire_end >= retire_start ? retire_end - retire_start : 0u;
	ati_pm4_host_async_exec_ownership_us.fetch_add(
	    ownership_us, std::memory_order_relaxed);
	ati_pm4_host_async_exec_retire_us.fetch_add(
	    retire_us, std::memory_order_relaxed);
	uint64_t prior = ati_pm4_host_async_exec_max_ownership_us.load(
	    std::memory_order_relaxed);
	while (ownership_us > prior &&
	       !ati_pm4_host_async_exec_max_ownership_us.compare_exchange_weak(
	           prior, ownership_us, std::memory_order_relaxed)) {}
	prior = ati_pm4_host_async_exec_max_retire_us.load(
	    std::memory_order_relaxed);
	while (retire_us > prior &&
	       !ati_pm4_host_async_exec_max_retire_us.compare_exchange_weak(
	           prior, retire_us, std::memory_order_relaxed)) {}
	if (!handled)
		ati_pm4_host_async_exec_retire_fallback.fetch_add(
		    1u, std::memory_order_relaxed);
	ati_pm4_host_async_compare_retired(handled);
	for (size_t i = 0u; i < ati_pm4_host_async_pending.size(); ++i) {
		if (handled) {
			if (ati_pm4_host_async_pending[i].kind ==
			    ATI_PM4_HOST_COMMAND_DRAW) {
				ati_pm4_host_attempted.fetch_add(1u, std::memory_order_relaxed);
				ati_pm4_host_record_handled();
			}
		} else if (!ati_pm4_host_execute_deferred(
		               ati_pm4_host_async_pending[i])) {
			fprintf(stderr,
			        "[ATI-HOST-3D-ASYNC] FATAL retirement replay rejected "
			        "index=%zu depth=%zu reason=%s\n", i,
			        ati_pm4_host_async_pending.size(),
			        AtiPM4HostFallbackReasonName(reason));
			abort();
		}
		ati_pm4_host_defer_executed.fetch_add(1u, std::memory_order_release);
		ati_pm4_host_defer_queued.fetch_sub(1u, std::memory_order_release);
	}
	ati_pm4_host_async_pending.clear();
	ati_pm4_host_async_exec_pending_batches = 0u;
	ati_pm4_host_async_exec_retired.fetch_add(1u, std::memory_order_relaxed);
}

static void ati_pm4_host_defer_flush(
	void *, AtiRage128ProbePrimFlushReason reason,
	const AtiRage128ProbePrimFlushPacket *packet)
{
	const bool capacity_flush =
	    (unsigned)reason == ATI_RAGE128_PRIM_FLUSH_REASONS;
	if (!capacity_flush)
		ati_pm4_host_async_chain_close();
	ati_pm4_host_async_close_window(reason);
	/* A later parser flush is a real ordering/visibility boundary. Retire the
	 * owned chain before newer work, except at the one measured capacity-only
	 * continuation where Metal can preserve the same color/Z authority. */
	const bool preserve_pending_for_append = ati_pm4_host_async_chain &&
	    capacity_flush && !ati_pm4_host_async_pending.empty() &&
	    ati_pm4_host_async_exec_pending_batches < ATI_PM4_HOST_ASYNC_CHAIN_MAX &&
	    ati_pm4_host_defer_queue.size() == ATI_PM4_HOST_DEFER_MAX;
	if (!preserve_pending_for_append)
		ati_pm4_host_async_retire_pending();
	if (ati_pm4_host_defer_queue.empty()) {
		if (capacity_flush)
			ati_pm4_host_async_chain_record(false);
		return;
	}
	ati_pm4_host_defer_flushing = true;
	ati_pm4_host_defer_flushes.fetch_add(1u, std::memory_order_relaxed);
	if ((unsigned)reason < ATI_RAGE128_PRIM_FLUSH_REASONS)
		ati_pm4_host_defer_breaks[reason].fetch_add(
		    1u, std::memory_order_relaxed);
	else if ((unsigned)reason == ATI_RAGE128_PRIM_FLUSH_REASONS)
		ati_pm4_host_defer_capacity_flushes.fetch_add(
		    1u, std::memory_order_relaxed);
	else
		ati_pm4_host_defer_internal_flushes.fetch_add(
		    1u, std::memory_order_relaxed);
	if (reason == ATI_RAGE128_PRIM_FLUSH_PACKET && packet != NULL &&
	    packet->type < 4u) {
		ati_pm4_host_defer_barrier_types[packet->type].fetch_add(
		    1u, std::memory_order_relaxed);
		if (packet->type == 0u) {
			const unsigned reg = packet->header & 0x7ffu;
			const uint64_t prior = ati_pm4_host_defer_barrier_type0[reg].fetch_add(
			    1u, std::memory_order_relaxed);
			ati_pm4_host_defer_barrier_type0_dwords[reg].fetch_add(
			    packet->payload_dwords, std::memory_order_relaxed);
			if ((packet->header & 0x00008000u) != 0u)
				ati_pm4_host_defer_barrier_type0_one_reg[reg].fetch_add(
				    1u, std::memory_order_relaxed);
			if (prior == 0u)
				ati_pm4_host_defer_barrier_type0_first[reg].store(
				    packet->first_value, std::memory_order_relaxed);
			else if (packet->first_value !=
			         ati_pm4_host_defer_barrier_type0_first[reg].load(
			             std::memory_order_relaxed) ||
			         packet->last_value != packet->first_value)
				ati_pm4_host_defer_barrier_type0_value_changes[reg].fetch_add(
				    1u, std::memory_order_relaxed);
			/* Four exact tuples are enough to distinguish a small state family from
			 * an unbounded stream without growing the already terminal-only census.
			 * The first, second, and last words fully describe the measured two- and
			 * three-register barriers; payload length remains separately accounted.
			 * Counts publish after values so an overlapping reporter cannot invent a
			 * populated tuple. Overflow stays loud; it is not permission to generalize. */
			bool value_recorded = false;
			for (unsigned slot = 0u;
			     slot < ATI_PM4_HOST_BARRIER_VALUE_SLOTS; ++slot) {
				const uint64_t slot_count =
				    ati_pm4_host_defer_barrier_type0_value_counts[reg][slot].load(
				        std::memory_order_relaxed);
				if (slot_count != 0u &&
				    ati_pm4_host_defer_barrier_type0_values[reg][slot].load(
				        std::memory_order_relaxed) == packet->first_value &&
				    ati_pm4_host_defer_barrier_type0_second_values[reg][slot].load(
				        std::memory_order_relaxed) == packet->second_value &&
				    ati_pm4_host_defer_barrier_type0_last_values[reg][slot].load(
				        std::memory_order_relaxed) == packet->last_value) {
					ati_pm4_host_defer_barrier_type0_value_counts[reg][slot].fetch_add(
					    1u, std::memory_order_release);
					value_recorded = true;
					break;
				}
				if (slot_count == 0u) {
					ati_pm4_host_defer_barrier_type0_values[reg][slot].store(
					    packet->first_value, std::memory_order_relaxed);
					ati_pm4_host_defer_barrier_type0_second_values[reg][slot].store(
					    packet->second_value, std::memory_order_relaxed);
					ati_pm4_host_defer_barrier_type0_last_values[reg][slot].store(
					    packet->last_value, std::memory_order_relaxed);
					ati_pm4_host_defer_barrier_type0_value_counts[reg][slot].store(
					    1u, std::memory_order_release);
					value_recorded = true;
					break;
				}
			}
			if (!value_recorded)
				ati_pm4_host_defer_barrier_type0_value_overflow[reg].fetch_add(
				    1u, std::memory_order_relaxed);
		}
		else if (packet->type == 3u)
			ati_pm4_host_defer_barrier_type3[(packet->header >> 8u) & 0xffu].fetch_add(
			    1u, std::memory_order_relaxed);
	}
	const bool saved_stats_active = ati_prim_call_stats_active;
	ati_prim_call_stats_active = false;
	std::vector<uint8_t> batch_compare_output;
	bool batch_compare_pending = false;
	bool async_source_handled = false;
	if (ati_pm4_host_defer_queue.size() > 1u) {
		AtiPM4HostRenderRequest views[ATI_PM4_HOST_DEFER_MAX];
		const AtiPM4HostRenderRequest *requests[ATI_PM4_HOST_DEFER_MAX];
		AtiPM4HostCommand commands[ATI_PM4_HOST_DEFER_MAX] = {};
		const size_t command_count = ati_pm4_host_defer_queue.size();
		size_t draw_count = 0u;
		size_t clear_count = 0u;
		bool has_clear = false;
		for (size_t i = 0u; i < command_count; ++i) {
			commands[i].kind = ati_pm4_host_defer_queue[i].kind;
			if (commands[i].kind == ATI_PM4_HOST_COMMAND_DRAW) {
				views[i] = ati_pm4_host_defer_queue[i].draw.View();
				requests[i] = &views[i];
				commands[i].draw = &views[i];
				++draw_count;
			} else if (commands[i].kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR) {
				has_clear = true;
				++clear_count;
				commands[i].depth_clear =
				    ati_pm4_host_defer_queue[i].depth_clear;
			} else {
				has_clear = true;
				++clear_count;
				commands[i].depth_clear16 =
				    ati_pm4_host_defer_queue[i].depth_clear16;
			}
		}
		ati_pm4_host_defer_batch_attempts.fetch_add(
		    1u, std::memory_order_relaxed);
		std::vector<uint8_t> batch_compare_before;
		if (has_clear && ati_pm4_host_defer_compare &&
		    ati_pm4_host_defer_compare_completed.load(
		        std::memory_order_relaxed) < ATI_PM4_HOST_DEFER_COMPARE_LIMIT) {
			try {
				batch_compare_before.assign(
				    views[0].vram, views[0].vram + views[0].vram_size);
			} catch (const std::bad_alloc &) {
				ati_pm4_host_defer_compare_alloc_failed.fetch_add(
				    1u, std::memory_order_relaxed);
			} catch (const std::length_error &) {
				ati_pm4_host_defer_compare_alloc_failed.fetch_add(
				    1u, std::memory_order_relaxed);
			}
		}
		AtiPM4HostFallbackReason batch_reason = ATI_PM4_HOST_FALLBACK_NONE;
		if (has_clear)
			ati_pm4_host_defer_mixed_attempts.fetch_add(
			    1u, std::memory_order_relaxed);
		const bool async_candidate = ati_pm4_host_async &&
		    (unsigned)reason == ATI_RAGE128_PRIM_FLUSH_REASONS &&
		    command_count == ATI_PM4_HOST_DEFER_MAX;
		const bool async_compare_ready = async_candidate &&
		    ati_pm4_host_async_pending.empty() &&
		    ati_pm4_host_async_compare_prepare();
		const bool async_append_candidate = async_candidate &&
		    ati_pm4_host_async_chain && !ati_pm4_host_async_pending.empty() &&
		    ati_pm4_host_async_exec_pending_batches < ATI_PM4_HOST_ASYNC_CHAIN_MAX;
		const AtiPM4HostSubmitOutcome async_outcome = !async_candidate
		    ? ATI_PM4_HOST_SUBMIT_FALLBACK
		    : async_append_candidate
		        ? AtiPM4HostAppendCommands(ati_pm4_host_backend, commands,
		              command_count, &batch_reason)
		        : ati_pm4_host_async_pending.empty()
		            ? AtiPM4HostSubmitCommands(ati_pm4_host_backend, commands,
		                  command_count, &batch_reason)
		            : ATI_PM4_HOST_SUBMIT_FALLBACK;
		if (async_outcome == ATI_PM4_HOST_SUBMIT_PENDING) {
			ati_pm4_host_defer_batch_handled.fetch_add(
			    1u, std::memory_order_relaxed);
			ati_pm4_host_defer_batch_draws.fetch_add(
			    draw_count, std::memory_order_relaxed);
			if (has_clear) {
				ati_pm4_host_defer_mixed_handled.fetch_add(
				    1u, std::memory_order_relaxed);
				ati_pm4_host_defer_mixed_commands.fetch_add(
				    command_count, std::memory_order_relaxed);
				ati_pm4_host_defer_mixed_clears.fetch_add(
				    clear_count, std::memory_order_relaxed);
			}
			if (async_append_candidate)
				ati_pm4_host_async_exec_appended.fetch_add(
				    1u, std::memory_order_relaxed);
			else
				ati_pm4_host_async_exec_submitted.fetch_add(
				    1u, std::memory_order_relaxed);
			ati_pm4_host_async_exec_commands.fetch_add(
			    command_count, std::memory_order_relaxed);
			if (async_append_candidate) {
				ati_pm4_host_async_pending.insert(
				    ati_pm4_host_async_pending.end(),
				    std::make_move_iterator(ati_pm4_host_defer_queue.begin()),
				    std::make_move_iterator(ati_pm4_host_defer_queue.end()));
				ati_pm4_host_defer_queue.clear();
			} else {
				ati_pm4_host_async_pending.swap(ati_pm4_host_defer_queue);
				ati_pm4_host_async_exec_submit_us = GetTicks_usec();
			}
			++ati_pm4_host_async_exec_pending_batches;
			uint64_t max_batches = ati_pm4_host_async_exec_max_batches.load(
			    std::memory_order_relaxed);
			while (ati_pm4_host_async_exec_pending_batches > max_batches &&
			       !ati_pm4_host_async_exec_max_batches.compare_exchange_weak(
			           max_batches, ati_pm4_host_async_exec_pending_batches,
			           std::memory_order_relaxed)) {}
			if (async_compare_ready) {
				ati_pm4_host_async_compare_armed = true;
				ati_pm4_host_async_compare_sources.fetch_add(
				    1u, std::memory_order_relaxed);
			}
			ati_prim_call_stats_active = saved_stats_active;
			ati_pm4_host_defer_flushing = false;
			ati_pm4_host_async_chain_record(true);
			ati_pm4_host_async_open_capacity_window();
			return;
		}
		if (async_append_candidate)
			ati_pm4_host_async_retire_pending();
		if (async_compare_ready)
			ati_pm4_host_async_compare_discard();
		const AtiPM4HostRenderOutcome batch_outcome = has_clear
		    ? AtiPM4HostRenderCommands(ati_pm4_host_backend, commands,
		          command_count, &batch_reason)
		    : AtiPM4HostRenderBatch(ati_pm4_host_backend, requests, command_count,
		          &batch_reason);
		if (batch_outcome == ATI_PM4_HOST_RENDER_HANDLED) {
			async_source_handled = true;
			if (has_clear) {
				ati_pm4_host_defer_mixed_handled.fetch_add(
				    1u, std::memory_order_relaxed);
				ati_pm4_host_defer_mixed_commands.fetch_add(
				    command_count, std::memory_order_relaxed);
				ati_pm4_host_defer_mixed_clears.fetch_add(
				    clear_count, std::memory_order_relaxed);
			}
			ati_pm4_host_defer_batch_handled.fetch_add(
			    1u, std::memory_order_relaxed);
			ati_pm4_host_defer_batch_draws.fetch_add(
			    draw_count, std::memory_order_relaxed);
			if (!batch_compare_before.empty()) {
				try {
					batch_compare_output.assign(
					    views[0].vram, views[0].vram + views[0].vram_size);
				} catch (const std::bad_alloc &) {
					ati_pm4_host_defer_compare_alloc_failed.fetch_add(
					    1u, std::memory_order_relaxed);
				} catch (const std::length_error &) {
					ati_pm4_host_defer_compare_alloc_failed.fetch_add(
					    1u, std::memory_order_relaxed);
				}
				if (!batch_compare_output.empty()) {
					memcpy(views[0].vram, batch_compare_before.data(),
					       views[0].vram_size);
					batch_compare_pending = true;
				}
			}
			if (!batch_compare_pending) {
				for (size_t i = 0u; i < command_count; ++i) {
					if (ati_pm4_host_defer_queue[i].kind ==
					    ATI_PM4_HOST_COMMAND_DRAW) {
						ati_pm4_host_attempted.fetch_add(
						    1u, std::memory_order_relaxed);
						ati_pm4_host_record_handled();
					}
					ati_pm4_host_defer_executed.fetch_add(
					    1u, std::memory_order_release);
					ati_pm4_host_defer_queued.fetch_sub(
					    1u, std::memory_order_release);
				}
				ati_pm4_host_defer_queue.clear();
				ati_prim_call_stats_active = saved_stats_active;
				ati_pm4_host_defer_flushing = false;
				ati_pm4_host_async_chain_record(
				    capacity_flush && async_source_handled);
				if (capacity_flush && async_source_handled)
					ati_pm4_host_async_open_capacity_window();
				return;
			}
		} else {
			if (has_clear)
				ati_pm4_host_defer_mixed_fallback.fetch_add(
				    1u, std::memory_order_relaxed);
			/* Batch fallback has not touched guest VRAM. Replay the complete run
			 * through the qualified per-draw host/CPU path in its original order. */
			ati_pm4_host_defer_batch_fallback.fetch_add(
			    1u, std::memory_order_relaxed);
			if ((unsigned)batch_reason < ATI_PM4_HOST_FALLBACK_COUNT &&
			    batch_reason != ATI_PM4_HOST_FALLBACK_NONE)
				ati_pm4_host_defer_batch_reasons[batch_reason].fetch_add(
				    1u, std::memory_order_relaxed);
		}
	}
	for (size_t i = 0u; i < ati_pm4_host_defer_queue.size(); ++i) {
		if (!ati_pm4_host_execute_deferred(ati_pm4_host_defer_queue[i])) {
			/* Preflight-eligible Metal state is inside the CPU oracle's supported
			 * family. Continuing after disagreement would forge parser acceptance. */
			fprintf(stderr,
			        "[ATI-HOST-3D-DEFER] FATAL cpu oracle rejected queued command "
			        "index=%zu depth=%zu\n", i, ati_pm4_host_defer_queue.size());
			abort();
		}
		ati_pm4_host_defer_executed.fetch_add(1u, std::memory_order_release);
		ati_pm4_host_defer_queued.fetch_sub(1u, std::memory_order_release);
	}
	if (batch_compare_pending) {
		const AtiPM4HostRenderRequest final_view =
		    ati_pm4_host_defer_queue[0].draw.View();
		uint64_t diff_bytes = 0u;
		uint64_t first_diff = UINT64_MAX;
		for (size_t address = 0u; address < final_view.vram_size; ++address) {
			if (batch_compare_output[address] == final_view.vram[address])
				continue;
			if (first_diff == UINT64_MAX)
				first_diff = address;
			++diff_bytes;
		}
		ati_pm4_host_defer_compare_completed.fetch_add(
		    1u, std::memory_order_relaxed);
		if (diff_bytes == 0u) {
			ati_pm4_host_defer_compare_matched.fetch_add(
			    1u, std::memory_order_relaxed);
		} else {
			ati_pm4_host_defer_compare_mismatched.fetch_add(
			    1u, std::memory_order_relaxed);
			ati_pm4_host_defer_compare_diff_bytes.fetch_add(
			    diff_bytes, std::memory_order_relaxed);
			uint64_t no_first = UINT64_MAX;
			if (ati_pm4_host_defer_compare_first.compare_exchange_strong(
			        no_first, first_diff, std::memory_order_relaxed))
				fprintf(stderr,
				        "[ATI-HOST-3D-DEFER-COMPARE-FIRST] diff_bytes=%llu "
				        "first=%08llx batch=%02x sequential=%02x\n",
				        (unsigned long long)diff_bytes,
				        (unsigned long long)first_diff,
				        batch_compare_output[first_diff],
				        final_view.vram[first_diff]);
		}
	}
	ati_pm4_host_defer_queue.clear();
	ati_prim_call_stats_active = saved_stats_active;
	ati_pm4_host_defer_flushing = false;
	ati_pm4_host_async_chain_record(capacity_flush && async_source_handled);
	if (capacity_flush && async_source_handled)
		ati_pm4_host_async_open_capacity_window();
}

static bool ati_pm4_host_defer_enqueue(
	const AtiPM4HostRenderRequest &request)
{
	if (ati_pm4_host_defer_queue.size() >= ATI_PM4_HOST_DEFER_MAX)
		ati_pm4_host_defer_flush(NULL, ATI_RAGE128_PRIM_FLUSH_REASONS, NULL);
	try {
		ati_pm4_host_defer_queue.emplace_back();
	} catch (const std::bad_alloc &) {
		ati_pm4_host_defer_ownership_fallback.fetch_add(
		    1u, std::memory_order_relaxed);
		return false;
	} catch (const std::length_error &) {
		ati_pm4_host_defer_ownership_fallback.fetch_add(
		    1u, std::memory_order_relaxed);
		return false;
	}
	ati_pm4_host_defer_queue.back().kind = ATI_PM4_HOST_COMMAND_DRAW;
	if (!ati_pm4_host_defer_queue.back().draw.Assign(&request)) {
		ati_pm4_host_defer_queue.pop_back();
		ati_pm4_host_defer_ownership_fallback.fetch_add(
		    1u, std::memory_order_relaxed);
		return false;
	}
	const uint64_t depth = ati_pm4_host_defer_queue.size();
	const uint64_t owned_total = depth + ati_pm4_host_async_pending.size();
	ati_pm4_host_defer_enqueued.fetch_add(1u, std::memory_order_relaxed);
	ati_pm4_host_defer_queued.store(owned_total, std::memory_order_release);
	ati_pm4_host_async_record_owned_command();
	uint64_t prior = ati_pm4_host_defer_max_depth.load(std::memory_order_relaxed);
	while (depth > prior && !ati_pm4_host_defer_max_depth.compare_exchange_weak(
	       prior, depth, std::memory_order_relaxed)) {}
	return true;
}

static AtiRage128ProbeDepthClearDisposition ati_pm4_depth_clear(
    void *opaque, uint32_t byte_offset, uint32_t pitch_pixels,
    uint32_t bytes_per_pixel, bool tiled,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height,
    uint32_t depth)
{
	if (ati_pm4_host_defer && !ati_pm4_host_defer_flushing &&
	    !ati_pm4_host_defer_queue.empty() &&
	    ati_pm4_host_defer_queue.size() < ATI_PM4_HOST_DEFER_MAX &&
	    ati_apertures_on && fb_aperture_mapped) {
		const size_t prior_size = ati_pm4_host_defer_queue.size();
		try {
			ati_pm4_host_defer_queue.emplace_back();
		} catch (const std::bad_alloc &) {
			ati_pm4_host_defer_ownership_fallback.fetch_add(
			    1u, std::memory_order_relaxed);
		} catch (const std::length_error &) {
			ati_pm4_host_defer_ownership_fallback.fetch_add(
			    1u, std::memory_order_relaxed);
		}
		if (ati_pm4_host_defer_queue.size() == prior_size + 1u) {
			AtiPM4HostOwnedCommand &owned = ati_pm4_host_defer_queue.back();
			owned.kind = ATI_PM4_HOST_COMMAND_DEPTH_CLEAR;
			owned.depth_clear.vram =
			    (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
			owned.depth_clear.vram_size = PCI_ATI_DISPLAY_APER_SIZE;
			owned.depth_clear.byte_offset = byte_offset;
			owned.depth_clear.pitch_pixels = pitch_pixels;
			owned.depth_clear.bytes_per_pixel = bytes_per_pixel;
			owned.depth_clear.tiled = tiled;
			owned.depth_clear.x = x;
			owned.depth_clear.y = y;
			owned.depth_clear.width = width;
			owned.depth_clear.height = height;
			owned.depth_clear.depth = depth;
			const uint64_t queue_depth = ati_pm4_host_defer_queue.size();
			const uint64_t owned_total =
			    queue_depth + ati_pm4_host_async_pending.size();
			ati_pm4_host_defer_enqueued.fetch_add(1u, std::memory_order_relaxed);
			ati_pm4_host_defer_queued.store(owned_total, std::memory_order_release);
			ati_pm4_host_async_record_owned_command();
			return ATI_RAGE128_DEPTH_CLEAR_DEFERRED;
		}
	}
	/* If ownership is unavailable, older draws must become visible before the
	 * synchronous clear. Otherwise a resource failure could reverse draw/clear. */
	if (!ati_pm4_host_defer_queue.empty())
		ati_pm4_host_defer_flush(NULL,
		    (AtiRage128ProbePrimFlushReason)(ATI_RAGE128_PRIM_FLUSH_REASONS + 1u),
		    NULL);
	return ati_pm4_depth_clear_cpu(opaque, byte_offset, pitch_pixels,
	    bytes_per_pixel, tiled, x, y, width, height, depth);
}

/* #2852 G3D-E2 default-off TEX_CACHE_SPLIT admission
 * (NS_M18_RAGE128PS_TEX_CACHE_SPLIT). See AtiRage128AdmitTexCacheSplit for
 * the bounds. seen counts draws that carry the bit; admitted counts the subset
 * whose value was normalized. The rest still reach the unchanged reject path. */
static bool ati_tex_cache_split_gate = false;
static std::atomic<uint64_t> ati_tex_cache_split_seen{0u};
static std::atomic<uint64_t> ati_tex_cache_split_admitted{0u};

static bool ati_pm4_prim32(void *opaque, uint32_t format, uint32_t control,
                           const uint32_t *vertex_words, uint32_t copy_words,
	                           const uint32_t *context,
	                           uint16_t context_valid,
	                           uint32_t scale_3d_cntl,
	                           uint32_t fpu_setup,
	                           bool fpu_setup_valid,
	                           uint32_t constant_color,
	                           bool constant_color_valid,
	                           uint32_t mc_src1_cntl,
	                           bool mc_src1_cntl_valid,
	                           uint32_t prim_tex_cntl,
	                           uint32_t prim_tex_combine,
	                           uint32_t tex_size_pitch,
	                           const uint32_t *tex_offsets,
	                           uint16_t tex_offset_valid,
	                           const uint8_t *fog_table,
	                           bool fog_table_valid)
{
	/* Normalize once at the device seam so the CPU oracle, the Metal request
	 * and any deferred copy all see the same value. Without this, Metal
	 * declines the draw and the CPU fallback rejects it at `context`, so the
	 * draw is never rendered. */
	if (ati_tex_cache_split_gate &&
	    (scale_3d_cntl & ATI_RAGE128_SCALE_TEX_CACHE_SPLIT) != 0u) {
		ati_tex_cache_split_seen.fetch_add(1u, std::memory_order_relaxed);
		const uint32_t admitted = AtiRage128AdmitTexCacheSplit(scale_3d_cntl,
		    true, mc_src1_cntl, mc_src1_cntl_valid);
		if (admitted != scale_3d_cntl) {
			ati_tex_cache_split_admitted.fetch_add(1u,
			    std::memory_order_relaxed);
			scale_3d_cntl = admitted;
		}
	}
	if (ati_apertures_on && fb_aperture_mapped) {
		AtiPM4HostRenderRequest request = {};
		request.format = format;
		request.control = control;
		request.vertex_words = vertex_words;
		request.vertex_word_count = copy_words;
		request.context = context;
		request.context_valid = context_valid;
		request.scale_3d_cntl = scale_3d_cntl;
		request.fpu_setup = fpu_setup;
		request.fpu_setup_valid = fpu_setup_valid;
		request.constant_color = constant_color;
		request.constant_color_valid = constant_color_valid;
		request.mc_src1_cntl = mc_src1_cntl;
		request.mc_src1_cntl_valid = mc_src1_cntl_valid;
		request.prim_tex_cntl = prim_tex_cntl;
		request.prim_tex_combine = prim_tex_combine;
		request.tex_size_pitch = tex_size_pitch;
		request.tex_offsets = tex_offsets;
		request.tex_offset_valid = tex_offset_valid;
		request.fog_table = fog_table;
		request.fog_table_valid = fog_table_valid;
		request.vram = (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
		request.vram_size = PCI_ATI_DISPLAY_APER_SIZE;
		request.framebuffer_width = ati_live_framebuffer_width.load(
		    std::memory_order_acquire);
		request.framebuffer_height = ati_live_framebuffer_height.load(
		    std::memory_order_acquire);
		if (ati_pm4_host_backend == ATI_PM4_HOST_BACKEND_CPU) {
			if (!ati_prim_call_stats_active) {
				AtiPM4HostFallbackReason cpu_reason =
				    ATI_PM4_HOST_FALLBACK_NONE;
				if (AtiPM4HostRenderCpuOracle(&request, &cpu_reason) ==
				    ATI_PM4_HOST_RENDER_HANDLED) {
					ati_prim_sink_entered.fetch_add(
					    1u, std::memory_order_release);
					bool expected = false;
					if (ati_prim_sink_report_registered.compare_exchange_strong(
					        expected, true, std::memory_order_relaxed))
						atexit(ati_prim_sink_report);
					pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
					AtiRage128PrimSinkAccept(&ati_prim_sink_ledger);
					pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
					return true;
				}
			}
		} else {
		/* The lifecycle observer arms this before dispatch. A Metal-handled draw
		 * has no CPU fragment census yet, so publish an honest empty record instead
		 * of inheriting the preceding CPU draw's hashes and bounds. */
		if (ati_prim_call_stats_active)
			ati_prim_call_stats = AtiPrimCallStats();
		if (ati_pm4_host_defer && !ati_pm4_host_defer_flushing) {
			const AtiRage128ProbePrimFlushReason internal_flush =
			    (AtiRage128ProbePrimFlushReason)(ATI_RAGE128_PRIM_FLUSH_REASONS + 1u);
			/* Per-call pixel observers require immediate completion. Flush older work
			 * first and keep this call synchronous instead of publishing stale stats. */
			if (ati_prim_call_stats_active || ati_pm4_host_compare) {
				ati_pm4_host_defer_flush(NULL, internal_flush, NULL);
			} else {
				AtiPM4HostFallbackReason preflight_reason =
				    ATI_PM4_HOST_FALLBACK_NONE;
				if (AtiPM4HostPreflight(ati_pm4_host_backend, &request,
				        &preflight_reason) == ATI_PM4_HOST_PREFLIGHT_ELIGIBLE) {
					if (ati_pm4_host_defer_enqueue(request))
						return true;
					/* Ownership failure cannot drop an accepted draw. Complete prior
					 * work, then let the ordinary synchronous host/CPU path run it. */
					ati_pm4_host_defer_flush(NULL, internal_flush, NULL);
				} else {
					/* Unsupported state must not overtake eligible draws already queued. */
					ati_pm4_host_defer_flush(NULL, internal_flush, NULL);
				}
			}
		}
		std::vector<uint8_t> compare_before;
		/* Compare against the shared CPU oracle across all supported host
		 * capabilities. Snapshotting before dispatch lets the CPU oracle replay
		 * the identical draw and compare byte-for-byte. */
		const uint32_t compare_state_mask =
		    AtiPM4HostUnsupportedStateMask(&request);
		const uint32_t compare_dst_datatype = context != NULL
		    ? (context[ATI_RAGE128_CTX_GUI_MASTER_CNTL] >> 8u) & 0x0fu : 0u;
		const uint32_t compare_min_filter = (prim_tex_cntl >> 1u) & 7u;
		const uint32_t compare_mag_filter = (prim_tex_cntl >> 4u) & 7u;
		const bool compare_filter =
		    (compare_min_filter == 0u && compare_mag_filter == 0u) ||
		    (compare_min_filter == 1u && compare_mag_filter == 1u) ||
		    (compare_min_filter == 2u && compare_mag_filter == 2u) ||
		    (compare_min_filter == 5u &&
		     (compare_mag_filter == 5u || compare_mag_filter == 1u));
		const uint64_t compare_filter_completed = compare_min_filter == 5u
		    ? ati_pm4_host_compare_trilinear.load(std::memory_order_relaxed)
		    : ati_pm4_host_compare_nearest.load(std::memory_order_relaxed);
		const bool compare_candidate = ati_pm4_host_compare &&
		    compare_filter_completed < ATI_PM4_HOST_COMPARE_LIMIT &&
		    compare_state_mask == (ATI_PM4_HOST_STATE_DEPTH |
		                           ATI_PM4_HOST_STATE_TEXTURE |
		                           ATI_PM4_HOST_STATE_BLEND |
		                           ATI_PM4_HOST_STATE_PERSPECTIVE) &&
		    compare_filter &&
		    (compare_dst_datatype == 3u || compare_dst_datatype == 6u);
		if (compare_candidate)
			compare_before.assign(request.vram,
			                      request.vram + request.vram_size);
		ati_pm4_host_attempted.fetch_add(1u, std::memory_order_relaxed);
		AtiPM4HostFallbackReason fallback_reason = ATI_PM4_HOST_FALLBACK_NONE;
		if (AtiPM4HostRender(ati_pm4_host_backend, &request, &fallback_reason) ==
		    ATI_PM4_HOST_RENDER_HANDLED) {
			ati_pm4_host_handled.fetch_add(1u, std::memory_order_relaxed);
			if (!compare_before.empty()) {
				std::vector<uint8_t> compare_metal(
				    request.vram, request.vram + request.vram_size);
				memcpy(request.vram, compare_before.data(), request.vram_size);
				AtiPM4HostFallbackReason cpu_compare_reason =
				    ATI_PM4_HOST_FALLBACK_NONE;
				const bool cpu_result =
				    AtiPM4HostRenderCpuOracle(&request, &cpu_compare_reason) ==
				    ATI_PM4_HOST_RENDER_HANDLED;
				size_t first_diff = request.vram_size;
				uint64_t diff_bytes = 0u;
				for (size_t address = 0u; address < request.vram_size; ++address) {
					if (compare_metal[address] == request.vram[address])
						continue;
					if (first_diff == request.vram_size)
						first_diff = address;
					++diff_bytes;
				}
				const uint64_t ordinal = ati_pm4_host_compare_completed.fetch_add(
				    1u, std::memory_order_relaxed) + 1u;
				(compare_min_filter == 5u ? ati_pm4_host_compare_trilinear
				                          : ati_pm4_host_compare_nearest)
				    .fetch_add(1u, std::memory_order_relaxed);
				if (cpu_result && diff_bytes == 0u) {
					ati_pm4_host_compare_matched.fetch_add(
					    1u, std::memory_order_relaxed);
				} else {
					ati_pm4_host_compare_mismatched.fetch_add(
					    1u, std::memory_order_relaxed);
					ati_pm4_host_compare_diff_bytes.fetch_add(
					    diff_bytes, std::memory_order_relaxed);
					if (!cpu_result)
						ati_pm4_host_compare_cpu_rejected.fetch_add(
						    1u, std::memory_order_relaxed);
					if (first_diff != request.vram_size) {
						uint64_t no_first = UINT64_MAX;
						if (ati_pm4_host_compare_first_address.compare_exchange_strong(
						        no_first, first_diff, std::memory_order_relaxed)) {
							ati_pm4_host_compare_first_before.store(
							    compare_before[first_diff], std::memory_order_relaxed);
							ati_pm4_host_compare_first_metal.store(
							    compare_metal[first_diff], std::memory_order_relaxed);
							ati_pm4_host_compare_first_cpu.store(
							    request.vram[first_diff], std::memory_order_relaxed);
							fprintf(stderr,
							        "[ATI-HOST-3D-COMPARE-FIRST] ordinal=%llu "
							        "diff_bytes=%llu first=%08llx before=%02x "
							        "metal=%02x cpu=%02x cpu_result=%u\n",
							        (unsigned long long)ordinal,
							        (unsigned long long)diff_bytes,
							        (unsigned long long)first_diff,
							        compare_before[first_diff],
							        compare_metal[first_diff],
							        request.vram[first_diff], cpu_result ? 1u : 0u);
						}
					}
				}
				if (cpu_result) {
					ati_prim_sink_entered.fetch_add(
					    1u, std::memory_order_release);
					bool expected = false;
					if (ati_prim_sink_report_registered.compare_exchange_strong(
					        expected, true, std::memory_order_relaxed))
						atexit(ati_prim_sink_report);
					pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
					AtiRage128PrimSinkAccept(&ati_prim_sink_ledger);
					pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
					return true;
				}
				return ati_pm4_prim32_cpu(opaque, format, control, vertex_words,
				    copy_words, context, context_valid, scale_3d_cntl,
				    fpu_setup, fpu_setup_valid, constant_color,
				    constant_color_valid, mc_src1_cntl, mc_src1_cntl_valid,
				    prim_tex_cntl, prim_tex_combine, tex_size_pitch,
				    tex_offsets, tex_offset_valid, fog_table, fog_table_valid);
			}
			ati_prim_sink_entered.fetch_add(1u, std::memory_order_release);
			bool expected = false;
			if (ati_prim_sink_report_registered.compare_exchange_strong(
			        expected, true, std::memory_order_relaxed))
				atexit(ati_prim_sink_report);
			pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
			AtiRage128PrimSinkAccept(&ati_prim_sink_ledger);
			pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
			return true;
		}
		/* The backend contract guarantees no guest VRAM write on fallback, so
		 * Linux, unavailable Metal, and unsupported state fall back cleanly
		 * to the shared CPU oracle, then the legacy staged CPU sink. */
		ati_pm4_host_record_fallback(request, fallback_reason);
		if (!ati_prim_call_stats_active) {
			AtiPM4HostFallbackReason cpu_fb_reason = ATI_PM4_HOST_FALLBACK_NONE;
			if (AtiPM4HostRenderCpuOracle(&request, &cpu_fb_reason) ==
			    ATI_PM4_HOST_RENDER_HANDLED) {
				ati_prim_sink_entered.fetch_add(1u, std::memory_order_release);
				bool expected = false;
				if (ati_prim_sink_report_registered.compare_exchange_strong(
				        expected, true, std::memory_order_relaxed))
					atexit(ati_prim_sink_report);
				pthread_mutex_lock(&ati_prim_sink_ledger_mutex);
				AtiRage128PrimSinkAccept(&ati_prim_sink_ledger);
				pthread_mutex_unlock(&ati_prim_sink_ledger_mutex);
				return true;
			}
		}
		}
	}
	return ati_pm4_prim32_cpu(opaque, format, control, vertex_words, copy_words,
	                         context, context_valid, scale_3d_cntl,
	                         fpu_setup, fpu_setup_valid,
	                         constant_color, constant_color_valid,
	                         mc_src1_cntl, mc_src1_cntl_valid, prim_tex_cntl,
	                         prim_tex_combine, tex_size_pitch, tex_offsets,
	                         tex_offset_valid, fog_table, fog_table_valid);
}

static void nw_ati_cursor_edge(void *, int16_t x, int16_t y, bool visible)
{
	/* Rage128 uses (0x7ff,0x7ff) as a transient park between real updates. That
	 * is ATI register protocol, not a request to hide the shared host cursor.
	 * Filter it here so video_set_cursor_position() can still honor genuine
	 * visible=false calls from the generic video driver. */
	if (visible)
		video_set_cursor_position(x, y, true);
}


void ati_vblank_report(void)
{
	newworld_runtime_stop();
	if (!newworld_machine.ati_enabled())
		return;
	/* #860: the ATI VBLANK IRQ counters have never been reported anywhere, so
	 * "enabling it breaks the boot" had no evidence about WHY. The device model
	 * asserts only while (gen_int_cntl & gen_int_status & CRTC_VBLANK_INT) and
	 * expects the guest ISR to clear GEN_INT_STATUS (0x0044), which deasserts.
	 * The discriminating shapes:
	 *
	 *   assertions >> deassertions   the line latches high and never clears --
	 *                                a level-triggered storm, and the boot
	 *                                livelocks in the handler.
	 *   assertions == 0              the guest never set GEN_INT_CNTL, so the
	 *                                IRQ is not the proximate cause at all and
	 *                                the mere BINDING is what costs the boot.
	 *   assertions ~= deassertions   delivery is clean and the boot failure is
	 *                                somewhere else entirely.
	 *
	 * Printed before the timer is cancelled so the state is the live one. */
	/* #860/#681: is the guest even LISTENING on the source we assert into?
	 * The AGP bridge's interrupt-map does carry a correct row for the ATI devnum
	 * (0x10 << 11 = 0x8000, masked by 0xf800 -> source 0x1b level), so routing is
	 * described. What has never been read is whether the guest UNMASKS it.
	 *
	 *   IVPR bit 31 (0x80000000) = MASKED. A masked source means the guest never
	 *   registered an ISR, and our assertion cannot reach the CPU -- so the boot
	 *   failure is NOT an interrupt storm and the whole storm reading is wrong.
	 *   Unmasked with no acks means the opposite: it reaches the CPU and nothing
	 *   services it.
	 *
	 * Printed next to a source the guest demonstrably services (0x19, the Cuda
	 * 60Hz tick) so "masked" cannot be an artifact of reading the wrong window. */
	{
		/* GUARDED reader, not ReadMacInt32: this runs from atexit, where the
		 * guest virtual window may already be gone, and a diagnostic must never
		 * crash the run it is diagnosing (PR #639). The sentinel is reported as
		 * "unreadable", never folded into a conclusion. */
		const uint32_t VPIC = 0x00020000u;   /* guest virtual OpenPIC window */
		const uint32_t src = MachineAtiAgpTopologyEnabled() ? 0x1bu : 0x1du;
		const uint32_t ivpr = newworld_machine.openpic().ivpr[src];
		const uint32_t c_ivpr = newworld_machine.openpic().ivpr[0x19u];
		if (ivpr == 0xffffffffu || c_ivpr == 0xffffffffu) {
			fprintf(stderr, "[ATI-IRQ] OpenPIC mask state UNREADABLE at exit "
			        "(src 0x%02x ivpr=%08x, control 0x19 ivpr=%08x) -- no "
			        "conclusion\n", (unsigned)src, ivpr, c_ivpr);
		} else {
			fprintf(stderr, "[ATI-IRQ] OpenPIC src 0x%02x ivpr=%08x %s | control "
			        "src 0x19 (Cuda tick, demonstrably serviced) ivpr=%08x %s\n",
			        (unsigned)src, ivpr,
			        (ivpr & 0x80000000u) ? "**MASKED -- guest never registered an "
			                               "ISR, so our assertion never reached the "
			                               "CPU and the storm reading is wrong**"
			                             : "enabled",
			        c_ivpr, (c_ivpr & 0x80000000u) ? "MASKED" : "enabled");
			/* VECTOR CENSUS. Round 54 noticed src 0x1b and 0x19 both reading
			 * vector 0x80 and deliberately did NOT call it a finding: two
			 * registers cannot distinguish "these two share a vector" from "the
			 * model assigns 0x80 to everything". Dump the whole set the guest
			 * uses, with the ones it demonstrably services alongside. Distinct
			 * vectors per source kills the shared-vector idea outright; 0x80
			 * everywhere makes it a model defect rather than an ATI one. */
			static const struct { uint32_t s; const char *n; } CENSUS[] = {
				{0x19u, "Cuda 60Hz tick (serviced)"},
				{0x1au, "USB OHCI"},
				{0x1bu, "AGP display / ATI"},
				{0x1du, "display / NSDP"},
				{0x0du, "IDE0 (serviced)"},
				{0x24u, "ESCC-B"},
				{0x25u, "ESCC-A"},
			};
			/* ⚠ CORRECTED. The first cut read the GUEST WINDOW and applied
			 * OPENPIC_IVPR_MASK to it. That constant describes the MODEL's
			 * shadow, which is native order; the window read is the guest's
			 * little-endian view, so the two are not interchangeable. The
			 * project's own reader makes exactly this distinction -- it decodes
			 * `p->ivpr[src]` and prints the window value separately as
			 * `ivpr-raw`. Mixing them is what produced a census where every
			 * source read vector 0x80. Decode the SHADOW; print the raw beside
			 * it so the two views stay visible and comparable. */
			fprintf(stderr, "[ATI-IRQ] OpenPIC vector census (shadow decoded; "
			        "raw = guest-window view, little-endian):\n");
			for (unsigned i = 0; i < sizeof(CENSUS)/sizeof(CENSUS[0]); i++) {
				const uint32_t sh = newworld_machine.openpic().ivpr[CENSUS[i].s];
				const uint32_t raw = ns_m18_bootstate_read32(VPIC + (CENSUS[i].s << 5));
				fprintf(stderr, "[ATI-IRQ]   src 0x%02x  shadow=%08x vector=0x%02x "
				        "prio=%u %-8s raw=%08x  %s\n",
				        (unsigned)CENSUS[i].s, sh,
				        (unsigned)(sh & OPENPIC_VECTOR_MASK),
				        (unsigned)((sh & OPENPIC_IVPR_PRIO_MASK) >> 16),
				        (sh & OPENPIC_IVPR_MASK) ? "MASKED" : "enabled",
				        raw, CENSUS[i].n);
			}
		}
	}
	/* Fable consult #4, discriminator: with the source UNMASKED (Round 55), the
	 * split is whether the CPU ever took the exception and IACKed it.
	 *   iacks == 0 -> never delivered; the fault is above the PIC
	 *   iacks  > 0 with no leaf entry -> delivered but unrouted, i.e. the
	 *                (set, member) the driver installed on is not what this
	 *                source dispatches to -- the mapping defect
	 * Printed beside the source the guest demonstrably services, so a zero here
	 * cannot be an artifact of reading a dead counter. */
	{
		const uint32_t src = MachineAtiAgpTopologyEnabled() ? 0x1bu : 0x1du;
		fprintf(stderr, "[ATI-IRQ] OpenPIC delivery: src 0x%02x raises=%llu "
		        "iacks=%llu eois=%llu | control src 0x19 (Cuda tick) "
		        "iacks=%llu eois=%llu | totals iacks=%llu spurious=%llu bad=%llu\n",
		        (unsigned)src,
		        (unsigned long long)newworld_machine.openpic().raises[src],
		        (unsigned long long)newworld_machine.openpic().iacks[src],
		        (unsigned long long)newworld_machine.openpic().eois[src],
		        (unsigned long long)newworld_machine.openpic().iacks[0x19u],
		        (unsigned long long)newworld_machine.openpic().eois[0x19u],
		        (unsigned long long)newworld_machine.openpic().iacks_total,
		        (unsigned long long)newworld_machine.openpic().iacks_spurious,
		        (unsigned long long)newworld_machine.openpic().iacks_bad);
	}
	fprintf(stderr, "[ATI-IRQ] vblank_ticks=%llu irq_assertions=%llu "
	        "irq_deassertions=%llu cntl_writes=%llu status_writes=%llu "
	        "gen_int_cntl=%08x gen_int_status=%08x "
	        "asserted=%d -> %s\n",
	        (unsigned long long)newworld_machine.ati_rage128_probe().vblank_ticks,
	        (unsigned long long)newworld_machine.ati_rage128_probe().irq_assertions,
	        (unsigned long long)newworld_machine.ati_rage128_probe().irq_deassertions,
	        (unsigned long long)newworld_machine.ati_rage128_probe().gen_int_cntl_writes,
	        (unsigned long long)newworld_machine.ati_rage128_probe().gen_int_status_writes,
	        (unsigned)newworld_machine.ati_rage128_probe().gen_int_cntl,
	        (unsigned)newworld_machine.ati_rage128_probe().gen_int_status,
	        (int)newworld_machine.ati_rage128_probe().irq_asserted,
	        newworld_machine.ati_rage128_probe().irq_assertions == 0
	          ? "guest NEVER enabled GEN_INT_CNTL (no interrupt was ever raised)"
	          /* ⚠ The first cut used `> deassertions + 1`, meaning to tolerate one
	           * in-flight assertion. That is exactly the observed case (1
	           * assertion, 0 deassertions, line still high), so it labelled a
	           * permanently latched line "delivery balanced". Use the live
	           * irq_asserted state, which no threshold can fudge. */
	          : (newworld_machine.ati_rage128_probe().irq_asserted
	               ? "**LATCHED HIGH** -- line still asserted; guest never "
	                 "cleared GEN_INT_STATUS"
	               : "delivery balanced"));
	fflush(stderr);
}

static void ati_pm4_host_reset_cb(void *)
{
	if (ati_pm4_host_defer)
		ati_pm4_host_defer_flush(NULL, ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT, NULL);
	if (!AtiPM4HostReset(ati_pm4_host_backend)) {
		fprintf(stderr,
		        "[ATI-HOST-3D] FATAL: pending host work crossed ATI reset\n");
		abort();
	}
}

static void ati_pm4_bind_device_callbacks(AtiRage128ProbeDevice *probe, void *)
{
	const bool ati_pm4_2d = MachineEnvFlag("NS_M18_ATI_PM4_2D");
	const bool ati_rage128ps_identity = MachineAtiRage128PsIdentityEnabled();
	const bool ati_r100_identity = MachineAtiR100IdentityEnabled();
	const bool ati_rage128ps_execution =
	    ati_pm4_2d && ati_apertures_on && ati_rage128ps_identity && !ati_r100_identity;

	if (ati_repaint_ledger_enabled || ati_packet_pixmap_owner_enabled) {
		AtiRage128ProbeBindPM4PaintDecision(probe, ati_repaint_paint_decision, NULL);
	}
	AtiRage128ProbeSetAccessRing(probe, ati_access_ring_cached);
	AtiRage128ProbeBindPM4Observer(probe,
	                               ati_pm4_trace_cached || ati_pm4_2d,
	                               ati_pm4_read_guest_le32, NULL,
	                               ati_pm4_get_agp_gart_base, NULL);
	AtiRage128ProbeSetGuestRAMWindow(probe, RAMBaseHost, RAMBase, RAMSize);
	if (MachineEnvFlag("NS_ATI_PM4_OVERRUN_MAP")) {
		const bool observed = ati_pm4_trace_cached || ati_pm4_2d;
		AtiRage128ProbeSetPM4OverrunMap(probe, observed, 0x01181000u, 0x01184000u);
	}
	AtiRage128ProbeBindPM42D(probe, ati_pm4_2d && ati_apertures_on,
	                         ati_pm4_fill32, NULL,
	                         ati_pm4_copy32, NULL,
	                         ati_pm4_hostdata32, probe);
	AtiRage128ProbeBindPM4Paint15(probe, ati_rage128ps_execution,
	                              ati_r100_paint15, NULL);
	{
		const char *general_env = getenv("NS_ATI_2D_GENERAL");
		const bool general_on = ati_rage128ps_execution &&
		    !(general_env && general_env[0] == '0' && general_env[1] == 0);
		AtiRage128ProbeBindPM4General(probe, general_on,
		                              ati_pm4_fill_any, NULL,
		                              ati_pm4_mono_invert_any, NULL);
		AtiRage128ProbeBindPM4Raster(probe, general_on ? ati_pm4_raster_vram : NULL, NULL);
	}
	const bool mono_on = ati_rage128ps_execution &&
	    MachineFrontierGate("NS_RAGE128_MONO_INVERT32");
	AtiRage128ProbeBindMonoInvert32(probe, mono_on ? ati_pm4_mono_invert32 : NULL, NULL);
	AtiRage128ProbeBindDefaultHostdata(
	    probe, ati_rage128ps_execution && MachineEnvFlag("NS_M18_RAGE128PS_FINDER_HOSTDATA"),
	    ati_pm4_default_hostdata, NULL);
	AtiRage128ProbeSetLowerHostdataExecution(
	    probe, ati_rage128ps_execution && MachineEnvFlag("NS_M18_RAGE128PS_LOWER_UPLOAD"));
	AtiRage128ProbeSetLargeHostdataExecution(
	    probe, ati_rage128ps_execution && MachineEnvFlag("NS_M18_RAGE128PS_LARGE_UPLOAD"));
	{
		const char *general_upload_env = getenv("NS_M18_RAGE128PS_GENERAL_UPLOAD");
		bool general_upload_on = true;
		if (general_upload_env != NULL && *general_upload_env != '\0') {
			if (strcmp(general_upload_env, "0") == 0)
				general_upload_on = false;
		}
		AtiRage128ProbeSetGeneralHostdataExecution(
		    probe, ati_rage128ps_execution && general_upload_on);
	}
	AtiRage128ProbeSetTopologyExpansion(
	    probe, ati_rage128ps_execution && MachineEnvFlag("NS_M18_RAGE128PS_TOPOLOGY_EXPAND"));
	AtiRage128ProbeBindPM4DepthClear(probe, ati_rage128ps_execution,
	                                 ati_pm4_depth_clear, NULL);
	AtiRage128ProbeBindPM43D(probe, ati_rage128ps_execution, ati_pm4_prim32, NULL);
	AtiRage128ProbeBindPM43DFlush(probe, ati_pm4_host_defer ? ati_pm4_host_defer_flush : NULL, NULL);
	const bool ati_pm4_presentation = ati_rage128ps_execution;
	AtiRage128ProbeBindPM4Presentation(
	    probe,
	    ati_pm4_presentation ? ati_pm4_presentation_now_seconds : NULL, NULL,
	    ati_pm4_presentation ? ati_pm4_presentation_census : NULL, NULL,
	    ati_pm4_presentation ? ati_pm4_presentation_capture_copy : NULL, NULL);
	AtiRage128ProbeBindPM4FrameLifecycle(
	    probe,
	    ati_rage128ps_execution && MachineEnvFlag("NS_M18_RAGE128PS_FRAME_LIFECYCLE"),
	    ati_pm4_frame_lifecycle_publish_cb, NULL);
	AtiRage128ProbeBindPM4PrecursorPrim(
	    probe,
	    ati_rage128ps_execution &&
	        MachineEnvFlag("NS_M18_RAGE128PS_FRAME_LIFECYCLE") &&
	        !ati_pm4_host_defer,
	    ati_precursor_prim_observe, NULL);
	AtiRage128ProbeBindR100ScratchWriteback(
	    probe, ati_r100_identity, ati_r100_write_guest_le32, NULL);
	AtiRage128ProbeBindR100CP(
	    probe, ati_r100_identity,
	    ati_pm4_read_guest_le32, NULL,
	    ati_pm4_get_agp_gart_base, NULL,
	    ati_r100_hostdata15, NULL,
	    ati_r100_paint15, NULL,
	    ati_r100_mono15, NULL);
	AtiRage128ProbeBindR100Mono32(probe, ati_r100_mono32, NULL);
	AtiRage128ProbeBindR100Hostdata32(probe, ati_r100_hostdata32, NULL);
	AtiRage128ProbeBindR100TransBlt15(probe, ati_r100_trans_blt15, NULL);
	AtiRage128ProbeBindR100TransBlt32(probe, ati_r100_trans_blt32, NULL);
	AtiRage128ProbeBindR100Paint32(probe, ati_r100_paint32, NULL);
	AtiRage128ProbeBindR100BulkHostdata(probe, ati_r100_bulk_hostdata, NULL);
	AtiRage128ProbeBindR100PaintMulti15(probe, ati_r100_paint_multi15, NULL);
	AtiRage128ProbeBindR100PaintMulti32(probe, ati_r100_paint_multi32, NULL);
	AtiRage128ProbeBindR100HiddenClear32(probe, ati_r100_hidden_clear32, NULL);
	AtiRage128ProbeBindR100HiddenCopy32(probe, ati_r100_hidden_copy32, NULL);
}

void ati_pm4_runtime_configure(NewWorldAtiConfig *config,
                               bool display_device_on,
                               bool apertures_on,
                               bool agp_topology_on)
{
	memset(config, 0, sizeof(*config));
	const bool enabled = display_device_on && MachineAtiDisplayProbeEnabled();
	config->enabled = enabled;
	config->coherent_apertures = apertures_on;
	config->agp_topology_enabled = agp_topology_on;
	config->r100_identity = MachineAtiR100IdentityEnabled();
	if (!enabled)
		return;

	ati_repaint_ledger_enabled = MachineEnvFlag("NS_RAGE128_REPAINT_LEDGER");
	ati_packet_pixmap_owner_enabled =
	    MachineEnvFlag("NS_M18_RAGE128PS_PACKET_PIXMAP_OWNER");
	ati_packet_pixmap_owner_config_valid =
	    apertures_on && MachineAtiRage128PsIdentityEnabled() &&
	    !MachineAtiR100IdentityEnabled() &&
	    MachineEnvFlag("NS_M18_ATI_PM4_2D");
	if (ati_repaint_ledger_enabled) {
		atexit(ati_repaint_ledger_report);
		fprintf(stderr,
		        "[ATI-REPAINT] armed; decisions begin at first VNC action "
		        "(direct stores require NS_M18_TRACEDB_JIT coverage)\n");
	}
	if (ati_packet_pixmap_owner_enabled) {
		atexit(ati_packet_pixmap_owner_report);
		fprintf(stderr,
		        "[RAGE128PS-PACKET-PIXMAP] armed: exact third-cell paint "
		        "will snapshot the guest MainDevice PixMap chain (read-only)\n");
	}
	ati_access_ring_cached = MachineEnvFlag("NS_M18_ATI_ACCESS_RING");
	ati_pm4_trace_cached = MachineEnvFlag("NS_M18_ATI_PM4_TRACE");
	const bool ati_pm4_2d = MachineEnvFlag("NS_M18_ATI_PM4_2D");
	const bool ati_rage128ps_identity = MachineAtiRage128PsIdentityEnabled();
	const bool ati_r100_identity = MachineAtiR100IdentityEnabled();
	const bool ati_rage128ps_execution =
	    ati_pm4_2d && apertures_on && ati_rage128ps_identity && !ati_r100_identity;
	ati_pm4_host_route_applicable = ati_rage128ps_execution;
	bool host_backend_valid = true;
	const char *host_backend_value = getenv("NS_M18_RAGE128PS_3D_BACKEND");
	ati_pm4_host_backend = ati_rage128ps_execution
	    ? AtiPM4HostBackendParse(host_backend_value, &host_backend_valid)
	    : ATI_PM4_HOST_BACKEND_CPU;
	ati_pm4_host_compare = ati_rage128ps_execution &&
	    ati_pm4_host_backend != ATI_PM4_HOST_BACKEND_CPU &&
	    MachineEnvFlag("NS_M18_RAGE128PS_3D_COMPARE");
	const char *host_defer_value = getenv("NS_M18_RAGE128PS_3D_DEFER");
	const bool host_defer_requested = ati_rage128ps_execution &&
	    AtiPM4HostDeferredQueueEnabled(ati_pm4_host_backend, host_defer_value);
	ati_pm4_host_defer = host_defer_requested && !ati_pm4_host_compare;
	const bool host_defer_compare_requested =
	    MachineEnvFlag("NS_M18_RAGE128PS_3D_DEFER_COMPARE");
	ati_pm4_host_defer_compare =
	    ati_pm4_host_defer && host_defer_compare_requested;
	ati_pm4_host_async_census = ati_pm4_host_defer &&
	    !ati_pm4_host_defer_compare &&
	    MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC_CENSUS");
	const bool host_timing_requested =
	    MachineEnvFlag("NS_M18_RAGE128PS_3D_TIMING");
	ati_pm4_host_async = ati_pm4_host_defer &&
	    !ati_pm4_host_defer_compare &&
	    !host_timing_requested &&
	    MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC");
	ati_pm4_host_async_chain = ati_pm4_host_async &&
	    MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC_CHAIN");
	ati_pm4_host_async_compare = ati_pm4_host_async &&
	    MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC_COMPARE");
	ati_pm4_host_async_chain_census = ati_pm4_host_defer &&
	    !ati_pm4_host_defer_compare &&
	    MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC_CHAIN_CENSUS");
	if (ati_pm4_host_defer) {
		try {
			ati_pm4_host_defer_queue.reserve(ATI_PM4_HOST_DEFER_MAX);
			ati_pm4_host_async_pending.reserve(
			    ATI_PM4_HOST_DEFER_MAX * ATI_PM4_HOST_ASYNC_CHAIN_MAX);
		} catch (const std::bad_alloc &) {
			ati_pm4_host_defer = false;
			ati_pm4_host_async = false;
			ati_pm4_host_async_compare = false;
			ati_pm4_host_async_chain_census = false;
			ati_pm4_host_async_chain = false;
		} catch (const std::length_error &) {
			ati_pm4_host_defer = false;
			ati_pm4_host_async = false;
			ati_pm4_host_async_compare = false;
			ati_pm4_host_async_chain_census = false;
			ati_pm4_host_async_chain = false;
		}
	}
	if (!host_backend_valid)
		fprintf(stderr, "[ATI-HOST-3D] invalid backend '%s'; using cpu\n",
		        host_backend_value != NULL ? host_backend_value : "");
	if (ati_rage128ps_execution)
		fprintf(stderr,
		        "[ATI-HOST-3D] requested=%s platform=%s resolved=%s; "
		        "unsupported or unavailable draws fall back to cpu\n",
		        AtiPM4HostBackendName(ati_pm4_host_backend),
		        AtiPM4HostPlatformName(ati_pm4_host_backend),
		        AtiPM4HostBackendName(AtiPM4HostBackendResolve(ati_pm4_host_backend)));
	if (ati_pm4_host_compare) {
		atexit(ati_pm4_host_compare_report);
		fprintf(stderr,
		        "[ATI-HOST-3D-COMPARE] armed per_filter_limit=%llu "
		        "snapshot=full-vram oracle=cpu; CPU output remains authoritative\n",
		        (unsigned long long)ATI_PM4_HOST_COMPARE_LIMIT);
	}
	if (host_defer_requested && ati_pm4_host_compare)
		fprintf(stderr,
		        "[ATI-HOST-3D-DEFER] disabled: compare mode requires "
		        "synchronous CPU-authoritative replay\n");
	else if (host_defer_requested && !ati_pm4_host_defer)
		fprintf(stderr,
		        "[ATI-HOST-3D-DEFER] disabled: could not reserve bounded owned queue\n");
	else if (ati_pm4_host_defer) {
		atexit(ati_pm4_host_defer_report);
		if (ati_pm4_host_async_census)
			atexit(ati_pm4_host_async_census_report);
		if (ati_pm4_host_async_compare)
			atexit(ati_pm4_host_async_compare_report);
		if (ati_pm4_host_async_chain_census)
			atexit(ati_pm4_host_async_chain_census_report);
		fprintf(stderr,
		        "[ATI-HOST-3D-DEFER] armed max=%zu mode=compatible-batch "
		        "fallback=ordered-single-then-cpu compare=%u/%llu\n",
		        ATI_PM4_HOST_DEFER_MAX,
		        ati_pm4_host_defer_compare ? 1u : 0u,
		        (unsigned long long)ATI_PM4_HOST_DEFER_COMPARE_LIMIT);
	}
	if (ati_pm4_host_async_census)
		fprintf(stderr,
		        "[ATI-HOST-3D-ASYNC-CENSUS] armed observer-only "
		        "source=capacity-flush; rendering remains synchronous\n");
	if (ati_pm4_host_async)
		fprintf(stderr,
		        "[ATI-HOST-3D-ASYNC] armed max_pending=1 "
		        "max_batches=%zu chain=%u source=capacity-flush rollback=explicit-0\n",
		        ati_pm4_host_async_chain ? ATI_PM4_HOST_ASYNC_CHAIN_MAX : 1u,
		        ati_pm4_host_async_chain ? 1u : 0u);
	else if (MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC") && host_timing_requested)
		fprintf(stderr,
		        "[ATI-HOST-3D-ASYNC] disabled: phase timing requires synchronous submission\n");
	else if (MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC_CENSUS"))
		fprintf(stderr,
		        "[ATI-HOST-3D-ASYNC-CENSUS] disabled: available deferred Metal queue is not active\n");
	if (ati_pm4_host_async_compare)
		fprintf(stderr,
		        "[ATI-HOST-3D-ASYNC-COMPARE] armed limit=%llu "
		        "oracle=sync-metal snapshot=full-vram authority=async\n",
		        (unsigned long long)ATI_PM4_HOST_ASYNC_COMPARE_LIMIT);
	else if (MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC_COMPARE"))
		fprintf(stderr,
		        "[ATI-HOST-3D-ASYNC-COMPARE] disabled: asynchronous Metal queue is not active\n");
	if (MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC_CHAIN") && !ati_pm4_host_async_chain)
		fprintf(stderr,
		        "[ATI-HOST-3D-ASYNC-CHAIN] disabled: asynchronous Metal queue is not active\n");
	if (ati_pm4_host_async_chain_census)
		fprintf(stderr,
		        "[ATI-HOST-3D-ASYNC-CHAIN] armed observer-only source=handled-consecutive-capacity\n");
	else if (MachineEnvFlag("NS_M18_RAGE128PS_3D_ASYNC_CHAIN_CENSUS"))
		fprintf(stderr,
		        "[ATI-HOST-3D-ASYNC-CHAIN] disabled: deferred queue is not active\n");
	if (host_defer_compare_requested && !ati_pm4_host_defer)
		fprintf(stderr,
		        "[ATI-HOST-3D-DEFER-COMPARE] disabled: deferred queue is not active\n");

	if (MachineEnvFlag("NS_ATI_PM4_OVERRUN_MAP")) {
		const bool observed = ati_pm4_trace_cached || ati_pm4_2d;
		fprintf(stderr,
		        "[ATI-PM4-OVERRUN] %s window=[01181000,01184000) space=guest-physical\n",
		        observed ? "armed"
		                 : "NOT armed: PM4 observer unbound "
		                   "(needs NS_M18_ATI_PM4_TRACE or NS_M18_ATI_PM4_2D)");
	}
	{
		const char *general_env = getenv("NS_ATI_2D_GENERAL");
		const bool general_on = ati_rage128ps_execution &&
		    !(general_env && general_env[0] == '0' && general_env[1] == 0);
		fprintf(stderr, "[ATI-2D] generalised engine %s (NS_ATI_2D_GENERAL=0 opts out; #2660)\n",
		        general_on ? "ON" : "OFF");
	}
	{
		const char *general_upload_env = getenv("NS_M18_RAGE128PS_GENERAL_UPLOAD");
		const char *general_upload_source = "default";
		bool general_upload_on = true;
		if (general_upload_env != NULL && *general_upload_env != '\0') {
			if (strcmp(general_upload_env, "0") == 0) {
				general_upload_on = false;
				general_upload_source = "env";
			} else if (strcmp(general_upload_env, "1") == 0) {
				general_upload_source = "env";
			} else {
				general_upload_source = "default-unrecognised-env";
			}
		}
		const bool ati_general_upload = ati_rage128ps_execution && general_upload_on;
		if (ati_rage128ps_execution)
			fprintf(stderr, "[ATI-GENERAL-UPLOAD] resolved armed=%d source=%s\n",
			        ati_general_upload ? 1 : 0, general_upload_source);
		if (ati_general_upload) {
			fprintf(stderr, "[ATI-GENERAL-UPLOAD] armed: explicit-form ARGB1555 HOSTDATA of any measured-form size executes\n");
			atexit([] {
				const AtiRage128ProbeDevice &p = newworld_machine.ati_rage128_probe();
				fprintf(stderr, "[ATI-GENERAL-UPLOAD] considered=%llu admitted=%llu refused=%llu executed=%llu conserve=%d\n",
				        (unsigned long long)p.pm4_general_hostdata_considered,
				        (unsigned long long)p.pm4_general_hostdata_admitted,
				        (unsigned long long)p.pm4_general_hostdata_refused,
				        (unsigned long long)p.pm4_general_hostdata_executed,
				        (int)(p.pm4_general_hostdata_considered >=
				              p.pm4_general_hostdata_admitted + p.pm4_general_hostdata_refused));
			});
		}
	}
	{
		const bool ati_topology_expand = ati_rage128ps_execution &&
		    MachineEnvFlag("NS_M18_RAGE128PS_TOPOLOGY_EXPAND");
		if (ati_topology_expand) {
			fprintf(stderr, "[ATI-TOPOLOGY-EXPAND] armed: ring-walk list/fan/strip expanded to independent triangles\n");
			atexit([] {
				const AtiRage128ProbeDevice &p = newworld_machine.ati_rage128_probe();
				fprintf(stderr, "[ATI-TOPOLOGY-EXPAND] considered=%llu expanded=%llu refused=%llu triangles=%llu conserve=%d by_type={list:%llu,fan:%llu,strip:%llu,type2:%llu,other:%llu}\n",
				        (unsigned long long)p.pm4_3d_topology_considered,
				        (unsigned long long)p.pm4_3d_topology_expanded,
				        (unsigned long long)p.pm4_3d_topology_refused,
				        (unsigned long long)p.pm4_3d_topology_triangles,
				        (int)(p.pm4_3d_topology_considered == p.pm4_3d_topology_expanded + p.pm4_3d_topology_refused),
				        (unsigned long long)p.pm4_3d_topology_by_type[4],
				        (unsigned long long)p.pm4_3d_topology_by_type[5],
				        (unsigned long long)p.pm4_3d_topology_by_type[6],
				        (unsigned long long)p.pm4_3d_topology_by_type[7],
				        (unsigned long long)(p.pm4_3d_topology_considered -
				            p.pm4_3d_topology_by_type[4] - p.pm4_3d_topology_by_type[5] -
				            p.pm4_3d_topology_by_type[6] - p.pm4_3d_topology_by_type[7]));
			});
		}
	}
	ati_tex_cache_split_gate = ati_rage128ps_execution &&
	    MachineEnvFlag("NS_M18_RAGE128PS_TEX_CACHE_SPLIT");
	if (ati_tex_cache_split_gate) {
		fprintf(stderr, "[ATI-TEX-CACHE-SPLIT] armed: SCALE_3D_CNTL bit 9 admitted on core forms with secondary stage off\n");
		atexit([] {
			fprintf(stderr, "[ATI-TEX-CACHE-SPLIT] seen=%llu admitted=%llu declined=%llu\n",
			        (unsigned long long)ati_tex_cache_split_seen.load(),
			        (unsigned long long)ati_tex_cache_split_admitted.load(),
			        (unsigned long long)(ati_tex_cache_split_seen.load() -
			            ati_tex_cache_split_admitted.load()));
		});
	}

	ati_ppll_ref_div_cached = MachineEnvFlag("NS_M18_ATI_PPLL_REF_DIV_WRITEBACK");
	ati_vblank_status_on = MachineEnvFlag("NS_M18_ATI_VBLANK_STATUS");
	{
		const char *e = getenv("NS_M18_ATI_VBLANK_IRQ");
		ati_vblank_irq_on = e ? (*e != '\0' && strcmp(e, "0") != 0) : true;
	}
	config->split_hostdata_execution = ati_rage128ps_execution;
	config->r100_fence_timeline = MachineEnvFlag("NS_R100_FENCE_TIMELINE");
	config->ppll_ref_div_writeback = ati_ppll_ref_div_cached;
	config->vblank_status_enabled = ati_vblank_status_on;
	config->vblank_irq_enabled = ati_vblank_irq_on;
	config->pm4_defer_enabled = ati_pm4_host_defer;
	config->cursor_fn = nw_ati_cursor_edge;
	config->cursor_opaque = NULL;
	config->pm4_bind_callbacks = ati_pm4_bind_device_callbacks;
	config->pm4_bind_opaque = NULL;
	config->pm4_host_reset = ati_pm4_host_reset_cb;
	config->pm4_host_reset_opaque = NULL;
}

void ati_pm4_runtime_log_registered(bool ok, bool apertures_on, bool agp_topology_on)
{
	if (!ok || !newworld_machine.ati_enabled())
		return;
	if (apertures_on) {
		const uint32_t io_parent = agp_topology_on ? 0xF0000000u : 0xF2000000u;
		fprintf(stderr,
		        "[ATI-BAR1] PCI I/O alias registered: "
		        "0x%08x+0x%x -> BAR2+0 (UniNorth %s root)\n",
		        io_parent + PCI_ATI_DISPLAY_BAR1_BASE,
		        PCI_ATI_DISPLAY_BAR1_SIZE,
		        agp_topology_on ? "AGP" : "main");
	}
	fprintf(stderr,
	        "[ATI-BAR2] diagnostic aperture registered: "
	        "0x%08x+0x%x (BAR2/config 0x18; "
	        "MEM_CNTL-low-byte=guest-write-activated; "
	        "EXT_MEM_CNTL-dword=guest-write-activated; "
	        "MEM_SDRAM_MODE_REG=exact-guest-state; "
	        "CONFIG_CNTL-low=exact-guest-state; "
	        "CRTC_PIX_WIDTH=exact-guest-state; "
	        "DAC_CNTL=exact-guest-state; "
	        "XCLK_CNTL=guest-write-activated; "
	        "VBLANK-status/IRQ=%s/%s; "
	        "X_MPLL-lane0=guest-write-activated; "
	        "PPLL_REF_DIV-one-shot=%s; "
	        "access-ring=%s; "
	        "PM4-trace=%s; "
	        "no other generic write readback)\n",
	        ATI_RAGE128_BAR2_BASE, ATI_RAGE128_BAR2_SIZE,
	        ati_vblank_status_on ? "on" : "off",
	        ati_vblank_irq_on ? "on" : "off",
	        ati_ppll_ref_div_cached ? "on" : "off",
	        ati_access_ring_cached ? "on" : "off",
	        ati_pm4_trace_cached ? "on" : "off");
}

bool ati_pm4_runtime_vblank_timer_enabled(void)
{
	return ati_vblank_status_on || ati_vblank_irq_on;
}

void ati_pm4_runtime_shutdown(void)
{
	if (!ati_pm4_host_route_applicable)
		return;
	if (ati_pm4_host_defer)
		ati_pm4_host_defer_flush(NULL, ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT, NULL);
	if (!AtiPM4HostReset(ati_pm4_host_backend)) {
		fprintf(stderr,
		        "[ATI-HOST-3D] FATAL: pending host work crossed shutdown\n");
		abort();
	}
	AtiPM4HostShutdown();
}
