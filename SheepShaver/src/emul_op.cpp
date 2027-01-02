/*
 *  emul_op.cpp - 68k opcodes for ROM patches
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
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

#include <atomic>
#include <fenv.h>
#include <mutex>
#include <stdio.h>
#include <string.h>	// E2E harness frontmost-app change tracking (strcmp/strncpy)
#include <vector>

#include "sysdeps.h"
#include "ns_lodr_value_journal.h"
#include "main.h"
#include "version.h"
#include "prefs.h"
#include "cpu_emulation.h"
#include "xlowmem.h"
#include "xpram.h"
#include "timer.h"
#include "adb.h"
#include "adb_keycodes.h"	// #2502: modifier codes named by [POWER-RECEIPT]
#include "sony.h"
#include "disk.h"
#include "cdrom.h"
#include "scsi.h"
#include "video.h"
#include "audio.h"
#include "ether.h"
#include "serial.h"
#include "clip.h"
#include "scrap_import_stub_bytes.hpp"	// #3741: OP_GET_SCRAP step protocol
#include "extfs.h"
#include "macos_util.h"
#include "rom_patches.h"
#include "rsrc_patches.h"
#include "name_registry.h"
#include "user_strings.h"
#include "emul_op.h"
/* B-prime XLATE (ppc-execute.cpp / guest_data_mmu_live.cpp); weak so standalone
 * builds without the CPU core link (OP_FIX_BOOTSTACK below then keeps the legacy path). */
extern "C" volatile uint32_t ns_xlate_armed __attribute__((weak));
#include "pseudo_kernel.h"
#include "thunks.h"
#include "opengl_spike.h"
#include "ui_introspect.h"
#include "process_census_guest.h"
#include "machine_profile.h"	// NewWorld gate for the classic driver-install (Operation NewSheep #42)
#include "ns_boot_phase.h"	// #536: gated host-monotonic semantic timeline
#include "disk_repair.h"
#include "vm_shadow_map.h"
#include "cpu_pace.h"
#include "classic_watch.h"
#include "ns_detlog.h"	// #1953: NS_DETLOG Microseconds record (default off)
#include "guest_clock.h"	// #1981 round 2: [GCLK] when=SYSV|READY milestone receipt
#include "ns_shutdown_dialog_ready.h"
#include "hle_guest_guard.h"	// #1967: resolve-or-refuse for guest pointers read below
#include <sys/resource.h>	// #2871 [READY-CPU] getrusage (ported from #2851 PK-12)
#include "ns_exit_dumps.h"	// #2502: unacknowledged-request receipt at exit
#include "ns_icount.h"	// #1951: [ICOUNT] when=READY receipt (no-op unless NS_ICOUNT_EXACT is armed)
#include "ns_contract_tripwire.h"	// #2927 WP2: [CONTRACT] table at READY
#include "ns_wp3_phase.h"
#include "ns_wp3_line_witness.h"
#include "wp4_ext_trial.h"
#include "ns_wp3_bridge.h"
#include "ns_cpu_model.h"
#include "extfs_unit62_state.h"	// #3737: idle-time ExtFS admission (unit-tested)
#include "unclassic_bridge.h"
#include "mmio_bus.h"
#include "newworld_bus_wiring.h"	// newworld_wake_guest
#if defined(__APPLE__)
#include "station_disk.h"
extern uint64_t ns_station_ata_capacity(bool *);
#ifdef USE_SDL_VIDEO
#include "utils_macosx.h"
#endif
#endif
#include "guest_settings_bridge.h"	// Issue #35: in-guest SheepStation Settings bridge
#include "guest_agent_bridge.h"	// Issue #159: cooperative Guest Agent bridge over 0xfe67
#include "host_service.h"	// Shared BootEpoch and OP_DEBUG_STR (0xfe67) host service registry
#include "hybrid_bridge.h"	// Frozen 1.0 opt-in Hybrid Applications discovery and 0xfe67 bridge
#include "webview_bridge.h"	// SHEEP-WEBVIEW v1.0 opt-in Host Web Service 0xfe67 bridge
#ifdef __APPLE__
#include <cstdlib>
#include "hybrid_broker.h"	// Frozen 1.0 macOS sandboxed HybridBroker backend
#include "webview_broker.h"	// SHEEP-WEBVIEW v1.0 macOS WKWebView helper broker
#endif
#include "newworld_ram_capacity.h"	// SheepShaverParseRamSizePref()
#include "ns_diagnostics_gate.h"
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
#include "testbench_bridge.h"	// In-guest [SHEEPSTATION-TESTBENCH] verdict channel
#endif
#if !defined(_WIN32)
extern bool ns_usb_pointer_guest_poll(uint32_t *out_active, int32_t *out_x, int32_t *out_y)
	__attribute__((weak));
#endif

#define DEBUG 0
#include "debug.h"

/* #681: shared instrument clock origin (ppc-cpu.cpp). */
extern "C" double ns_m18_uptime_s(void);
/* [READY-WALL] clock (#2851 PK-6, extracted for every profile). [READY]'s seconds
 * are guest Ticks/60, which equal wall time only when the guest tick runs at
 * 60 Hz; a research profile measured Ticks at ~97 Hz, so READY read ~1.6x fast
 * and a ticks-based A/B would have scored a clock error as a speedup. This is
 * CLOCK_MONOTONIC seconds since this file's static initialisation (process start,
 * before main). ns_m18_uptime_s() cannot serve: its epoch is the first instrument
 * sample, and it read 0.0 at [READY] on the product. What it does NOT measure:
 * launcher/exec time before the process existed, or anything about the guest. */
static double ns_ready_wall_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}
static const double ns_ready_wall_t0 = ns_ready_wall_now();
static double ns_ready_wall_s(void) { return ns_ready_wall_now() - ns_ready_wall_t0; }

extern bool tick_inhibit;

/* #2871 (ported from #2851 PK-12, khawkins98/classic-pk12 5342554b0/232ff6b32, without its
 * research-pk [PK-K] half, restored for newclassic by PkReadyWork): NS_READY_CPU=1 (default off, read-only) prints [READY-CPU] at
 * [READY] -- the emulator process's own user+sys CPU seconds (getrusage RUSAGE_SELF, every
 * thread) -- and asks the JIT dispatch loop for [READY-WORK] (block/compile counters) within
 * 4096 blocks.  WHY (technical): wall-clock READY on a shared host mostly measures other
 * tenants' load; CPU seconds and work counters are what the #2871 coherent/routed ABBA
 * compares.  WHY (plain): time how much work the emulator did, not how busy the Mac was.
 * NOT established: CPU time still rises somewhat with host contention (cache/SMT effects,
 * spin-waits that burn CPU while starved), so it is more robust than wall time, not
 * load-free; an interpreter-only run prints no [READY-WORK]. */
extern "C" volatile int g_ready_work_pending __attribute__((weak));   /* ppc-cpu.cpp */
#ifdef __APPLE__
#include <libproc.h>
#include <unistd.h>
#endif
extern "C" void SheepExcStats(uint64_t out[7]);
/* [READY-INSN] (#2927 WP5; same NS_READY_CPU=1 gate): host instructions retired and
 * cycles by the whole emulator process at [READY], plus the delivered-exception
 * counters.  Why: work, not host time, is the acceptance measure for performance
 * changes (docs/HOW-WE-WORK.md, "Measure work, not host time"); instructions retired
 * stayed within 0.7% across two boots of one build whose CPU-seconds differed by 59%.
 * NOT established: it counts every thread (CPU, video, audio, timers), P and E
 * cores alike, so a change in a helper thread's work moves it too; macOS only
 * (proc_pid_rusage), elsewhere the line says unread. exc= is delivered_dec /
 * deferred_ee / deferred_depth / deferred_native / delivered_sc / delivered_program /
 * delivered_ext, as on the heartbeat. */
static void ns_ready_insn_receipt(void)
{
	uint64_t exc[7] = {0};
	SheepExcStats(exc);
#ifdef __APPLE__
	struct rusage_info_v4 ri;
	memset(&ri, 0, sizeof ri);
	const int rc = proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ri);
	if (rc == 0)
		fprintf(stderr, "[READY-INSN] instructions=%llu cycles=%llu",
		        (unsigned long long)ri.ri_instructions, (unsigned long long)ri.ri_cycles);
	else
		fprintf(stderr, "[READY-INSN] instructions=unread (proc_pid_rusage rc=%d)", rc);
#else
	fprintf(stderr, "[READY-INSN] instructions=unread (not macOS)");
#endif
	fprintf(stderr, " exc=%llu/%llu/%llu/%llu/%llu/%llu/%llu\n",
	        (unsigned long long)exc[0], (unsigned long long)exc[1], (unsigned long long)exc[2],
	        (unsigned long long)exc[3], (unsigned long long)exc[4], (unsigned long long)exc[5],
	        (unsigned long long)exc[6]);
}
extern "C" void ns_illegal_opcode_ready(void) __attribute__((weak));   /* ppc-execute.cpp, #2927 */
extern "C" void ppc_jit_aarch64_startup_optimization_report(const char *when) __attribute__((weak));
/* #3258: host-irq latch counters at READY. Weak, like the hook above: builds
 * without the PowerPC glue (ROM harness, other engines) simply skip the line. */
extern "C" int SheepExcHostIrqFormatStats(char *buf, int len) __attribute__((weak));
extern "C" void NSSetFatalExitCode(int code) __attribute__((weak));
#if !defined(_WIN32)
/* Defined in src/Unix/rpc_server.cpp; weak so non-Unix or standalone builds
 * without the RPC server link cleanly and treat an absent subscriber as false. */
bool ns_rpc_emit_guest_menu_action(const char *action) __attribute__((weak));
bool ns_rpc_has_event_subscriber(void) __attribute__((weak));
bool ns_rpc_emit_guest_settings_action(const char *kind, const char *target, int value_tristate, const char *value_str) __attribute__((weak));
void ns_rpc_emit_guest_ready(uint32_t ticks) __attribute__((weak));
void ns_rpc_set_guest_ready(bool ready) __attribute__((weak));
#endif

static int ns_guest_settings_emit_trampoline(const char *kind, const char *target, int value_tristate, const char *value_str) {
#if !defined(_WIN32)
	return (ns_rpc_emit_guest_settings_action &&
	        ns_rpc_emit_guest_settings_action(kind, target, value_tristate, value_str)) ? 1 : 0;
#else
	(void)kind;
	(void)target;
	(void)value_tristate;
	(void)value_str;
	return 0;
#endif
}

static NsGuestSettingsFallback ns_build_guest_settings_fallback(void) {
	NsGuestSettingsFallback fb = {0u, 0u, 0u};
	const char *ether = PrefsFindString("ether");
	const bool nonet = PrefsFindBool("nonet");
	uint32_t net_mode = NS_GS_NET_OFF;
	if (!nonet && ether && ether[0] != '\0') {
		if (strcmp(ether, "slirp") == 0)
			net_mode = NS_GS_NET_SLIRP;
		else if (strcmp(ether, "vde") == 0 || strncmp(ether, "vde:", 4) == 0)
			net_mode = NS_GS_NET_VDE;
		else
			net_mode = NS_GS_NET_OTHER;
	}
	if (ss_extfs_has_roots())
		fb.d0_flags |= NS_GS_FLAG_SHARED_FOLDER_CONFIGURED;
	if (!PrefsFindBool("noclipboard"))
		fb.d0_flags |= NS_GS_FLAG_CLIPBOARD_ENABLED;
	if (PrefsFindBool("dynamic_resize"))
		fb.d0_flags |= NS_GS_FLAG_DYNAMIC_RESIZE_ENABLED;
	const char *printer = PrefsFindString("printer");
	const bool printer_off = printer && (
		strcasecmp(printer, "off") == 0 ||
		strcasecmp(printer, "false") == 0 ||
		strcmp(printer, "0") == 0 ||
		strcasecmp(printer, "no") == 0);
	if (net_mode == NS_GS_NET_SLIRP && !printer_off)
		fb.d0_flags |= NS_GS_FLAG_PRINTER_EFFECTIVE;
#ifdef ENABLE_SHEEPSSL
	const char *sheepssl = PrefsFindString("sheepssl");
	if (net_mode == NS_GS_NET_SLIRP && (!sheepssl || strcasecmp(sheepssl, "off") != 0))
		fb.d0_flags |= NS_GS_FLAG_SHEEPSSL_EFFECTIVE;
#endif

	uint32_t vm_policy = NS_GS_VM_AUTO;
	const char *vm_off = getenv("NS_M18_GUEST_VM_OFF");
	if (vm_off && strcmp(vm_off, "1") == 0)
		vm_policy = NS_GS_VM_OFF;
	else if (vm_off && strcmp(vm_off, "0") == 0)
		vm_policy = NS_GS_VM_ON;

	uint32_t eth_adapter = NS_GS_ETH_GMAC;
	const char *adapter = PrefsFindString("ethernet_adapter");
	if (adapter && strcmp(adapter, "host-call") == 0)
		eth_adapter = NS_GS_ETH_HOST_CALL;

	int32_t scale_pct = PrefsFindInt32("mousegrabscale");
	if (scale_pct < 25 || scale_pct > 400)
		scale_pct = 150;
	const uint32_t scale5 = (uint32_t)((scale_pct + 2) / 5);
	uint32_t ram_mib = (uint32_t)(SheepShaverParseRamSizePref(PrefsFindInt32("ramsize")) >> 20);
	if (ram_mib > 2048u)
		ram_mib = 2048u;
	uint32_t running_mib = (uint32_t)(RAMSize >> 20);
	if (running_mib == 0u)
		running_mib = ram_mib;
	if (running_mib > 2048u)
		running_mib = 2048u;

	fb.d1_details = net_mode | (vm_policy << 2) | (eth_adapter << 6) |
	                (scale5 << 8) | (ram_mib << 16);
	fb.running_ram_mb = running_mib;
	return fb;
}
static void ns_ready_cpu_receipt(void)
{
	const char *e = getenv("NS_READY_CPU");
	if (!e || strcmp(e, "1") != 0)
		return;
	struct rusage ru;
	if (getrusage(RUSAGE_SELF, &ru) != 0) {
		fprintf(stderr, "[READY-CPU] cpu_s=unread (getrusage failed)\n");
		return;
	}
	const double u = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6;
	const double sy = ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;
	fprintf(stderr, "[READY-CPU] cpu_s=%.2f user_s=%.2f sys_s=%.2f wall_s=%.1f nvcsw=%ld nivcsw=%ld\n",
	        u + sy, u, sy, ns_ready_wall_s(), ru.ru_nvcsw, ru.ru_nivcsw);
	ns_ready_insn_receipt();
	PkReadyWork();		/* newclassic only: [PK-HB] ready + [PK-K] PK work counters */
	if (&g_ready_work_pending != NULL)
		g_ready_work_pending = 1;	/* JIT loop prints [READY-WORK] within 4096 blocks */
	fflush(stderr);
}

// Stub-pressure trace (NS_STUB_TRACE): flip boot→steady at first guest idle. Defined in
// ppc-execute.cpp; no-op unless the probe is enabled. See MMU-NANOKERNEL-MP-PLAN.md.
extern "C" void ns_stub_trace_steady(void);
extern "C" void ns_m18_memsize_legacy_idle_rebase(void);
extern "C" bool ns_m18_memsize_legacy_c5_restore(void);
extern "C" void ns_m18_guest_memory_accounting_reset(void);

static uint32 ns_nw_vm_range_adapter_continuation;
static bool ns_nw_vm_range_adapter_ready;
static uint32 ns_nw_vm_provider_page_continuation;

extern "C" void ns_nw_vm_range_adapter_arm(uint32 continuation)
{
	ns_nw_vm_range_adapter_continuation = continuation;
	ns_nw_vm_range_adapter_ready = false;
}

extern "C" bool ns_nw_vm_range_adapter_restore_once(void)
{
	if (!ns_nw_vm_range_adapter_ready)
		ns_nw_vm_range_adapter_ready = ns_m18_memsize_legacy_c5_restore();
	return ns_nw_vm_range_adapter_ready;
}

extern "C" bool ns_nw_vm_range_adapter_consume(uint32 pc)
{
	/* This is a shared typed helper, not a one-shot load seam: all fourteen
	 * callers pass through the same authenticated resource word.
	 *
	 * WHY the `!= 0` term (added 2026-09-03, #1151 loose-ends lane — defence in
	 * depth, NOT a bug fix): the arming site in rsrc_patches.cpp is guarded
	 * `range_adapters == 1 && RAMBase != 0`, and `static_assert(
	 * guest_main_ram_base(true) == 0)` in main_unix.cpp makes `RAMBase != 0`
	 * unreachable on the NewWorld profile — so on every NewWorld boot this
	 * adapter is UNARMED and the continuation stays 0 (`[RSRC-PATCH] ptch 420 VM
	 * range adapter … armed=0`, measured 3/3 in
	 * docs/newworld-boot/I1151-1EF4-WRITE-ORDERING.md §4). Without this term an
	 * OP_FIX_MEMTOP arriving with `gpr(24) == 0` would match the unarmed
	 * sentinel, enter the range branch in sheepshaver_cpu::execute_emul_op(),
	 * call ns_m18_memsize_legacy_c5_restore() and perform a stack push the guest
	 * never authored. OP_FIX_MEMTOP *is* live on NewWorld (the provider-page seam
	 * installs it), so the op is reachable even though this site is not.
	 *
	 * ⚠ REACHABILITY WAS NEVER DEMONSTRATED. gpr(24) is the DR's 68k PC at the
	 * EmulOp site and is not plausibly 0 there, and no run has ever shown this
	 * branch firing unarmed. This is a latent-robustness narrowing; it must not
	 * be cited as a fixed defect.
	 *
	 * It is a STRICT NARROWING: on any armed configuration the continuation is
	 * non-zero by construction, so behaviour there is bit-identical. It restores
	 * symmetry with ns_nw_vm_provider_page_consume() below, which has carried the
	 * guard from the start. Alternatives considered: (a) leave it — rejected, the
	 * asymmetry is a trap for the next reader and the fix costs one `&&`;
	 * (b) assert on the unarmed match instead — rejected, aborting on an
	 * undemonstrated path is strictly worse than not matching. Gate:
	 * tools/test_nw_vm_range_adapter.py (`make -C SheepShaver
	 * test-nw-vm-range-adapter`) asserts both consumers carry the term. */
	return MachineProfileIsNewWorld() &&
	       ns_nw_vm_range_adapter_continuation != 0 &&
	       pc == ns_nw_vm_range_adapter_continuation;
}

extern "C" void ns_nw_vm_provider_page_arm(uint32 continuation)
{
	ns_nw_vm_provider_page_continuation = continuation;
}

extern "C" void ns_nw_vm_provider_page_install_reset(void);

extern "C" bool ns_nw_vm_provider_page_consume(uint32 pc)
{
	return MachineProfileIsNewWorld() &&
	       ns_nw_vm_provider_page_continuation != 0 &&
	       pc == ns_nw_vm_provider_page_continuation;
}

// #3360: Per-generation idle-hook latches promoted to file scope so EmulOpResetGuestServices()
// resets them across same-PID Restart. Without resetting g_newworld_extfs_state, Gen-2 never
// calls InstallExtFS() after ns_newworld_reset_machine() clears guest RAM and shared folders
// disappear after Restart; without resetting g_force_altivec_done, forced 'ppcf' Gestalt
// registration would not re-run on Gen-2.
enum ExtfsIdleState {
	EXTFS_IDLE_DISABLED,
	EXTFS_IDLE_ARMED,
	EXTFS_IDLE_INSTALLING,
	EXTFS_IDLE_MOUNTED,
	EXTFS_IDLE_FAILED
};
static int g_newworld_extfs_state = EXTFS_IDLE_DISABLED;
static bool g_force_altivec_done = false;
static bool g_hybrid_gestalt_done = false;

extern "C" uint32 ns_sheepmem_data_base __attribute__((weak));
extern "C" uint32 ns_sheepmem_data_size __attribute__((weak));

static bool uc3_is_mmio(uint32_t addr)
{
#if EMULATED_PPC
	return vm_is_mmio(addr);
#else
	(void)addr;
	return false;
#endif
}

static bool uc3_mmio_intersects(uint32_t addr, uint32_t len)
{
	if (len == 0)
		return false;
	if (mmio_bus_active &&
	    (MMIOBusSpanIntersects(addr, len) || MMIOApertureSpanInRange(addr, len)))
		return true;
	return uc3_is_mmio(addr) || uc3_is_mmio(addr + len - 1u);
}

static uint32_t uc3_ram_base(void) { return (uint32_t)RAMBase; }
static uint32_t uc3_ram_size(void) { return (uint32_t)RAMSize; }
static uintptr_t uc3_ram_host_base(void) { return (uintptr_t)RAMBaseHost; }
static uint32_t uc3_rom_base(void) { return ROMBase; }
static uint32_t uc3_sheepmem_base(void) { return &ns_sheepmem_data_base ? ns_sheepmem_data_base : 0u; }
static uint32_t uc3_sheepmem_size(void) { return &ns_sheepmem_data_size ? ns_sheepmem_data_size : 0u; }
static uint32_t uc3_kernel_data_addr(void) { return KernelDataAddr; }

static Uc3GuestMemOps uc3_make_mem_ops(void)
{
	Uc3GuestMemOps ops{};
	ops.access_ex = vm_guest_buffer_host_access_ex;
	ops.is_mmio = uc3_is_mmio;
	ops.mmio_intersects = uc3_mmio_intersects;
	ops.ram_base = uc3_ram_base;
	ops.ram_size = uc3_ram_size;
	ops.ram_host_base = uc3_ram_host_base;
	ops.rom_base = uc3_rom_base;
	ops.rom_size = ROM_AREA_SIZE;
	ops.sheepmem_base = uc3_sheepmem_base;
	ops.sheepmem_size = uc3_sheepmem_size;
	ops.kernel_data_addr = uc3_kernel_data_addr;
	ops.kernel_data_base = (uint32_t)KERNEL_DATA_BASE;
	ops.kernel_data2_base = (uint32_t)KERNEL_DATA2_BASE;
	ops.kernel_area_size = KERNEL_AREA_SIZE;
	ops.access_read = VMGB_ACCESS_READ;
	ops.access_write = VMGB_ACCESS_WRITE;
	ops.reason_served_host_region = VMGB_SERVED_HOST_REGION;
	ops.reason_served_translated = VMGB_SERVED_TRANSLATED;
	ops.reason_served_flat_no_mmu = VMGB_SERVED_FLAT_NO_MMU;
	return ops;
}

static UnclassicBridge unclassic;

bool ns_unclassic_snapshot_blocked(void)
{
	// External supervisor state cannot travel with guest RAM. Check both
	// launch paths even before the first wrapper connects.
	const char *dir = getenv("NS_UNCLASSIC_DIR");
	const char *pair = getenv("NS_UNCLASSIC_PAIR");
	return (dir && *dir) || (pair && *pair) || unclassic.active_sessions() != 0;
}

static bool uc3_mem_ops_wired = false;
#if defined(__APPLE__)
static station_disk::Service station_service;
#endif

#if defined(EMULATED_PPC) && EMULATED_PPC
extern bool PagedMmuEnabled(void) __attribute__((weak));
#endif

static void ns_guest_agent_sync_config_once(void)
{
	static std::once_flag once;
	std::call_once(once, []() {
		ns_guest_agent_configure(MachineGuestAgentArmed(), MachineGuestAgentNonce());
	});
}

static bool ga_is_mmio(uint32_t addr, uint32_t len, void *)
{
	return uc3_mmio_intersects(addr, len);
}

static bool ga_is_logical_mapped(uint32_t, uint32_t, void *)
{
	/* Authoritative non-faulting VM translation/residency runs inside resolve_span(). */
	return true;
}

static uint8_t *ga_resolve_span(uint32_t addr, uint32_t len, int access, void *)
{
	return ns_hle_guest_span_access(NS_HLE_SITE_GUEST_AGENT_BUF, addr, len, access);
}

static void ensure_host_services_registered(void);

extern "C" void EmulOpResetGuestServices(void)
{
	unclassic.set_mem_ops(uc3_make_mem_ops());
	uc3_mem_ops_wired = true;
	unclassic.reset();
	g_hybrid_gestalt_done = false;
	ensure_host_services_registered();
	ns_host_services().reset_on_guest_restart();
	ns_guest_agent_sync_config_once();
	ns_guest_agent_reset_guest_session();
#if defined(__APPLE__)
	// Same-process restarts must drop unfinished rows before the host sees stderr.
	station_service.reset();
#endif
 NsVMHybridInstallReset();
	ns_nw_vm_range_adapter_continuation = 0;
	ns_nw_vm_range_adapter_ready = false;
	ns_nw_vm_provider_page_continuation = 0;
	ns_nw_vm_provider_page_install_reset();
	ns_m18_guest_memory_accounting_reset();
	g_newworld_extfs_state = EXTFS_IDLE_DISABLED;
	g_force_altivec_done = false;
	ns_extfs_disk_unit62_reset();
	ns_disk_volume_mount_reset();
	CDROMRemount(); // for System 7.x
	TimerReset();
	ns_m18_disk_newworld_mount_reset();
	MacOSUtilReset();
	EtherResetCachedAllocation();
	ether_reset();
	AudioReset();
	ns_soundin_newworld_install_reset();
}

// CopyBits HLE go/no-go probe (NS_COPYBITS_TRACE): resolve _CopyBits (trap 0xA8EC) once the System is
// up, and report its address so a NS_JIT_PROFILE run can read CopyBits's execution count straight from
// the JIT's per-block (PC-keyed) profiler — NO guest patching, zero crash surface. (An earlier
// come-from heap-stub that counted via an EMUL_OP crashed the guest on the first CopyBits call from the
// ADB cursor-draw path — the EMUL_OP mis-resumed in nested execute_68k, jmp(a0) → garbage PC; abandoned.
// COMPATIBILITY-PAYOFF memo #1.) To get the frequency: run with `NS_COPYBITS_TRACE=1 NS_JIT_PROFILE=/p`,
// note the logged CopyBits PC, then grep the profile's hot-block table for that PC. Phase 2 (rect sizes)
// will need real interception — do it the safe ROM-patch way, not a heap come-from. Env-gated; default off.
static bool e2e_read_bytes(uint32 addr, void *out, uint32 len);
static bool e2e_read_word(uint32 addr, uint32 len, uint32 *out);
static bool e2e_read_field(uint32 base, uint32 offset, uint32 len, uint32 *out);

static void copybits_probe_install(void)
{
#if defined(NS_ENABLE_DIAGNOSTICS) && !NS_ENABLE_DIAGNOSTICS
	return;
#else
	static bool g_copybits_resolved = false;
	const char *e = getenv("NS_COPYBITS_TRACE");
	if (g_copybits_resolved || !(e && *e && e[0] != '0'))
		return;
	g_copybits_resolved = true;
	M68kRegisters r = {};
	r.d[0] = 0xA8EC;                 // _CopyBits
	Execute68kTrap(0xa146, &r);      // GetToolboxTrapAddress -> a0
	uint32 addr = r.a[0];
	// On a PPC Mac, CopyBits is PowerPC code reached via Mixed Mode: the trap address is a
	// RoutineDescriptor (magic 0xAAFE), not the PPC code the JIT runs. Follow RD -> first
	// RoutineRecord.procDescriptor (@+0x18) -> PPC TVector -> [codeAddr, tocAddr]. Read-only.
	uint32 ppc_entry = 0;
	uint32 magic = 0, pd = 0;
	if (addr && guest_ptr_ok(addr) && e2e_read_word(addr, 2, &magic) && magic == 0xAAFEu &&
	    e2e_read_field(addr, 0x18, 4, &pd) && pd && guest_ptr_ok(pd)) {
		(void)e2e_read_word(pd, 4, &ppc_entry);  // TVector[0] = code address
	}
	fprintf(stderr, "[COPYBITS] _CopyBits trap 0xA8EC -> descriptor %08x%s. "
	        "Use NS_JIT_PROFILE_PC=<the PPC entry> for the call count (Finder barely blits — use a graphics app).\n",
	        (unsigned)addr,
	        ppc_entry ? "" : " (not a RoutineDescriptor / no PPC TVector found)");
	if (ppc_entry)
		fprintf(stderr, "[COPYBITS] PPC code entry (the JIT block PC to profile): %08x\n", (unsigned)ppc_entry);
#endif
}

// ---------------------------------------------------------------------------
// S40 (#48) ROUTE 1 — NameRegistry-create SMOKE TEST (NS_M18_NR_CREATE_SMOKE,
// default-off, HEAVY/NewWorld-only). Build step 0: prove the residual of
// docs/archive/2026-07/superpowers/plans/2026-06-23-s40-route1-create-task0.md — a nested
// Execute68k of the $ABE9 create selector (sel 0x04 RegistryCStrEntryCreate)
// RETURNS (does NOT hang like InstallDrivers/NameRegistry/MakeExecutable) and
// authors a visible NameRegistry node.
//
// WHY HERE: execute_68k (sheepshaver_glue.cpp:2176) is valid ONLY from
// MODE_EMUL_OP. OP_NAME_REGISTRY and the classic-install nested-Execute68k
// paths are SKIPPED on NewWorld, but the OP_INSTALL_DRIVERS EMUL_OP handler
// (our caller) STILL FIRES — a live, sanctioned MODE_EMUL_OP context at the
// driver-install phase. We issue ONE $ABE9 create there, in the SAME
// re-entrancy regime as the prior hangs (apples-to-apples). FindLibSymbol-free:
// the proc issues `dc.w $abe9` directly (the A-trap self-resolves through the
// live [$2054] NameRegistryLib dispatch table), NOT CallMacOS/FindLibSymbol
// (the S37 hang). Mirrors the proven sel 0x10 call-site convention at ROM
// 0x5005697a: args pushed right-to-left, `moveq #sel,d0`, `dc.w $abe9`,
// `move.w d0,d_result`. For sel 0x04 RegistryCStrEntryCreate the 3-arg shape is
// (RegEntryID* parent, char* nameCStr, RegEntryID* outEntry); the paravirtual
// DoPatchNameRegistry proves (0, "Devices:device-tree", &out) is the real
// contract (name_registry.cpp:92). One-shot, gated, default-off.
//
// POSITIVE CONTROL (NS_M18_NR_SMOKE_SEL): the create-only result conflates three
// variables — (a) the create selector, (b) the #42-poisoned OP_INSTALL_DRIVERS
// context, (c) host-nested-Execute68k-in-general. To disentangle, this helper can
// issue ANY selector from the SAME host path, controlled by NS_M18_NR_SMOKE_SEL
// (hex). Two modes:
//   - sel 0x00 RegistryEntryIDInit: 1-arg (RegEntryID*), side-effect-free, and
//     the loader PROVES it returns in-stream this boot. The instrument positive
//     control: if THIS prints RETURNED, the logger works and "no RETURNED for
//     create" is a real non-return; if even THIS hangs, host-nested-Execute68k
//     from this context hangs REGARDLESS of selector (= regime/context-level).
//   - sel 0x04 RegistryCStrEntryCreate: 3-arg (parent, name, &out) — the test.
// Default (env unset/empty) = sel 0x04 (the original create test).
static void ns_m18_nr_create_smoke(void)
{
	const char *e = getenv("NS_M18_NR_CREATE_SMOKE");
	if (!(e && *e && *e != '0') || !MachineProfileIsNewWorld())
		return;
	static bool done = false;
	if (done) return;
	done = true;

	const char *selenv = getenv("NS_M18_NR_SMOKE_SEL");
	unsigned sel = (selenv && *selenv) ? (unsigned)strtoul(selenv, NULL, 16) : 0x04;

	// Scratch args (guest-visible). out/entry = RegEntryID (8 bytes; zeroed).
	SheepString name("Devices:device-tree-smoke");
	SheepArray<8> out_entry;          // RegEntryID
	WriteMacInt32(out_entry.addr(),     0);
	WriteMacInt32(out_entry.addr() + 4, 0);

	uint32 proc = 0;
	const char *desc = "?";
	M68kRegisters r = {};

	if (sel == 0xff) {
		// INSTRUMENT CONTROL — bare `rts`, no $abe9 at all. Proves the logger +
		// the host Execute68k round-trip work for a no-op proc (RETURNED MUST
		// fire). If even THIS hangs, host-nested-Execute68k-from-this-context is
		// the wall for ANY proc (not the $abe9 trap). If this RETURNS but sel
		// 0x00/0x04 hang, the wall is specifically the $abe9 A-trap under this
		// context (still selector-independent across NR selectors).
		static const uint8 nop_template[] = {
			M68K_RTS >> 8, M68K_RTS & 0xff   // rts
		};
		BUILD_SHEEPSHAVER_PROCEDURE(nop);
		proc = nop;
		desc = "BARE rts, no $abe9 (INSTRUMENT CONTROL — RETURNED must fire)";
	} else if (sel == 0x00) {
		// POSITIVE CONTROL — RegistryEntryIDInit(RegEntryID*): 1-arg, no alloc.
		//   move.l #&entry,-(a7)  ; the RegEntryID to init (rightmost=only arg)
		//   moveq  #0,d0          ; selector RegistryEntryIDInit
		//   dc.w   $abe9
		//   move.w d0,d1          ; OSErr -> d1
		//   lea    4(a7),a7       ; clean 1 arg
		//   rts
		static const uint8 ctl_template[] = {
			0x2f, 0x3c, 0, 0, 0, 0,   // [2..5]  move.l #&out_entry,-(a7)
			0x70, 0x00,               //         moveq  #0,d0
			0xab, 0xe9,               //         dc.w   $abe9
			0x32, 0x00,               //         move.w d0,d1
			0x4f, 0xef, 0x00, 0x04,   //         lea    4(a7),a7
			M68K_RTS >> 8, M68K_RTS & 0xff
		};
		BUILD_SHEEPSHAVER_PROCEDURE(ctl);
		WriteMacInt32(ctl + 2, out_entry.addr());
		proc = ctl;
		desc = "sel 0x00 RegistryEntryIDInit (POSITIVE CONTROL, loader-proven returning)";
	} else {
		// TEST — RegistryCStrEntryCreate(parent=0, name, &out): 3-arg (default).
		//   move.l #&out,-(a7)   ; outEntry  (pushed 1st = rightmost arg)
		//   move.l #&name,-(a7)  ; nameCStr
		//   clr.l  -(a7)         ; parent = 0 (root)
		//   moveq  #4,d0         ; selector RegistryCStrEntryCreate
		//   dc.w   $abe9
		//   move.w d0,d1         ; OSErr -> d1
		//   lea    12(a7),a7     ; clean 3 args
		//   rts
		static const uint8 proc_built_template[] = {
			0x2f, 0x3c, 0, 0, 0, 0,   // [2..5]  move.l #&out_entry,-(a7)
			0x2f, 0x3c, 0, 0, 0, 0,   // [8..11] move.l #&name,-(a7)
			0x42, 0xa7,               //         clr.l  -(a7)
			0x70, 0x04,               //         moveq  #4,d0
			0xab, 0xe9,               //         dc.w   $abe9
			0x32, 0x00,               //         move.w d0,d1
			0x4f, 0xef, 0x00, 0x0c,   //         lea    12(a7),a7
			M68K_RTS >> 8, M68K_RTS & 0xff
		};
		BUILD_SHEEPSHAVER_PROCEDURE(proc_built);
		WriteMacInt32(proc_built + 2, out_entry.addr());
		WriteMacInt32(proc_built + 8, name.addr());
		proc = proc_built;
		desc = "sel 0x04 RegistryCStrEntryCreate (TEST)";
	}

	fprintf(stderr, "[S40-SMOKE] issuing $abe9 %s via nested Execute68k proc=%08x "
	        "... (if no RETURNED line follows, it HUNG)\n", desc, (unsigned)proc);

	Execute68k(proc, &r);

	// If we reach here, the nested Execute68k RETURNED.
	uint32 oserr = r.d[1] & 0xffff;
	uint32 eid_hi = ReadMacInt32(out_entry.addr());
	uint32 eid_lo = ReadMacInt32(out_entry.addr() + 4);
	fprintf(stderr, "[S40-SMOKE] RETURNED sel=0x%02x osErr=0x%04x (d0=%08x) "
	        "entry=%08x:%08x  => nested Execute68k from OP_INSTALL_DRIVERS RETURNED\n",
	        sel, (unsigned)oserr, (unsigned)r.d[0], (unsigned)eid_hi, (unsigned)eid_lo);
}

void PlayStartupSound();

// TVector of MakeExecutable
static uint32 MakeExecutableTvec;


// E2E harness boot-ready signal. Emit ONE line the first time the guest reaches
// Process-Manager idle (OP_IDLE_TIME = SynchIdleTime patch), enriched with frontmost-app + modal
// state so an automated harness can tell "idle at the Finder desktop" from "idle blocked on a
// modal dialog" (disk-repair prompt etc.). The two heuristic alternatives (heartbeat block-rate
// collapse / compiled-block plateau) cannot make that distinction; this idle hook can, because it
// can read guest state. See docs/archive/2026-06/superpowers/specs/2026-06-04-e2e-vnc-harness-design.md §11.
//
// Technique: reading classic Mac OS low-memory globals to inspect the running system from the
// host. Source: Inside Macintosh (Operating System Utilities / Toolbox) — CurApName ($0910, the
// frontmost app name as a Str31), WindowList ($09D6, head of the window list), the WindowRecord
// windowKind field (offset +$6C; dialogKind == 2), and Ticks ($016A, 60/s since boot). These
// fixed low-mem addresses are stable across classic Mac OS; SheepShaver maps guest low memory via
// Mac2HostAddr/ReadMacIntN. The idle hook itself reuses SheepShaver's own SynchIdleTime ROM patch
// (rom_patches.cpp), so this adds only the state read, not a new trap.
// Make a byte safe to drop into a single-quoted log field: non-printable -> '?' (and flags a junk
// read via *bad); a literal single-quote -> '`' so it can't break the harness's frontApp='...' /
// title='...' regexes (which capture with '[^']*').
static inline char e2e_log_safe_char(uint8 c, bool *bad)
{
	if (c < 32 || c >= 127) { if (bad) *bad = true; return '?'; }
	if (c == '\'')
		return '`';
	return (char)c;
}

/* Observation is optional: an inaccessible sample must withhold evidence, not
 * terminate the guest or treat missing bytes as a cleared dialog. Copy each
 * complete READ span into host-owned bytes before decoding it; no borrowed
 * pointer survives another guest call. This admits no new guest mapping and
 * does not establish that an admitted title/window is semantically genuine. */
static bool e2e_read_bytes(uint32 addr, void *out, uint32 len)
{
	const uint8 *bytes = ns_hle_guest_span_access(NS_HLE_SITE(E2E_OBSERVER),
	        addr, len, VMGB_ACCESS_READ);
	if (!bytes)
		return false;
	memcpy(out, bytes, len);
	return true;
}

static bool e2e_read_word(uint32 addr, uint32 len, uint32 *out)
{
	uint8 bytes[4];
	if ((len != 1 && len != 2 && len != 4) || !e2e_read_bytes(addr, bytes, len))
		return false;
	uint32 value = 0;
	for (uint32 i = 0; i < len; ++i)
		value = (value << 8) | bytes[i];
	*out = value;
	return true;
}

static bool e2e_read_field(uint32 base, uint32 offset, uint32 len, uint32 *out)
{
	if ((uint64)base + offset > 0xffffffffULL)
		return false;
	return e2e_read_word(base + offset, len, out);
}

/* ---- NS_NM_QUEUE (default OFF): Notification Manager queue snapshots (#3175) ----------------
 *
 * WHY (technical): the system-alert judge (SheepShaver/e2e/sse2e/system_alert.py) needs to know
 * whether a Notification Manager alert is still posted when the harness asks the guest to shut
 * down. NS_NM_TRACE answers that by catching every _NMInstall/_NMRemove entry at the DR dispatch
 * hook, which needs dispatch observer bit NS_DOBS_NM_TRACE: every JIT block then returns to the C
 * dispatcher and the inline jump caches never hit, about twice the host work per boot (#3175).
 * The Notification Manager keeps every installed NMRec in its queue until _NMRemove dequeues it
 * (Inside Macintosh: Processes, ch. 5), so "posted and not removed at the request" is the queue's
 * contents at that moment. This reader walks that queue from the header whose address the
 * Notification Manager keeps in low memory at NMQHDR_PTR, from two places that are already C code: the guest-idle SynchIdleTime EmulOp (task time, so no
 * Enqueue/Dequeue is half done) and the host shutdown request, which that same EmulOp runs.
 * WHY (plain): read the list of posted notifications when the test asks, instead of watching
 * every instruction the guest runs to catch each post.
 *
 * IDENTITY. A fixed address is only evidence if the guest's own Notification Manager uses it:
 * see ns_nm_queue_identity(). An unverified identity prints identity=unverified and the judge
 * scores UNMEASURED, never "no alert". Measured 2026-11-19 (9.2.2, v02.28, #3175 D2): the live
 * _NMRemove handler [0x57c] is a stub that calls a routine beginning
 * `link a6; movem.l; movea.l 8(a6),a3; movea.l $0B60.w,a4`, which checks qType == nmType (8)
 * and passes a4 to _Dequeue ($A96E) as the queue header. So [$0B60] is the header pointer.
 *
 * READ-ONLY: every guest read goes through e2e_read_bytes (range-checked, no MMIO). The walk is
 * bounded (NM_QUEUE_MAX records) and must end at qTail; anything else prints malformed=<reason>.
 * Text is bounded to 160 bytes and escaped like [NM-TRACE], so guest text cannot forge a line.
 *
 * LIMITS (what it does NOT establish, vs NS_NM_TRACE):
 *  - It sees records that are queued when it looks. A notification installed and removed between
 *    two idle polls is never listed. The installed-target verdict does not depend on those (they
 *    are not outstanding at the request), but a judge that counts transient alerts (WP3's
 *    through-POWERDOWN check) still needs NS_NM_TRACE.
 *  - Before the guest first idles nothing is polled, so `seen` is not an install count and is
 *    not a liveness witness; identity is.
 *  - It reports the queue, not the screen: an alert the Notification Manager has already
 *    dequeued itself (nmResp = -1) is not listed even if its window is still drawn. The UIDUMP
 *    and [APP] readers cover windows.
 *  - It does not certify qType: records are listed whatever their qType, and the judge decides. */
enum : uint32 {
	NMQHDR_PTR = 0x0b60,	// low-memory cell holding the NM queue header address (see IDENTITY)
	NM_REMOVE_CELL = 0x057c,	// OS trap-table cell of _NMRemove ($A05F)
	NM_QUEUE_MAX = 64,
	NM_QUEUE_TEXT_MAX = 160,
};
static int s_nm_queue_state = -1;	// -1 unparsed, 0 off, 1 armed
static uint32 s_nm_queue_prev[NM_QUEUE_MAX];
static unsigned s_nm_queue_prev_n = 0;
static unsigned long long s_nm_queue_polls = 0, s_nm_queue_seen = 0, s_nm_queue_alerts = 0,
	s_nm_queue_malformed = 0;
static int s_nm_queue_requests = 0;
static uint32 s_nm_queue_id_handler = 0, s_nm_queue_id_hdr = 0;	// last identity printed
static bool s_nm_queue_id_ok = false, s_nm_queue_id_printed = false;

static void ns_nm_queue_summary(void)
{
	fprintf(stderr, "[NM-QUEUE] summary polls=%llu seen=%llu alerts=%llu malformed=%llu "
	        "requests=%d\n", s_nm_queue_polls, s_nm_queue_seen, s_nm_queue_alerts,
	        s_nm_queue_malformed, s_nm_queue_requests);
	fflush(stderr);
}

static bool ns_nm_queue_armed(void)
{
	if (__builtin_expect(s_nm_queue_state < 0, false)) {
		const char *e = getenv("NS_NM_QUEUE");
		s_nm_queue_state = (e && *e && strcmp(e, "0")) ? 1 : 0;
		if (s_nm_queue_state == 1) {
			atexit(ns_nm_queue_summary);
			fprintf(stderr, "[NM-QUEUE] armed: Notification Manager queue (header pointer at "
			        "[0x%04x]) read at guest idle and at the host shutdown request (read-only; "
			        "no dispatch observer)\n", (unsigned)NMQHDR_PTR);
			fflush(stderr);
		}
	}
	return s_nm_queue_state == 1;
}

/* Does the guest's live _NMRemove dequeue from the header [NMQHDR_PTR] names? Exact words, from
 * the 2026-11-19 disassembly above: the trap cell's stub `2f08 4eba d16 588f 4e75`, and at the
 * jsr target `4e56 xxxx 48e7 xxxx 266e 0008 2878 0b60`. Prints one identity line whenever the
 * handler or header changes, so the judge reads the identity in force at the request.
 * What it does NOT establish: that _NMInstall enqueues on the same header (Inside Macintosh
 * says one queue; not separately checked), or anything on a System whose code differs, which
 * prints identity=unverified rather than guessing. */
static bool ns_nm_queue_identity(uint32 *hdr_out)
{
	uint32 handler = 0, hdr = 0, w[5] = {0}, f[8] = {0};
	const char *why = NULL;
	uint32 fn = 0;
	if (!e2e_read_word(NM_REMOVE_CELL, 4, &handler) || !e2e_read_word(NMQHDR_PTR, 4, &hdr))
		why = "cells-unreadable";
	for (unsigned i = 0; !why && i < 5; i++)
		if (!e2e_read_word(handler + 2 * i, 2, &w[i])) why = "handler-unreadable";
	if (!why && (w[0] != 0x2f08 || w[1] != 0x4eba || w[3] != 0x588f || w[4] != 0x4e75))
		why = "handler-not-stub";
	if (!why) {
		fn = handler + 4 + (uint32)(int32)(int16)w[2];
		for (unsigned i = 0; !why && i < 8; i++)
			if (!e2e_read_word(fn + 2 * i, 2, &f[i])) why = "routine-unreadable";
	}
	if (!why && (f[0] != 0x4e56 || f[2] != 0x48e7 || f[4] != 0x266e || f[5] != 0x0008 ||
	             f[6] != 0x2878 || f[7] != NMQHDR_PTR))
		why = "routine-does-not-load-header";
	uint8 probe[10];
	if (!why && !e2e_read_bytes(hdr, probe, sizeof(probe)))
		why = "header-unreadable";
	const bool ok = why == NULL;
	if (!s_nm_queue_id_printed || ok != s_nm_queue_id_ok || handler != s_nm_queue_id_handler ||
	    hdr != s_nm_queue_id_hdr) {
		if (ok)
			fprintf(stderr, "[NM-QUEUE] identity=verified handler=%08x routine=%08x hdr=%08x\n",
			        handler, fn, hdr);
		else
			fprintf(stderr, "[NM-QUEUE] identity=unverified handler=%08x hdr=%08x reason=%s\n",
			        handler, hdr, why);
		s_nm_queue_id_printed = true; s_nm_queue_id_ok = ok;
		s_nm_queue_id_handler = handler; s_nm_queue_id_hdr = hdr;
	}
	*hdr_out = hdr;
	return ok;
}

/* Walk the queue into recs[]; false with *why set when it is unreadable or inconsistent. */
static bool ns_nm_queue_walk(uint32 *recs, unsigned *n, const char **why)
{
	uint32 head = 0, tail = 0, hdr = 0;
	*n = 0;
	if (!ns_nm_queue_identity(&hdr)) { *why = "identity-unverified"; return false; }
	if (!e2e_read_word(hdr + 2, 4, &head) || !e2e_read_word(hdr + 6, 4, &tail)) {
		*why = "header-unreadable"; return false;
	}
	if (!head || !tail) {
		if (head || tail) { *why = "head-tail-mismatch"; return false; }
		return true;
	}
	uint32 rec = head;
	while (rec) {
		uint32 link = 0;
		if (*n >= NM_QUEUE_MAX) { *why = "too-long"; return false; }
		uint8 probe[0x24];
		if (!e2e_read_bytes(rec, probe, sizeof(probe)) || !e2e_read_word(rec, 4, &link)) {
			*why = "record-unreadable"; return false;
		}
		recs[(*n)++] = rec;
		if (!link && rec != tail) { *why = "tail-not-reached"; return false; }
		rec = link;
	}
	return true;
}

/* One record as a log fragment: qtype, alert=0|1 and, for an alert, bounded escaped text. */
static void ns_nm_queue_describe(uint32 rec, char *out, size_t cap, bool *alert)
{
	uint32 qtype = 0, str = 0, len = 0;
	e2e_read_word(rec + 4, 2, &qtype);
	e2e_read_word(rec + 0x18, 4, &str);
	*alert = str != 0;
	if (!str) { snprintf(out, cap, "qtype=%u alert=0", (unsigned)qtype); return; }
	if (!e2e_read_word(str, 1, &len)) {
		snprintf(out, cap, "qtype=%u alert=1 str=%08x text=<unreadable>", (unsigned)qtype, str);
		return;
	}
	const uint32 take = len < NM_QUEUE_TEXT_MAX ? len : NM_QUEUE_TEXT_MAX;
	uint8 raw[NM_QUEUE_TEXT_MAX];
	if (take && !e2e_read_bytes(str + 1, raw, take)) {
		snprintf(out, cap, "qtype=%u alert=1 str=%08x text=<unreadable>", (unsigned)qtype, str);
		return;
	}
	char text[NM_QUEUE_TEXT_MAX * 4 + 1];
	size_t o = 0;
	for (uint32 i = 0; i < take; i++) {
		const unsigned c = raw[i];
		if (c >= 0x20u && c < 0x7fu && c != '"' && c != '\\') text[o++] = (char)c;
		else o += (size_t)snprintf(text + o, sizeof(text) - o, "\\x%02x", c);
	}
	text[o] = 0;
	snprintf(out, cap, "qtype=%u alert=1 len=%u%s text=\"%s\"", (unsigned)qtype, (unsigned)len,
	         take < len ? " truncated=1" : "", text);
}

/* Diff the queue against the previous poll: one `seen` line per new record, one `gone` per
 * record no longer queued. Returns the walk's success; recs/n hold the current queue. */
static bool ns_nm_queue_poll(uint32 *recs, unsigned *n, const char **why)
{
	s_nm_queue_polls++;
	if (!ns_nm_queue_walk(recs, n, why)) {
		s_nm_queue_malformed++;
		return false;
	}
	char desc[NM_QUEUE_TEXT_MAX * 4 + 96];
	for (unsigned i = 0; i < *n; i++) {
		bool known = false;
		for (unsigned j = 0; j < s_nm_queue_prev_n && !known; j++) known = s_nm_queue_prev[j] == recs[i];
		if (known) continue;
		bool alert = false;
		ns_nm_queue_describe(recs[i], desc, sizeof(desc), &alert);
		s_nm_queue_seen++;
		if (alert) s_nm_queue_alerts++;
		fprintf(stderr, "[NM-QUEUE] seen rec=%08x %s\n", recs[i], desc);
	}
	for (unsigned j = 0; j < s_nm_queue_prev_n; j++) {
		bool still = false;
		for (unsigned i = 0; i < *n && !still; i++) still = recs[i] == s_nm_queue_prev[j];
		if (!still) fprintf(stderr, "[NM-QUEUE] gone rec=%08x\n", s_nm_queue_prev[j]);
	}
	memcpy(s_nm_queue_prev, recs, *n * sizeof(recs[0]));
	s_nm_queue_prev_n = *n;
	fflush(stderr);
	return true;
}

static void ns_nm_queue_idle(void)
{
	if (!ns_nm_queue_armed()) return;
	uint32 recs[NM_QUEUE_MAX]; unsigned n = 0; const char *why = "";
	ns_nm_queue_poll(recs, &n, &why);
}

/* Printed immediately BEFORE the harness's `[BOOT] host shutdown requested` line, so the judge
 * reads "outstanding at the request" from one block that precedes its window marker. */
static void ns_nm_queue_request(void)
{
	if (!ns_nm_queue_armed()) return;
	s_nm_queue_requests++;
	uint32 recs[NM_QUEUE_MAX]; unsigned n = 0; const char *why = "";
	if (!ns_nm_queue_poll(recs, &n, &why)) {
		fprintf(stderr, "[NM-QUEUE] request polls=%llu malformed=%s\n", s_nm_queue_polls, why);
		fflush(stderr);
		return;
	}
	char desc[NM_QUEUE_TEXT_MAX * 4 + 96];
	unsigned alerts = 0;
	for (unsigned i = 0; i < n; i++) {
		bool alert = false;
		ns_nm_queue_describe(recs[i], desc, sizeof(desc), &alert);
		alerts += alert;
		fprintf(stderr, "[NM-QUEUE] request-record rec=%08x %s\n", recs[i], desc);
	}
	fprintf(stderr, "[NM-QUEUE] request polls=%llu records=%u alerts=%u seen=%llu\n",
	        s_nm_queue_polls, n, alerts, s_nm_queue_seen);
	fflush(stderr);
}

static void ns_nm_queue_reset(void)
{
	s_nm_queue_prev_n = 0;
	s_nm_queue_id_printed = false;
}

// Front window title, for instrumentation. WindowRecord.titleHandle is at +0x86 (a StringHandle =
// Handle to a Str255: deref the handle to a master ptr, then read length byte + chars). Empty for
// untitled dialogs/alerts. Sanitized to log-safe ASCII. Returns FALSE if a pointer is wild or the
// read looks like garbage (insane length / non-printable bytes) — under cooperative multitasking the
// frontmost "window" briefly points at background-extension pseudo-windows whose title deref yields
// junk; the caller suppresses those frames, and the bounds-checks keep a wild deref from crashing.
static bool e2e_front_window_title(uint32 win, char *out, int outsz)
{
	out[0] = '\0';
	if (!win)
		return true; // no front window is a valid empty title
	if (!guest_ptr_ok(win))
		return false;
	uint32 hdl, ptr, len;
	if (!e2e_read_field(win, 0x86, 4, &hdl))
		return false;
	if (!hdl)
		return true;
	if (!guest_ptr_ok(hdl) || !e2e_read_word(hdl, 4, &ptr))
		return false;
	if (!ptr)
		return true;
	if (!guest_ptr_ok(ptr) || !e2e_read_word(ptr, 1, &len) || len > 63)
		return false;
	uint8 text[64];
	if (!e2e_read_bytes(ptr, text, len + 1))
		return false;
	bool bad = false;
	for (uint32 i = 0; i < len && i < (uint32)(outsz - 1); ++i)
		out[i] = e2e_log_safe_char(text[1 + i], &bad);
	out[(len < (uint32)(outsz - 1)) ? len : outsz - 1] = '\0';
	return !bad;
}

// ---- AltiVec detection enabler (opt-in: `altivec` pref / NS_FORCE_ALTIVEC env) --------------
//
// WHAT: makes the guest OS report that the (emulated) PowerPC has a vector unit, so real apps
// take their AltiVec code path. Our AArch64 JIT already COMPILES PPC AltiVec → ARM64 NEON
// unconditionally (no MSR[VEC] gate); the only thing missing was the guest *detecting* AltiVec.
//
// WHY IT'S NEEDED (verified 2026-06-07): in SheepShaver's OldWorld-1.1-ROM environment the
// gestalt selector 'ppcf' (gestaltPowerPCProcessorFeatures, 0x70706366) is NOT registered at
// all — Gestalt('ppcf') returns gestaltUndefSelectorErr under BOTH Mac OS 8.6 AND 9.0 ('sysv'
// control reads fine). The OldWorld nanokernel never advertises a vector unit, so no OS version
// fixes it. PVR is already a 7400 (G4), but apps key off the gestalt, not PVR.
//
// HOW: at the first post-boot idle (System up, safe to call traps), REGISTER 'ppcf' ourselves
// via _NewGestalt ($A3AD) with a tiny 68k SelectorFunction that returns the vector-feature mask
// 0x10 = (1 << gestaltPowerPCHasVectorInstructions). NOTE the constant is bit NUMBER 4, so the
// mask is 0x10 — NOT 0x40 (bit 6 = gestaltPowerPCHas64BitSupport; an earlier 0x40 set the wrong
// feature and confounded the whole experiment). Verified end-to-end:
// AltiVec Fractal Carbon then detects AltiVec, runs its vector kernel, and the JIT compiles it
// (`NS_JIT_PROFILE` → [JIT-COMPILED-MIX] AltiVec=160, AltiVec hot blocks).
//
// DEFAULT ON since #1272 (2026-09-29, maintainer decision under the 2026-09-26 flip-on policy).
// WHY (technical): both recorded grounds for the opt-in are gone -- #1260's vector-FP acceptance
// and #1249's execution evidence closed 2026-09-22, and MSR[VEC] is a real architectural enable
// with lazy Vector Unavailable delivery default-on since #2079 (NS_VEC_GATE), so preemptive VR
// context switching is the ROM's own save/restore rather than an unguarded assumption. Plain
// terms: vector apps now take their fast path by default instead of silently running scalar.
// What this does NOT establish: a qualified AltiVec workload sweep on every medium. The on/off
// comparison is owed in #2087's health table; opt out with `altivec false` or NS_FORCE_ALTIVEC=0.
// On media whose ROM already registers 'ppcf' this service only reads the selector back.
//
// HISTORY (kept so the refuted reason is not cited again). ⚠ THE ORIGINAL RATIONALE HERE IS REFUTED (2026-09-10,
// #1248). It read: "under 8.6/9.0 here the OS/nanokernel does not do VR (vector register) context
// save/restore across task switches". That is FALSE — a machine-checkable save/restore of all 32
// VRs + VSCR + VRSAVE EXISTS in the ROM (field-decoded whole-image scan, 15 concrete VRSAVE
// SPR-256 sites; independently re-verified, not a text match). So "the OS cannot save VR context"
// is NOT a reason to keep this off, and must not be cited as one again.
//
// The gate then stayed default-off on a different ground (#1260 vector-FP conformance, #1249
// execution evidence), recorded by #1272; both closed 2026-09-22 and #1272 re-gated it on above.
// (`altivec` pref, default true; NS_FORCE_ALTIVEC env overrides for dev.)
static void force_altivec_idle_service(void)
{
	static int s_enabled = -1;
	static int s_force_override = -1;
	if (s_enabled < 0) {
		// `altivec` pref is the user-facing opt-in; NS_FORCE_ALTIVEC env is a dev override that
		// forces it on even when the pref is absent/false (and "=0" forces it off).
		const char *e = getenv("NS_FORCE_ALTIVEC");
		s_force_override = ns_cpu_model_force_altivec_override(e) ? 1 : 0;
		if (e && *e) s_enabled = (*e != '0') ? 1 : 0;
		else s_enabled = PrefsFindBool("altivec") ? 1 : 0;
	}
	if (!s_enabled || g_force_altivec_done)
		return;
	// Gate on a KNOWN-registered selector ('sysv' = system version) so we don't act before the
	// System Gestalt is up. Once 'sysv' resolves, the System is initialized.
	M68kRegisters sv = {};
	sv.d[0] = 0x73797376;			// 'sysv'
	Execute68kTrap(0xa1ad, &sv);		// Gestalt()
	if ((sv.d[0] & 0xffff) == 0xea51)	// System gestalt not up yet; retry next idle
		return;
	g_force_altivec_done = true;

	// Read 'ppcf' (gestaltPowerPCProcessorFeatures). In SheepShaver's OldWorld environment it is
	// NOT registered (undefSelectorErr) under 8.6 or 9.0 — so there is no bit to flip. FORCE it by
	// REGISTERING the selector ourselves with the vector bit set, then read it back to confirm.
	// On diagnostic G3 runs ((PVR >> 16) == 8), suppress OldWorld 'ppcf' injection unless
	// NS_FORCE_ALTIVEC=1 overrides, while keeping the v02.28 Gestalt('ppcf') readback witness.
	M68kRegisters pf = {};
	pf.d[0] = 0x70706366;			// 'ppcf'
	Execute68kTrap(0xa1ad, &pf);		// Gestalt()
	uint32 pre_err = pf.d[0] & 0xffff;

	uint32 reg_err = 0xffff, proc = 0;
	const bool allow_oldworld_inject =
		ns_cpu_model_allow_oldworld_ppcf_inject((uint32_t)PVR,
		                                        s_force_override ? "1" : NULL);
	if (pre_err != 0 && allow_oldworld_inject) {
		// Allocate a system-heap block for a tiny 68k Gestalt SelectorFunction and write it.
		// SelectorFunction ABI (Pascal): pascal OSErr fn(OSType selector, long *response).
		// On entry: 0(sp)=retaddr, 4(sp)=response(long*), 8(sp)=selector, 12(sp)=result(OSErr,2B).
		// We ignore the selector, write *response = 0x10 = (1 << gestaltPowerPCHasVectorInstructions).
		// CRITICAL: the gestalt constant is bit NUMBER 4, so the mask is 0x10 — NOT 0x40 (which is
		// bit 6 = gestaltPowerPCHas64BitSupport). Verified against Apple CarbonCore Gestalt.h
		// (2026-06-07). The earlier 0x40 set the wrong feature, confounding the FC experiment.
		// set result=noErr, and Pascal-return (pop retaddr, drop 8B params, leave result slot).
		M68kRegisters m = {};
		m.d[0] = 32;
		Execute68kTrap(0xa71e, &m);	// NewPtrSysClear()
		proc = m.a[0];
		if (proc) {
			static const uint16 sel_code[] = {
				0x206F, 0x0004,			// movea.l 4(a7),a0      ; a0 = response
				0x20BC, 0x0000, 0x0010,		// move.l  #$10,(a0)      ; *response = 1<<4 (vector bit)
				0x426F, 0x000C,			// clr.w   12(a7)        ; result = noErr
				0x205F,				// movea.l (a7)+,a0      ; pop return addr
				0x4FEF, 0x0008,			// lea     8(a7),a7      ; drop 2 params (8B)
				0x4ED0				// jmp     (a0)
			};
			for (unsigned i = 0; i < sizeof(sel_code)/sizeof(sel_code[0]); i++)
				WriteMacInt16(proc + i*2, sel_code[i]);
			// NewGestalt(selector=d0, selectorFunction=a0). Raw 68k proc ptr → Mixed Mode calls
			// it as 68k via the SelectorFunction ProcInfo. Trap _NewGestalt = $A0AD.
			M68kRegisters n = {};
			n.d[0] = 0x70706366;		// 'ppcf'
			n.a[0] = proc;
			Execute68kTrap(0xa3ad, &n);	// NewGestalt() = $A3AD (Gestalt family: bits 9-10 select op)
			reg_err = n.d[0] & 0xffff;
		}
	}

	// Read back — this CALLS our selector function, exercising the whole chain.
	M68kRegisters rb = {};
	rb.d[0] = 0x70706366;			// 'ppcf'
	Execute68kTrap(0xa1ad, &rb);		// Gestalt()
	fprintf(stderr, "[FORCE_AV] sysv=0x%08x | ppcf pre:err=%u | NewGestalt(proc=%08x):err=%u | "
	        "readback:err=%u features=0x%08x vectorBit(0x10)=%s\n",
	        (unsigned)sv.a[0], (unsigned)pre_err, (unsigned)proc, (unsigned)reg_err,
	        (unsigned)(rb.d[0] & 0xffff), (unsigned)rb.a[0], (rb.a[0] & 0x10) ? "SET" : "clear");
}

// ---- Hybrid Applications 1.0 Gestalt discovery (opt-in: NS_HYBRID=1 / `hybrid true`) ----
// Registers 'ShHb', 'ShHc', and 'ShHk' via _NewGestalt ($A3AD) using the same 68k
// SelectorFunction pattern as force_altivec_idle_service(). Default OFF; never overwrites
// an existing selector so a conflict fails closed on the guest.
#ifdef __APPLE__
static HybridBroker *g_hybrid_broker = nullptr;

static void hybrid_shutdown_backend_atexit(void)
{
	ns_hybrid_set_backend(nullptr);
	if (g_hybrid_broker) {
		g_hybrid_broker->reset_all_sessions(ns_hybrid_current_boot_epoch());
		g_hybrid_broker = nullptr;
	}
}

static void hybrid_ensure_backend_registered(void)
{
	static std::once_flag once;
	std::call_once(once, []() {
		HybridBrokerConfig cfg;
		cfg.initial_boot_epoch = ns_hybrid_current_boot_epoch();
		static HybridBroker broker(cfg);
		g_hybrid_broker = &broker;
		/* Register atexit after broker construction so LIFO teardown clears the
		 * dispatch hook and reaps workers before ~HybridBroker runs. */
		std::atexit(hybrid_shutdown_backend_atexit);
		ns_hybrid_set_backend(&broker);
	});
}
#else
static void hybrid_ensure_backend_registered(void) {}
#endif

// ---- SHEEP-WEBVIEW v1.0 lazy backend registration (opt-in: NS_WEBVIEW=1 / `webview true`) ----
#ifdef __APPLE__
static WebViewBroker *g_webview_broker = nullptr;

static void webview_shutdown_backend_atexit(void)
{
	ns_webview_set_backend(nullptr);
	if (g_webview_broker) {
		g_webview_broker->reset_on_guest_restart();
		g_webview_broker = nullptr;
	}
}

static void webview_ensure_backend_registered(void)
{
	static std::once_flag once;
	std::call_once(once, []() {
		WebViewBrokerConfig cfg;
		cfg.profile_id_fallback = []() -> std::string {
			const char *p = PrefsFindString("webview_profile");
			return p ? std::string(p) : std::string();
		};
		static WebViewBroker broker(cfg);
		g_webview_broker = &broker;
		/* Register atexit after broker construction so LIFO teardown clears the
		 * dispatch hook and stops the helper before ~WebViewBroker runs. */
		std::atexit(webview_shutdown_backend_atexit);
		ns_webview_set_backend(&broker);
	});
}
#else
static void webview_ensure_backend_registered(void) {}
#endif

// ---- HostServiceRegistry adapters for Hybrid and WebView ----
class HybridHostService final : public IHostService {
public:
	const char *name() const override { return "hybrid"; }
	const char *wire_prefix() const override { return NS_HYBRID_WIRE_PREFIX; }
	size_t wire_prefix_len() const override { return NS_HYBRID_WIRE_PREFIX_LEN; }
	bool sync_enabled() override {
		const int enabled =
		    ns_hybrid_configure_enabled(getenv("NS_HYBRID"), PrefsFindBool("hybrid"));
		if (enabled)
			hybrid_ensure_backend_registered();
		return enabled != 0;
	}
	void dispatch(const char *buf, size_t len,
	              const HostServiceDispatchCtx &ctx, uint32_t out_d[4]) override {
		ns_hybrid_dispatch_0xfe67_ex(
		    buf, len, ctx.mem_ops, ctx.unclassic_pages,
		    &out_d[0], &out_d[1], &out_d[2], &out_d[3]);
	}
	void on_guest_restart(uint32_t new_epoch) override {
		ns_hybrid_reset_backend_only(new_epoch);
	}
	const char *snapshot_block_reason(bool is_restore) const override {
		if (ns_hybrid_snapshot_blocked()) {
			return is_restore
			    ? "Close active Hybrid applications before restoring a session."
			    : "Close active Hybrid applications before saving a session.";
		}
		if (!is_restore && g_hybrid_gestalt_done) {
			return "Disable Hybrid Applications and restart Mac OS 9 before saving a session.";
		}
		return nullptr;
	}
};

class WebViewHostService final : public IHostService {
public:
	const char *name() const override { return "webview"; }
	const char *wire_prefix() const override { return NS_WEBVIEW_WIRE_PREFIX; }
	size_t wire_prefix_len() const override { return NS_WEBVIEW_WIRE_PREFIX_LEN; }
	bool sync_enabled() override {
		const int enabled =
		    ns_webview_configure_enabled(getenv("NS_WEBVIEW"), PrefsFindBool("webview"));
		ns_webview_configure_allow_loopback(getenv("NS_WEBVIEW_ALLOW_LOOPBACK"));
		if (enabled)
			webview_ensure_backend_registered();
		return enabled != 0;
	}
	void dispatch(const char *buf, size_t len,
	              const HostServiceDispatchCtx &ctx, uint32_t out_d[4]) override {
		ns_webview_dispatch_0xfe67_ex(
		    buf, len, ctx.mem_ops, ctx.unclassic_pages,
		    &out_d[0], &out_d[1], &out_d[2], &out_d[3]);
	}
	void on_guest_restart(uint32_t /*new_epoch*/) override {
		ns_webview_reset_backend_only();
	}
	const char *snapshot_block_reason(bool is_restore) const override {
		if (!ns_webview_snapshot_blocked())
			return nullptr;
		return is_restore
		    ? "Close active WebView tabs before restoring a session."
		    : "Close active WebView tabs before saving a session.";
	}
};

static void ensure_host_services_registered(void)
{
	static std::once_flag once;
	std::call_once(once, []() {
		/* Construct services before ns_host_services() so LIFO static teardown
		 * destroys the registry before the service objects it points to. */
		static HybridHostService hybrid_svc;
		static WebViewHostService webview_svc;
		ns_host_services().register_service(&hybrid_svc);
		ns_host_services().register_service(&webview_svc);
	});
}

static void hybrid_register_one_gestalt(uint32 selector, uint32 value,
                                        uint32 *out_pre_err, uint32 *out_reg_err,
                                        uint32 *out_rb_err, uint32 *out_rb_val,
                                        uint32 *out_proc)
{
	M68kRegisters q = {};
	q.d[0] = selector;
	Execute68kTrap(0xa1ad, &q);		// Gestalt()
	const uint32 pre_err = q.d[0] & 0xffff;
	uint32 reg_err = 0xffff;
	uint32 proc = 0;
	if (pre_err != 0) {
		M68kRegisters m = {};
		m.d[0] = 32;
		Execute68kTrap(0xa71e, &m);	// NewPtrSysClear()
		proc = m.a[0];
		if (proc) {
			const uint16 sel_code[] = {
				0x206F, 0x0004,			// movea.l 4(a7),a0      ; a0 = response
				0x20BC,				// move.l  #value,(a0)
				(uint16)((value >> 16) & 0xffffu),
				(uint16)(value & 0xffffu),
				0x426F, 0x000C,			// clr.w   12(a7)        ; result = noErr
				0x205F,				// movea.l (a7)+,a0      ; pop return addr
				0x4FEF, 0x0008,			// lea     8(a7),a7      ; drop 2 params (8B)
				0x4ED0				// jmp     (a0)
			};
			for (unsigned i = 0; i < sizeof(sel_code) / sizeof(sel_code[0]); ++i)
				WriteMacInt16(proc + i * 2, sel_code[i]);
			M68kRegisters n = {};
			n.d[0] = selector;
			n.a[0] = proc;
			Execute68kTrap(0xa3ad, &n);	// NewGestalt()
			reg_err = n.d[0] & 0xffff;
		}
	}
	M68kRegisters rb = {};
	rb.d[0] = selector;
	Execute68kTrap(0xa1ad, &rb);		// Gestalt()
	*out_pre_err = pre_err;
	*out_reg_err = reg_err;
	*out_rb_err = rb.d[0] & 0xffff;
	*out_rb_val = rb.a[0];
	*out_proc = proc;
}

static void hybrid_gestalt_idle_service(void)
{
	const int enabled = ns_hybrid_configure_enabled(getenv("NS_HYBRID"), PrefsFindBool("hybrid"));
	if (!enabled || g_hybrid_gestalt_done)
		return;
	M68kRegisters sv = {};
	sv.d[0] = 0x73797376;			// 'sysv'
	Execute68kTrap(0xa1ad, &sv);		// Gestalt()
	if ((sv.d[0] & 0xffff) == 0xea51)	// System gestalt not up yet; retry next idle
		return;
	g_hybrid_gestalt_done = true;

	const uint32 v_proto = ns_hybrid_gestalt_proto_value(
	    NS_HYBRID_PROTO_MAJOR, NS_HYBRID_PROTO_V11_MINOR);
	const uint32 v_caps = ns_hybrid_gestalt_caps_value(HYBRID_CAPS_V11);
	const uint32 v_check = ns_hybrid_gestalt_check_value(v_proto, v_caps);

	uint32 pre[3] = {}, reg[3] = {}, rb_err[3] = {}, rb_val[3] = {}, proc[3] = {};
	hybrid_register_one_gestalt(NS_HYBRID_GESTALT_PROTO, v_proto,
	                            &pre[0], &reg[0], &rb_err[0], &rb_val[0], &proc[0]);
	hybrid_register_one_gestalt(NS_HYBRID_GESTALT_CAPS, v_caps,
	                            &pre[1], &reg[1], &rb_err[1], &rb_val[1], &proc[1]);
	hybrid_register_one_gestalt(NS_HYBRID_GESTALT_CHECK, v_check,
	                            &pre[2], &reg[2], &rb_err[2], &rb_val[2], &proc[2]);

	const int ok = ns_hybrid_verify_gestalt_triplet(
	    (int32_t)(int16_t)rb_err[0], rb_val[0],
	    (int32_t)(int16_t)rb_err[1], rb_val[1],
	    (int32_t)(int16_t)rb_err[2], rb_val[2],
	    nullptr, nullptr, nullptr);
	fprintf(stderr, "[HYBRID-GESTALT] sysv=0x%08x epoch=%u | "
	        "ShHb(pre=%u reg=%u rb=%u val=0x%08x proc=%08x) | "
	        "ShHc(pre=%u reg=%u rb=%u val=0x%08x proc=%08x) | "
	        "ShHk(pre=%u reg=%u rb=%u val=0x%08x proc=%08x) | triplet=%s\n",
	        (unsigned)sv.a[0], (unsigned)ns_hybrid_current_boot_epoch(),
	        (unsigned)pre[0], (unsigned)reg[0], (unsigned)rb_err[0], (unsigned)rb_val[0], (unsigned)proc[0],
	        (unsigned)pre[1], (unsigned)reg[1], (unsigned)rb_err[1], (unsigned)rb_val[1], (unsigned)proc[1],
	        (unsigned)pre[2], (unsigned)reg[2], (unsigned)rb_err[2], (unsigned)rb_val[2], (unsigned)proc[2],
	        ok ? "OK" : "CONFLICT");
}

// Set once the guest reaches Process-Manager idle ([BOOT] emitted). The boot-stall probe
// (ns_boot_stall_check, driven by the host-side JIT heartbeat) reads this to know when to go
// quiet — before idle it reports the front modal screen; after idle the idle hook owns dialog
// reporting via [APP].
static volatile bool g_boot_idle_emitted = false;
static uint16 g_detected_sysv = 0;
static bool g_boot_emitted = false, g_ready_emitted = false, g_finder_seen = false;
static std::atomic<bool> g_guest_desktop_ready{false};
static uint32 g_settled_since = 0, g_last_app_emit = 0;
static char g_last_app[32] = {0}, g_last_title[64] = {0};
static int g_last_modal = -1;

/* Guest-independent #1148 capability observation. `flmp` says the File
 * Mapping APIs exist; `vm  ` bit 3 separately says file mapping is enabled in
 * the current VM configuration. Conflating them would turn an installed but
 * disabled facility into a false emulator failure. These are read-only Gestalt
 * calls: this observer never registers/replaces a selector or changes PRAM. */
struct FileMappingGestaltSample {
	uint16 flmp_err, vm_err;
	uint32 flmp_attrs, vm_attrs;
};
static bool g_fm_gestalt_inited, g_fm_gestalt_enabled, g_fm_gestalt_emitted;
static unsigned g_fm_gestalt_count;
static uint32 g_fm_gestalt_generation;
static FileMappingGestaltSample g_fm_gestalt_samples[2];

static void file_mapping_gestalt_dump(void)
{
	if (!g_fm_gestalt_enabled || g_fm_gestalt_emitted) return;
	g_fm_gestalt_emitted = true;
	const bool complete = g_fm_gestalt_count == 2;
	const bool stable = complete &&
		g_fm_gestalt_samples[0].flmp_err == g_fm_gestalt_samples[1].flmp_err &&
		g_fm_gestalt_samples[0].flmp_attrs == g_fm_gestalt_samples[1].flmp_attrs &&
		g_fm_gestalt_samples[0].vm_err == g_fm_gestalt_samples[1].vm_err &&
		g_fm_gestalt_samples[0].vm_attrs == g_fm_gestalt_samples[1].vm_attrs;
	const FileMappingGestaltSample &s = g_fm_gestalt_samples[complete ? 1 : 0];
	fprintf(stderr,
	        "[FILE-MAPPING-GESTALT] generation=%u samples=%u "
	        "flmp_err_raw=%04x flmp_oserr=%d flmp_attrs=%08x "
	        "api_present=%u multiple_files_fix=%u "
	        "vm_err_raw=%04x vm_oserr=%d vm_attrs=%08x "
	        "vm_present=%u file_mapping_on=%u stable=%u integrity=%s\n",
	        g_fm_gestalt_generation, g_fm_gestalt_count,
	        (unsigned)s.flmp_err, (int)(int16)s.flmp_err, s.flmp_attrs,
	        s.flmp_err == 0 && (s.flmp_attrs & 1u) != 0,
	        s.flmp_err == 0 && (s.flmp_attrs & 2u) != 0,
	        (unsigned)s.vm_err, (int)(int16)s.vm_err, s.vm_attrs,
	        s.vm_err == 0 && (s.vm_attrs & 1u) != 0,
	        s.vm_err == 0 && (s.vm_attrs & 8u) != 0,
	        stable, complete && stable ? "PASS" : "INCONCLUSIVE");
	fflush(stderr);
}

static void file_mapping_gestalt_idle_service(void)
{
	if (!g_fm_gestalt_inited) {
		g_fm_gestalt_inited = true;
		const char *e = getenv("NS_FILE_MAPPING_GESTALT_OBSERVER");
		g_fm_gestalt_enabled = e && *e && atoi(e) != 0;
		if (g_fm_gestalt_enabled) {
			atexit(file_mapping_gestalt_dump);
			fprintf(stderr, "[FILE-MAPPING-GESTALT] armed read-only samples=2\n");
		}
	}
	if (!g_fm_gestalt_enabled || g_fm_gestalt_emitted ||
	    !g_boot_idle_emitted || g_fm_gestalt_count >= 2) return;

	/* Re-authenticate System Gestalt for every sample rather than treating the
	 * desktop latch as selector authority. Two separate idle invocations provide
	 * a bounded stability check without polling or delaying the guest. */
	M68kRegisters sysv = {};
	sysv.d[0] = 0x73797376; /* 'sysv' */
	Execute68kTrap(0xa1ad, &sysv);
	if ((sysv.d[0] & 0xffffu) != 0) return;

	FileMappingGestaltSample &sample =
		g_fm_gestalt_samples[g_fm_gestalt_count];
	M68kRegisters flmp = {};
	flmp.d[0] = 0x666c6d70; /* gestaltFileMappingAttr, 'flmp' */
	Execute68kTrap(0xa1ad, &flmp);
	sample.flmp_err = (uint16)(flmp.d[0] & 0xffffu);
	sample.flmp_attrs = flmp.a[0];
	M68kRegisters vm = {};
	vm.d[0] = 0x766d2020; /* gestaltVMAttr, 'vm  ' */
	Execute68kTrap(0xa1ad, &vm);
	sample.vm_err = (uint16)(vm.d[0] & 0xffffu);
	sample.vm_attrs = vm.a[0];
	++g_fm_gestalt_count;
	if (g_fm_gestalt_count == 2) file_mapping_gestalt_dump();
}

static bool g_host_sigs_published = false;

static void ns_publish_guest_host_signatures(void)
{
	if (g_host_sigs_published)
		return;
	uint32 sv = 0;
	if (!e2e_read_word(0x015a, 2, &sv) || sv < 0x0700 || sv > 0x0fff)
		return;
	uint8 *p_sig1 = vm_guest_buffer_host_access_ex(
	    XLM_SHEEPSTATION_SIG, 4, VMGB_ACCESS_READWRITE, NULL, NULL, NULL);
	uint8 *p_sig2 = vm_guest_buffer_host_access_ex(
	    XLM_SHEEPSTATION_SIG2, 4, VMGB_ACCESS_READWRITE, NULL, NULL, NULL);
	if (!p_sig1 || !p_sig2)
		return;
	auto read_be32 = [](const uint8 *p) -> uint32 {
		return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) |
		       ((uint32)p[2] << 8) | (uint32)p[3];
	};
	auto write_be32 = [](uint8 *p, uint32 v) {
		p[0] = (uint8)(v >> 24);
		p[1] = (uint8)(v >> 16);
		p[2] = (uint8)(v >> 8);
		p[3] = (uint8)v;
	};
	const uint32 prev_sig1 = read_be32(p_sig1);
	const uint32 prev_sig2 = read_be32(p_sig2);
	const uint32 want_sig1 = FOURCC('S', 'H', 'S', 'T');
	const uint32 want_sig2 = FOURCC('B', 'a', 'a', 'h');
	if ((prev_sig1 == 0 || prev_sig1 == want_sig1) &&
	    (prev_sig2 == 0 || prev_sig2 == want_sig2)) {
		write_be32(p_sig1, want_sig1);
		write_be32(p_sig2, want_sig2);
#if EMULATED_PPC
		// NewWorld overwrites the cold-boot low-memory seed. Publish in the
		// active guest mapping alongside the other host-owned bridge words.
		if (OpenGLSpikeEnabled()) {
			uint8 *p_entry = vm_guest_buffer_host_access_ex(
			    XLM_OPENGL_SPIKE, 4, VMGB_ACCESS_READWRITE, nullptr, nullptr, nullptr);
			const uint32 entry = NativeFunction(NATIVE_OPENGL_SPIKE);
			if (p_entry && (read_be32(p_entry) == 0 || read_be32(p_entry) == entry)) {
				write_be32(p_entry, entry);
				fprintf(stderr, "[OPENGL-SPIKE] published guest logical entry=%08x\n", entry);
			} else {
				fprintf(stderr, "[OPENGL-SPIKE] refused guest logical entry publication\n");
			}
		}
#endif
		g_host_sigs_published = true;
		fprintf(stderr,
		        "[HOST-SIG] published guest logical 0x%04x=%08x->%08x "
		        "0x%04x=%08x->%08x\n",
		        (unsigned)XLM_SHEEPSTATION_SIG, (unsigned)prev_sig1, (unsigned)want_sig1,
		        (unsigned)XLM_SHEEPSTATION_SIG2, (unsigned)prev_sig2, (unsigned)want_sig2);
		fflush(stderr);
	} else {
		g_host_sigs_published = true;
		fprintf(stderr,
		        "[HOST-SIG] REFUSED non-zero guest logical 0x%04x=%08x 0x%04x=%08x\n",
		        (unsigned)XLM_SHEEPSTATION_SIG, (unsigned)prev_sig1,
		        (unsigned)XLM_SHEEPSTATION_SIG2, (unsigned)prev_sig2);
		fflush(stderr);
	}
}

bool EmulOpGuestDesktopReady(void)
{
	return g_guest_desktop_ready.load(std::memory_order_acquire);
}

void ns_emul_op_on_snapshot_restore(bool desktop_ready)
{
	unclassic.reset();
	g_boot_idle_emitted = desktop_ready;
	g_boot_emitted = desktop_ready;
	g_finder_seen = desktop_ready;
	g_ready_emitted = desktop_ready;
	g_guest_desktop_ready.store(desktop_ready, std::memory_order_release);
	g_settled_since = 0;
	g_last_app_emit = 0;
	g_last_app[0] = '\0';
	g_last_title[0] = '\0';
	g_last_modal = -1;
	if (desktop_ready) {
		// Deliberately avoid the literal "[READY]" substring (parsed as a fresh boot signal).
		fprintf(stderr, "[DESKTOP-RESTORED] guest_desktop_ready=1\n");
		fflush(stderr);
	}
#if !defined(_WIN32)
	if (ns_rpc_set_guest_ready)
		ns_rpc_set_guest_ready(desktop_ready);
#endif
}

static void e2e_reset_shutdown_state(void);
void ns_reset_boot_observers(void) {
#if EMULATED_PPC
	wp4_ext_trial::reset_lifecycle();
#endif
	g_boot_idle_emitted = false; g_detected_sysv = 0;
	g_boot_emitted = g_ready_emitted = g_finder_seen = false;
	g_guest_desktop_ready.store(false, std::memory_order_release);
	g_host_sigs_published = false;
	OpenGLSpikeReset();
	g_settled_since = g_last_app_emit = 0; g_last_app[0] = g_last_title[0] = '\0';
	g_last_modal = -1;
	++g_fm_gestalt_generation;
	g_fm_gestalt_count = 0; g_fm_gestalt_emitted = false;
	e2e_reset_shutdown_state();
	disk_repair_reset();
	ns_nm_queue_reset();	// #3175: a new boot generation starts with no known records
#if !defined(_WIN32)
	if (ns_rpc_set_guest_ready)
		ns_rpc_set_guest_ready(false);
#endif
}

static void e2e_emit_idle_signals(void)
{
	ns_publish_guest_host_signatures();
	// CurApName: low-mem 0x910, Pascal Str31 (length byte + chars). Sanitize to log-safe ASCII so an
	// app name containing a quote/control char can't break the harness's frontApp='...' parser.
	char app[32];
	uint8 namep[32];
	if (!e2e_read_bytes(0x910, namep, sizeof(namep))) {
		g_settled_since = 0;
		return; // unreadable observation cannot carry a readiness dwell
	}
	int len = namep[0];
	if (len > 31)
		len = 31;
	for (int i = 0; i < len; i++)
		app[i] = e2e_log_safe_char(namep[1 + i], NULL);
	app[len] = '\0';

	// Read the complete observation before updating any BOOT/READY/APP latches.
	uint32 front, kind = 0, ticks, mbar, sv = 0;
	char title[64];
	if (!e2e_read_word(0x9d6, 4, &front) ||
	    (front && !e2e_read_field(front, 0x6c, 2, &kind)) ||
	    !e2e_front_window_title(front, title, sizeof(title)) ||
	    !e2e_read_word(0x16a, 4, &ticks) ||
	    !e2e_read_word(0x0baa, 2, &mbar) ||
	    (!g_detected_sysv && !e2e_read_word(0x015a, 2, &sv))) {
		g_settled_since = 0;
		return;
	}
	int modal = front && (int16)kind == 2;

	// [BOOT]: one-shot at the FIRST idle (boot-ready). Kept as a diagnostic; it can fire before the
	// Finder finishes drawing the desktop, so prefer [READY] (below) for "desktop actually usable".
	// menubar= is included here too so its first-idle value can be compared with [READY]'s — if it's
	// already non-zero at first idle, MBarHeight isn't a useful extra readiness discriminator.
	// Guest OS version: SysVersion low-memory global ($015A), BCD-packed (0x0860 = 8.6.0).
	// Read on every idle until non-zero (may not be initialized at first idle).
	if (!g_detected_sysv) {
		if (sv >= 0x0700 && sv <= 0x0fff) {
			g_detected_sysv = sv;
			fprintf(stderr, "[SYSV] osVersion=0x%04X (%d.%d.%d)\n",
			        sv, (sv >> 8) & 0xf, (sv >> 4) & 0xf, sv & 0xf);
			fflush(stderr);
#if defined(__APPLE__) && defined(USE_SDL_VIDEO)
			ns_macosx_notify_guest_os_version((sv >> 8) & 0xf, (sv >> 4) & 0xf, sv & 0xf);
#endif
			ns_boot_phase_mark("sysv_identified");
			PkKtraceMark("SYSV");	// #2847 PK-1 item 6 (no-op unless NS_PK_KTRACE)
			ns_guest_clock_milestone("SYSV");	// #1981: no-op unless NS_GUEST_CLOCK is armed
		}
	}

	if (!g_boot_emitted) {
		g_boot_emitted = true;
		g_boot_idle_emitted = true;	// silence the pre-idle stall probe
		fprintf(stderr, "[BOOT] idle frontApp='%s' modal=%d win=0x%x title='%s' menubar=%u ticks=%u (%.1fs)\n",
		        app, modal, front, title, mbar, ticks, ticks / 60.0);
		fflush(stderr);
		ns_boot_phase_mark("finder_first_idle");
		// Flip the stub-pressure trace (NS_STUB_TRACE) from boot to steady-state at first idle
		// (no-op unless that probe is enabled). See ppc-execute.cpp / MMU-NANOKERNEL-MP-PLAN.md.
		ns_stub_trace_steady();
		// Install the CopyBits-frequency probe (NS_COPYBITS_TRACE) now the System + traps are up.
		copybits_probe_install();
	}

	// [READY]: one-shot when the desktop is SETTLED — the Finder has been seen frontmost at least
	// once (CurApName churns ~6/s under cooperative MT, so a latch beats "currently Finder"), no
	// modal dialog is up, and that has held for a ~2 s dwell. More robust than first-idle, which can
	// fire mid-draw. MBarHeight ($0BAA, the menu-bar height — non-zero once the Finder has drawn its
	// menu bar) is emitted as instrumentation to evaluate folding it into the gate later. NOTE: this
	// fires only while the desktop stays non-modal, so on the benchmark disk it may not fire before a
	// Startup Item (Speedometer) grabs the foreground — that path gates on [APP], not [READY].
	// guest tick the settled condition began (0 = not settled)
	if (strcmp(app, "Finder") == 0)
		g_finder_seen = true;
	bool settled = g_finder_seen && !modal;
	if (!settled)
		g_settled_since = 0;
	else if (g_settled_since == 0)
		g_settled_since = ticks;
	if (!g_ready_emitted && settled && g_settled_since != 0 && (ticks - g_settled_since) >= 120) {
		g_ready_emitted = true;
		g_guest_desktop_ready.store(true, std::memory_order_release);
		fprintf(stderr, "[READY] desktop settled frontApp='%s' menubar=%u modal=%d ticks=%u (%.1fs)\n",
		        app, mbar, modal, ticks, ticks / 60.0);
		/* Wall-clock twin of the line above, on every profile. The text must not
		 * contain the literal "[READY]": SiliconSheep's signal parser and several
		 * tools match that substring anywhere in a line and would count this line
		 * as a second READY. */
		fprintf(stderr, "[READY-WALL] process_wall=%.1fs at READY (READY's own seconds are guest Ticks/60)\n",
		        ns_ready_wall_s());
#if !defined(_WIN32)
		if (ns_rpc_emit_guest_ready)
			ns_rpc_emit_guest_ready((uint32_t)ticks);
#endif
		/* #2927: what the generic illegal-opcode path skipped to READY (default on). */
		if (ns_illegal_opcode_ready)
			ns_illegal_opcode_ready();
		fflush(stderr);
		/* The routine OldWorld repair has no distinct completion alert. Settled
		 * Finder is the first existing semantic proof that its startup check and
		 * modal lifetime ended; close the explicitly named repair-to-Finder ledger
		 * here instead of guessing from a transient WindowList observation. */
		disk_repair_phase_finish_at_finder(ticks);
		ns_boot_phase_mark("finder_settled");
		ns_guest_clock_milestone("READY");	// #1981: no-op unless NS_GUEST_CLOCK is armed
		ns_icount_report("READY");		// #1951: CPU thread, so the counts are exact here
		ns_ready_cpu_receipt();		// #2871: NS_READY_CPU=1 CPU-to-READY receipt (default off)
		/* Report on this CPU-thread semantic boundary, outside NS_READY_CPU's
		 * opt-in work counters. Force Stop can bypass the ordinary exit report,
		 * so an enabled-but-unmatched startup patch must be visible here too.
		 * Weak because other engines and the ROM harness need not own this hook. */
		if (ppc_jit_aarch64_startup_optimization_report)
			ppc_jit_aarch64_startup_optimization_report("ready");
		ns_ct_report_ready();		// #2927 WP2: NS_CONTRACT_TRIPWIRE=1 table (default off)
		ns_wp3_phase::emit(ns_wp3_phase::Event::ready);
		ns_wp3_line_witness::emit("ready");
		/* #3258: the host-irq latch counters at READY as well as exit, so the
		 * WP3 stage 4 question (host_only to READY vs to exit) is read from one
		 * boot. Silent unless NS_NW_HOST_IRQ armed the source, as at exit. */
		{
			char hirq_stats[160];
			if (SheepExcHostIrqFormatStats &&
			    SheepExcHostIrqFormatStats(hirq_stats, sizeof(hirq_stats)))
				fprintf(stderr, "[EXC] host-irq: phase=ready %s\n", hirq_stats);
		}
#if EMULATED_PPC
		wp4_ext_trial::phase(wp4_ext_trial::Phase::desktop);
#endif
		ns_wp3_bridge::emit(ns_wp3_bridge::Event::ready);
	}

	// [APP]: emit on frontmost-app change, front-window MODAL change, or front-window TITLE change.
	//  - App changes let the harness wait for an app to launch (Speedometer from Startup Items).
	//    CurApName churns among background extensions under cooperative multitasking (~6/s of
	//    noise), so pure app-name emits are rate-limited (~0.5s).
	//  - Modal + title changes are emitted immediately (meaningful): the title distinguishes the
	//    important dialogs (e.g. Speedometer's "All Done!" = the benchmark-finished hook, vs its
	//    untitled splash/registration/"choose a disk" dialogs, which all reuse ONE window so they're
	//    NOT individually distinguishable — see docs). win=/title= are instrumentation.
	//    NOTE: we deliberately do NOT trigger on the front-window POINTER changing — under
	//    cooperative multitasking the frontmost window oscillates among background extensions every
	//    frame, which floods the log without adding signal.
	bool app_changed = (strcmp(app, g_last_app) != 0);
	bool modal_changed = (modal != g_last_modal);
	bool title_changed = (strcmp(title, g_last_title) != 0);
	// Skip transient junk frames (garbage front-window title = a background-extension pseudo-window
	// momentarily frontmost). This suppresses the cooperative-multitasking churn that otherwise
	// floods the log, leaving the real foreground states (Finder 'Desktop', Speedometer dialogs).
	if (app_changed || modal_changed || title_changed) {
		NSATIRepaintLedgerMarkAppState(app, title, front, ticks);
		if (modal_changed || title_changed || (ticks - g_last_app_emit) >= 30) {	// 0.5s debounce on app churn
			fprintf(stderr, "[APP] frontApp='%s' modal=%d win=0x%x title='%s' ticks=%u\n",
			        app, modal, front, title, ticks);
			fflush(stderr);
			g_last_app_emit = ticks;
#if EMULATED_PPC
			wp4_ext_trial::foreground_app(app);
#endif
		}
		strncpy(g_last_app, app, sizeof(g_last_app) - 1);
		g_last_app[sizeof(g_last_app) - 1] = '\0';
		strncpy(g_last_title, title, sizeof(g_last_title) - 1);
		g_last_title[sizeof(g_last_title) - 1] = '\0';
		g_last_modal = modal;
	}
}


// Boot-stall watchdog (diagnostic). Problem it solves: when the guest wedges at an early-boot
// busy loop — an alert, a blocked delay, a hang, or a sad-Mac — the log shows a burst of JIT
// compilation (~0.2s) and then goes
// SILENT, because every higher-level signal we have ([BOOT]/[APP] modal, [SYSV], [READY]) rides
// the idle hook (SynchIdleTime), which only fires once the guest reaches Process-Manager idle —
// which a wedged guest never does. The operator is left staring at a GUI screen the log can't see
// (see memory gui-outcomes-not-in-log). A pre-System screen has WindowList(0x9D6) equal to
// 0xffffffff, so the Toolbox cannot name it via low memory. The same observable shape can also be
// an ordinary TickCount delay whose producer stopped; #436 measured exactly that at v02.13
// `_Delay(8)`. The watchdog therefore reports the shape and leaves the cause unclassified: blocks
// keep executing while no new blocks compile and idle is never reached.
//
// So this is a WATCHDOG, not a namer: driven by the host-side JIT heartbeat (ppc-cpu.cpp), which
// keeps ticking all through the wedge (16k+ [HB] lines were emitted during that 9.2.1 screen). It
// raises a loud [ALARM] the moment that shape is confirmed, then re-states it every ~30s so a
// `tail` of the log always shows the live stalled state instead of silence.
//
// FALSE-POSITIVE SAFETY (cf. CLAUDE.md "comp frozen ≠ hang"): that caution is about POST-boot
// steady-state HOT-PC sampling. This watchdog is scoped strictly PRE-IDLE and self-disarms the
// instant [BOOT] idle fires (g_boot_idle_emitted) — a healthy boot reaches idle in ~10s, well
// before the alarm threshold, so it never trips. It also re-arms whenever compilation resumes
// (comp increases), so a legitimate brief cached-loop phase that then proceeds won't alarm. The
// alarm requires: pre-idle AND comp flat for >= stall window AND still spinning fast, after a
// grace period for normal early-boot compilation. Threshold tunable via NS_BOOT_STALL_SECS
// (default 15s total; "0" disables the watchdog).
static void power_receipt_heartbeat(void);	// #2502, defined with the shutdown machine

extern "C" void ns_boot_stall_check(double now_s, unsigned compiled, double rate_mhz)
{
	/* #2502: before the post-idle early return -- a Power request always comes after idle. */
	power_receipt_heartbeat();
	static bool     s_alarmed = false;
	static bool     s_recovery_logged = false;

	if (g_boot_idle_emitted) {
		// Idle reached — healthy; [APP] owns dialog reporting now. If we had alarmed (a slow
		// medium that crossed the threshold but then DID boot), retract once so a false [ALARM]
		// is self-correcting in the log rather than sitting there permanently.
		if (s_alarmed && !s_recovery_logged) {
			s_recovery_logged = true;
			fprintf(stderr, "[RECOVERED] boot reached idle at %.1fs — the earlier [ALARM] was a "
			        "slow boot, not a dead-end (consider raising NS_BOOT_STALL_SECS)\n", now_s);
			fflush(stderr);
		}
		return;
	}

	static int    s_threshold = -1;		// total seconds of stall before alarming (env-tunable)
	static double s_grace = 8.0;		// don't judge before this — early boot legitimately compiles
	if (s_threshold < 0) {
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
		const char *e = getenv("NS_BOOT_STALL_SECS");
		s_threshold = (e && *e) ? atoi(e) : 15;
#else
		s_threshold = 0;
#endif
	}
	if (s_threshold == 0)
		return;					// watchdog disabled

	static unsigned s_last_comp = 0;
	static double   s_comp_progress_t = -1.0;	// last time a NEW block compiled
	static double   s_last_restate = 0.0;
	if (s_comp_progress_t < 0.0) { s_last_comp = compiled; s_comp_progress_t = now_s; }

	if (compiled != s_last_comp) {		// compilation progressed -> re-arm
		s_last_comp = compiled;
		s_comp_progress_t = now_s;
		s_alarmed = false;
	}

	double quiet = now_s - s_comp_progress_t;	// seconds since the last new block compiled
	// "Executing but not progressing": any non-trivial block rate. The threshold is deliberately low
	// (0.01M/s) — the real false-positive guard is the pre-idle scoping + self-disarm at [BOOT] idle,
	// NOT the rate. A higher gate (1M/s) caught a fast DSAlert loop but MISSED a slow interrupt-idle
	// wedge (e.g. a parcels nanokernel idling at ~0.1M/s
	// with no 68k OS to run — observed 2026-06-08). >0.01 still excludes a truly-dead/starved process.
	bool spinning = rate_mhz > 0.01;
	bool stalled = (now_s >= s_grace) && (quiet >= (double)s_threshold - s_grace) && spinning;

	// Best-effort name the front screen — works only if the WindowManager is up (later dialogs:
	// disk-repair prompt, "rebuild desktop?"); for the pre-System DSAlert case win reads 0xffffffff.
	uint32 front = ReadMacInt32(0x9d6);		// WindowList head
	bool wm_up = front != 0 && front != 0xffffffff && guest_ptr_ok(front);
	char title[64] = { 0 };
	if (wm_up)
		e2e_front_window_title(front, title, sizeof(title));

	if (stalled && !s_alarmed) {
		s_alarmed = true;
		s_last_restate = now_s;
		fprintf(stderr, "[ALARM] boot stalled at %.1fs: no new blocks for %.0fs, guest NOT idle, "
		        "still spinning %.0fM/s -> pre-idle busy loop (cause unclassified). %s\n",
		        now_s, quiet, rate_mhz,
		        wm_up ? "Front window/dialog title='" : "WindowManager not up; capture the "
		                "pre-System screen and measure the blocked task's real wait.");
		if (wm_up)
			fprintf(stderr, "         title='%s'\n", title);
		fflush(stderr);
	} else if (s_alarmed && (now_s - s_last_restate) >= 30.0) {
		s_last_restate = now_s;			// keep the log alive instead of going silent
		fprintf(stderr, "[STALL] still wedged at %.1fs (no new blocks for %.0fs, %.0fM/s, pre-idle)\n",
		        now_s, quiet, rate_mhz);
		fflush(stderr);
	}
}


// E2E harness clean-shutdown trigger. When the host requests shutdown (SIGUSR1 ->
// host_shutdown_requested), inject the ADB Power key — the same call the SDL window-close handler
// uses (video_sdl3.cpp). The guest routes the power key to the Shutdown Manager, which runs the
// REAL shutdown (procs + flush/unmount volumes) then powers off -> patched PowerOff() ->
// OP_POWEROFF -> "Shutdown complete." -> clean exit. Posting an event (vs re-entering via
// Execute68kTrap) is non-reentrant: the guest shuts down from its own top-level event loop.
//
// Sequence (driven across idle-hook cycles, each >= ~1 VBL apart; the idle hook is the
// SynchIdleTime ROM patch installed in rom_patches.cpp). #1187 found this patch's legacy
// pattern matcher there does not recognize the NewWorld JSR-based trap shape, but that does
// NOT mean this sequence never runs on NewWorld: an admitted NewWorld ROM's sealed cutover
// installs the same OP_IDLE_TIME service seam via its own independent site
// (rom_compat_plan.hpp, "patch68k-idle-time") — directly verified live on an admitted v02.27
// NewWorld boot. Only a genuinely unadmitted NewWorld ROM (no sealed-cutover fallback) whose
// legacy pattern also misses would actually lack this hook.
//   1. ADB Power key down, hold a few cycles, up -> Mac OS raises the "Shut Down / Restart / Sleep"
//      confirmation dialog (verified on Mac OS 8.6, 9.0.4 OldWorld, and 9.2.1 NewWorld/admitted).
//   2. WAIT for a live enabled action button across 30 guest TickCount ticks, then press Return
//      -> activates the now-live default "Shut Down" button -> the OS runs its real shutdown ->
//      (procs + flush/unmount) ->
//      patched PowerOff() -> OP_POWEROFF -> "Shutdown complete." -> clean exit.
//   3. if the dialog is still up shortly after, the keystroke didn't take -> RESEND the Return.
// This is self-correcting (gate on the dialog + resend), mirroring the Python harness's _drive_until,
// rather than pressing Return blindly after a fixed delay. Return's Mac key code is 0x24, Power 0x7f.
// Posting events (vs Execute68kTrap) is non-reentrant: the guest acts from its own modal event loop.
//
// #447: the same machine also drives the authentic Restart path, so the phase state moved to file
// scope and is re-armed per boot generation by e2e_reset_shutdown_state(). s_action_kind selects the
// button ('R' = Restart, Return = the default Shut Down); nothing else about the sequence differs.
static int s_shutdown_phase = 0;
static int s_shutdown_counter = 0;
/* #2082: CurApName ($0910, Pascal Str31) of the process whose dialog is settling. */
static uint8 s_dialog_owner[32];
static uint32 s_settle_foreign = 0;
static int s_returns_sent = 0;
static int s_action_kind = 0; // 0 = shutdown (Return), 1 = restart ('R')
static ns_shutdown::Dwell s_dialog_dwell;
// Post-confirm quiesce dwell in PH_DONE: once the guest runs modal-free for 60
// guest ticks (~1s) without acknowledging OP_POWEROFF/RESET (e.g. user clicked
// Cancel on an app's Save dialog), allow a future EXPLICIT host request to
// start a fresh attempt while never auto-retrying on our own.
static bool s_done_dwell_active = false;
static uint32 s_done_dwell_start = 0;
static bool s_done_quiesced = false;

/* #2560: quiet shutdown gate (default-on, opt-out via NS_QUIET_SHUTDOWN=0).
 *
 * WHY: When automated host shutdown/restart delivers the ADB Power key (0x7f),
 * Mac OS 9 displays its modal confirmation ALRT dialog and plays Sound 1
 * ("Simple Beep") via native AWACS. Real physical Macs shut down silently via
 * Finder "Special -> Shut Down", but the host-injected Power key takes the Power-key
 * dialog route which beeps. Muting host audio while this modal dialog is active
 * provides a clean, silent shutdown matching the physical Mac experience.
 *
 * CONTRACT:
 * - Engages by calling audio_set_host_quiet(true) upon entering PH_HOLD_POWER from
 *   host request. This is a host-output-only silence, NOT the guest's main mute:
 *   the guest's Sound Manager mute (audio_set_main_mute) is read back by the guest,
 *   so using it would show "muted" in a Sound control panel during the dialog and
 *   cleanup would overwrite a mute the user set themselves.
 * - Enabled by default; setting NS_QUIET_SHUTDOWN=0 opts out (preserves guest beep).
 * - Must clean up: if the dialog is cancelled or cleared without powering down,
 *   or paused at modal for manual input (PH_PAUSED), or upon warm reset/re-entry,
 *   audio_set_host_quiet(false) is called to restore audio.
 * - Deliberate limit: this only mutes the host audio output during the automated
 *   Power-key dialog lifecycle. It does not alter guest sound preferences, PRAM,
 *   or Sound Manager trap states.
 */
static bool s_quiet_shutdown_muted = false;

static bool is_quiet_shutdown_enabled(void)
{
	const char *e = getenv("NS_QUIET_SHUTDOWN");
	if (e && strcmp(e, "0") == 0)
		return false;
	return true;
}

static void quiet_shutdown_engage(void)
{
	if (is_quiet_shutdown_enabled()) {
		audio_set_host_quiet(true);
		s_quiet_shutdown_muted = true;
		fprintf(stderr, "[BOOT] quiet shutdown: audio output muted for Power-key dialog\n");
		fflush(stderr);
	}
}

static void quiet_shutdown_cleanup(void)
{
	if (s_quiet_shutdown_muted) {
		audio_set_host_quiet(false);
		s_quiet_shutdown_muted = false;
	}
}

static void power_receipt_reset(void);

// State cleanup is also used when an explicit pre-confirm retry supersedes an
// attempt. That retry still owns the pending signal intent until admission.
static void e2e_clear_shutdown_state(void)
{
	quiet_shutdown_cleanup();
	power_receipt_reset();
	s_shutdown_phase = 0;
	s_shutdown_counter = 0;
	s_returns_sent = 0;
	s_action_kind = 0;
	memset(s_dialog_owner, 0, sizeof(s_dialog_owner));
	s_settle_foreign = 0;
	s_dialog_dwell.reset();
	s_done_dwell_active = false;
	s_done_dwell_start = 0;
	s_done_quiesced = false;
}

static void e2e_reset_shutdown_state(void)
{
	// Retire intent belonging to an active old generation, including requests
	// queued during flush/confirmation. Initial boot may already have a queued
	// host request while this machine is idle; preserve that request.
	if (s_shutdown_phase != 0) {
		if (host_restart_requested || host_shutdown_requested) {
			fprintf(stderr, "[BOOT] queued host power request retired on generation reset phase=%d\n",
			        s_shutdown_phase);
			fflush(stderr);
		}
		host_restart_requested = 0;
		host_shutdown_requested = 0;
	}
	e2e_clear_shutdown_state();
}

// Is the host shutdown/restart machine dormant? The repair confirmer must not send Return
// while that machine is driving its own dialog, or the two race for one keystroke.
bool e2e_shutdown_idle(void)
{
	return s_shutdown_phase == 0;   // PH_IDLE
}

/* #2502: [POWER-RECEIPT] -- observation-only record of the guest state that decides whether
 * the host Power key becomes a Shut Down dialog or a debugger NMI.
 *
 * Technical: on ADB Macs, Command+Power is the "programmer's interrupt". The ROM's level-7
 * entry (v02.27/v02.28 500049ca) does `bset #7,$C2C` and raises SysError 13; with no
 * debugger installed (MacJmp [$120] == 0) the DS handler enters the ROM's MicroBug at
 * 50004db2, which runs `clr.w $AF0` and spins in GetOSEvent(keyDownMask) at 50004e0a. In
 * that state the guest never calls SynchIdleTime again, so the state machine below cannot
 * advance and the harness only sees "no dialog". This receipt reads KeyMap [$174..$183],
 * the SysError flag [$BFF], the NMI latch [$C2C], DSErrCode [$AF0], MacJmp [$120] and the
 * SysError save area PC/SR [$C70]/[$C74] at the request and then from the JIT heartbeat
 * (which keeps running while the 68k side is parked) at +20/+40/+60/+80 s while the
 * machine is still waiting for the dialog.
 *
 * Plain terms: a stuck Command key turned the harness's Power press into the built-in
 * debugger prompt (#2502 RAM image), DSErrCode had already been cleared, and the run was
 * reported as a generic stall. This makes the log say so.
 *
 * Limits, so a later edit does not widen them: it never writes guest state. verdict=
 * microbug-nmi requires the NMI latch AND the SysError flag AND MacJmp == 0; that is the
 * ROM path decoded on v02.27/v02.28 only. r24_microbug is a heartbeat SAMPLE of the DR 68k
 * PC against the MicroBug code range [50004db2,50004eb4) on those ROMs; a 0 there is not
 * evidence against MicroBug (the sampled PC is usually inside GetOSEvent). The heartbeat
 * half is blind when NS_JIT_NO_HEARTBEAT is set or the guest runs without the JIT, and it
 * does not identify why Command was held. */
extern "C" uint32_t ns_m18_guest_pc_68k(void);
static double s_power_request_t = -1.0;	// monotonic seconds of the pending host request
static int s_power_receipts_after = 0;

/* Guest KeyMap (virtual key code) -> ADB raw modifier, see power_receipt(). */
struct PowerModifier { uint8 virt; int adb_modifier; const char *name; };
static const PowerModifier k_power_modifiers[] = {
	{0x37, ADB_MODIFIER_COMMAND, "cmd"},
	{0x38, ADB_MODIFIER_SHIFT_LEFT, "shift"},
	{0x39, ADB_MODIFIER_CAPS_LOCK, "caps"},
	{0x3a, ADB_MODIFIER_OPTION_LEFT, "opt"},
	{0x3b, ADB_MODIFIER_CONTROL_LEFT, "ctrl"},
	{0x3c, ADB_MODIFIER_SHIFT_RIGHT, "rshift"},
	{0x3d, ADB_MODIFIER_OPTION_RIGHT, "ropt"},
	{0x3e, ADB_MODIFIER_CONTROL_RIGHT, "rctrl"},
};

static double power_receipt_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static bool power_receipt(const char *when)	// true when verdict=microbug-nmi
{
	const double age = s_power_request_t >= 0.0 ? power_receipt_now() - s_power_request_t : 0.0;
	const uint32 r24 = ns_m18_guest_pc_68k();
	uint8 km[16];
	uint32 bff = 0, c2c = 0, af0 = 0, macjmp = 0, save_pc = 0, save_sr = 0;
	if (!e2e_read_bytes(0x174, km, sizeof km) || !e2e_read_word(0xbff, 1, &bff) ||
	    !e2e_read_word(0xc2c, 1, &c2c) || !e2e_read_word(0xaf0, 2, &af0) ||
	    !e2e_read_word(0x120, 4, &macjmp) || !e2e_read_word(0xc70, 4, &save_pc) ||
	    !e2e_read_word(0xc74, 2, &save_sr)) {
		fprintf(stderr, "[POWER-RECEIPT] when=%s kind=%s t=+%.1fs phase=%d UNMEASURED: "
		        "guest low-memory read refused r24=%08x\n", when,
		        s_action_kind ? "restart" : "shutdown", age, s_shutdown_phase, (unsigned)r24);
		fflush(stderr);
		return false;
	}
	char kmhex[40];
	int o = 0;
	for (int i = 0; i < 16; i++)
		o += snprintf(kmhex + o, sizeof kmhex - o, "%02x", km[i]);
	/* Held modifiers. The guest KeyMap is indexed by Mac VIRTUAL key code, which is not the
	 * ADB raw code ADBKeyDown() takes: Control is virtual 0x3B but raw 0x36, the right-hand
	 * modifiers are virtual 0x3C-0x3E but raw 0x7B-0x7D, and virtual 0x7B-0x7E are the
	 * arrows (raw 0x3B-0x3E). VERIFIED on a 10-19 golden run whose ADB ring overflowed on
	 * the raw 0x3C/0x3D (Right/Down arrow) key-ups: KeyMap byte 15 read 0x30, i.e. virtual
	 * 0x7C/0x7D held. Bit for virtual code v is byte v>>3, bit (v&7) (Command 0x37 is byte 6
	 * = 0x80 on the rep1 image, with cmdKey in the event record). */
	char mods[64] = "none";
	int mo = 0;
	for (const PowerModifier &pm : k_power_modifiers) {
		if (km[pm.virt >> 3] & (1 << (pm.virt & 7)))
			mo += snprintf(mods + mo, sizeof mods - mo, "%s%s", mo ? "," : "", pm.name);
	}
	const bool nmi_latched = (c2c & 0x80) && (bff & 0x80);
	const bool r24_microbug = r24 >= 0x50004db2u && r24 < 0x50004eb4u;
	const char *verdict = !nmi_latched ? "none" : (macjmp == 0 ? "microbug-nmi" : "nmi-debugger");
	/* #2502 post-confirm stall: who owns the machine. FrontWindow [$9D6] and CurApName
	 * [$910] (Str31) are the same cells the shutdown machine reads; they are appended AFTER
	 * verdict= so the harness regex that keys on verdict= is unchanged. A refused read prints
	 * fw=UNREAD / app=UNREAD rather than a zero that would look like "no window". The name is
	 * the CURRENT process under cooperative multitasking, not necessarily the dialog owner. */
	char fwtxt[16] = "UNREAD", app[40] = "UNREAD";
	uint32 fw = 0;
	if (e2e_read_word(0x9d6, 4, &fw))
		snprintf(fwtxt, sizeof fwtxt, "%08x", (unsigned)fw);
	uint8 apname[32];
	if (e2e_read_bytes(0x910, apname, sizeof apname) && apname[0] <= 31) {
		int n = 0;
		for (int i = 1; i <= apname[0] && n < (int)sizeof app - 1; i++)
			app[n++] = (apname[i] >= 0x20 && apname[i] < 0x7f && apname[i] != '\'')
			           ? (char)apname[i] : '?';
		app[n] = 0;
	}
	fprintf(stderr, "[POWER-RECEIPT] when=%s kind=%s t=+%.1fs phase=%d KeyMap=%s mods=%s "
	        "BFF=%02x C2C=%02x AF0=%04x MacJmp=%08x SysErrPC=%08x SysErrSR=%04x r24=%08x "
	        "r24_microbug=%d verdict=%s fw=%s app='%s'\n",
	        when, s_action_kind ? "restart" : "shutdown", age, s_shutdown_phase, kmhex, mods,
	        (unsigned)bff, (unsigned)c2c, (unsigned)af0, (unsigned)macjmp, (unsigned)save_pc,
	        (unsigned)save_sr, (unsigned)r24, r24_microbug ? 1 : 0, verdict, fwtxt, app);
	fflush(stderr);
	return nmi_latched && macjmp == 0;
}

/* #2502 post-confirm stall capture. After the action key is sent the machine waits for the
 * guest's own OP_POWEROFF/RESET; a golden boundary on 2026-10-20 stayed there for 60+ s with
 * no receipt between "confirming" and the harness kill. These add (a) heartbeat receipts at
 * confirm+20 s and then every 30 s while the machine is still in PH_VERIFY/PH_DONE, at most
 * eight, and (b) one receipt at process exit when a host request was never acknowledged, so
 * a harness timeout's SIGTERM drain records the final guest state.
 *
 * Plain terms: a shutdown that hangs after the dialog closed now leaves the same KeyMap /
 * SysError / front-app snapshot in the log as one that hangs before it.
 *
 * Limits: observation only (never writes guest state). A passing shutdown (ack within 20 s)
 * prints none of these. The exit receipt is silent after an acknowledged POWERDOWN/RESET and
 * runs at most once: Quit() calls it while guest RAM is still mapped (it releases RAM before
 * libc's atexit chain), and the NS_TERM_DUMP drain reaches it through the exit-dump
 * registry. A SIGKILL, or an exit path that is neither of those, prints nothing; its absence
 * is UNPRINTED, not "no stall". */
static double s_power_confirm_t = -1.0;
static int s_power_confirm_receipts = 0;
static bool s_power_request_seen = false;
static bool s_power_exit_receipt_done = false;

extern "C" void ns_power_receipt_at_exit(const char *why)
{
	if (s_power_exit_receipt_done)
		return;
	s_power_exit_receipt_done = true;	// claimed first: Quit() and atexit never both read
	if (!s_power_request_seen || s_power_request_t < 0.0 || power_off_requested || restart_requested)
		return;
	char when[32];
	snprintf(when, sizeof when, "exit-%s", why ? why : "unknown");
	power_receipt(when);
}

static void power_receipt_exit_dump(void)
{
	ns_power_receipt_at_exit("atexit");
}

static void power_receipt_reset(void)
{
	s_power_request_t = -1.0;
	s_power_receipts_after = 0;
	s_power_confirm_t = -1.0;
	s_power_confirm_receipts = 0;
}

static void power_receipt_begin(void)
{
	s_power_request_t = power_receipt_now();
	s_power_receipts_after = 0;
	s_power_confirm_t = -1.0;
	if (!s_power_request_seen) {
		s_power_request_seen = true;
		/* Registered at the first request, i.e. after NSExitDumpBarrier(), so libc runs it
		 * before [DUMP-DONE] on the NS_TERM_DUMP drain and before exit_ramdump (LIFO). */
		NSExitDumpRegisterNamed("power_receipt_exit", power_receipt_exit_dump);
	}
	power_receipt("request");
}

static void power_receipt_confirmed(void)
{
	s_power_confirm_t = power_receipt_now();
	s_power_confirm_receipts = 0;
}

/* #2502 mitigation: release any modifier the guest believes is held before the host Power
 * key goes down.
 *
 * Technical: Command+Power is the ADB programmer's interrupt (SysError 13 -> ROM MicroBug
 * when no debugger is installed). The #2502 RAM image shows Command held in the guest
 * KeyMap at the stalled press, and the [POWER-RECEIPT] above records the same thing in
 * the log. Sending the key-up through the same ADB path as the Power key keeps their
 * order: the guest's keyboard driver sees the release before the press.
 *
 * Plain terms: this is what a person does -- lift their fingers before pressing Power --
 * so a key the guest wrongly thinks is down cannot turn Shut Down into the debugger.
 *
 * Limits: it acts only on the modifiers the guest KeyMap shows held at the request, only
 * through ADBKeyUp, and it always logs the codes it released, so the underlying lost
 * key-up stays visible in every run that needed it. Caps Lock (0x39) is a latching toggle
 * and is left alone. It does not find or fix why the key-up was lost, and it does not
 * retry or extend the harness's shutdown bound. A refused KeyMap read releases nothing. */
static void power_release_held_modifiers(void)
{
	uint8 km[16];
	if (!e2e_read_bytes(0x174, km, sizeof km)) {
		fprintf(stderr, "[POWER-RECEIPT] modifier-release UNMEASURED: KeyMap read refused; "
		        "nothing released\n");
		fflush(stderr);
		return;
	}
	/* KeyMap is read by VIRTUAL code and released by ADB RAW code (k_power_modifiers):
	 * Control is virtual 0x3B but raw 0x36, right-hand modifiers raw 0x7B-0x7D. Releasing
	 * by the KeyMap index would send arrow-key edges instead. */
	char codes[96];
	int o = 0;
	for (const PowerModifier &pm : k_power_modifiers) {
		if (pm.adb_modifier == ADB_MODIFIER_CAPS_LOCK)
			continue;
		if (!(km[pm.virt >> 3] & (1 << (pm.virt & 7))))
			continue;
		const int raw = ADBModifierKeycode(pm.adb_modifier);
		if (raw < 0)
			continue;
		ADBKeyUp(raw);
		o += snprintf(codes + o, sizeof codes - o, "%s%s(raw=%02x)", o ? "," : "",
		              pm.name, raw);
	}
	if (o) {
		fprintf(stderr, "[POWER-RECEIPT] modifier-release keys=%s source=guest-KeyMap "
		        "(#2502 mitigation: key-up sent before Power; the lost key-up itself is "
		        "not fixed by this)\n", codes);
		fflush(stderr);
	}
}

/* Called from the JIT heartbeat (ns_boot_stall_check) on the CPU thread. Phases 1 and 2 are
 * PH_HOLD_POWER and PH_WAIT_DIALOG in e2e_check_host_shutdown(): the request is pending and
 * no actionable dialog has been seen. Bounded to four lines per request. */
static void power_receipt_heartbeat(void)
{
	/* #2502 post-confirm half: PH_VERIFY (5) and PH_DONE (6) of e2e_check_host_shutdown(),
	 * i.e. the action key went out and OP_POWEROFF/RESET has not arrived. Any other phase
	 * (a re-send went back to PH_WAIT_DIALOG, or the machine reset) ends this schedule. */
	if (s_power_confirm_t >= 0.0) {
		if (s_shutdown_phase != 5 && s_shutdown_phase != 6) {
			s_power_confirm_t = -1.0;
		} else if (s_power_confirm_receipts < 8) {
			const double since = power_receipt_now() - s_power_confirm_t;
			const double due = 20.0 + 30.0 * s_power_confirm_receipts;
			if (since >= due) {
				char when[32];
				snprintf(when, sizeof when, "confirmed+%ds", (int)due);
				s_power_confirm_receipts++;
				power_receipt(when);
			}
		}
	}
	if (s_shutdown_phase == 0) {
		s_power_request_t = -1.0;
		s_power_receipts_after = 0;
		return;
	}
	if (s_power_request_t < 0.0 || s_power_receipts_after >= 4)
		return;
	if (s_shutdown_phase != 1 && s_shutdown_phase != 2) {
		// End only the waiting schedule while this attempt stays active.
		// Confirmed and exit receipts still measure elapsed time from
		// this same request.
		s_power_receipts_after = 4;
		return;
	}
	const double due = 20.0 * (s_power_receipts_after + 1);
	if (power_receipt_now() - s_power_request_t < due)
		return;
	s_power_receipts_after++;
	char when[24];
	snprintf(when, sizeof when, "waiting+%ds", (int)due);
	/* #2502 + #2561: in MicroBug the dialog will never come, so nothing reaches the
	 * cleanup branches; give the host its audio back. Host-only: the guest is not
	 * touched, the wait and its failure verdict are unchanged. */
	if (power_receipt(when) && s_quiet_shutdown_muted) {
		quiet_shutdown_cleanup();
		fprintf(stderr, "[POWER-RECEIPT] microbug-nmi: host quiet released (#2561)\n");
		fflush(stderr);
	}
}

static void wp3_observe_shutdown_action(const ns_shutdown::Target &target, unsigned attempt)
{
	static const bool ui_auth = []() {
		const char *value = getenv("NS_UI_AUTH");
		return value && strcmp(value, "1") == 0;
	}();
	if (!ns_ct_on() && !ui_auth) return;

	// The existing dwell already copied the owner-checked default ControlRecord.
	// Use its exact Pascal title on the pinned English arm. This anchors Return
	// dispatch only: a later absent WindowList cannot authenticate dismissal.
	const char title[] = "Shut Down";
	const uint8 *pascal = target.action_control.bytes + 40;
	const bool expected = pascal[0] == sizeof(title) - 1 &&
	                      memcmp(pascal + 1, title, sizeof(title) - 1) == 0;
	ns_wp3_phase::emit_shutdown_action(attempt, target.window, target.action_control.handle, expected);
	if (ui_auth) {
		fprintf(stderr, "[BOOT] WP3 shutdown-action pid=%ld actionAttempt=%u targetWindow=%08x "
		        "targetControl=%08x status=%s\n", (long)getpid(), attempt, target.window,
		        target.action_control.handle, expected ? "qualified" : "unexpected-action-title");
		fflush(stderr);
	}
}

/* A host power request to a guest that sleeps, or that has just woken.
 *
 * WHY: Mac OS 9.2.2 does nothing with the Power key while it sleeps, and the press does not
 * wake it. For 8 s after it wakes (480 Ticks) its Power-key handler discards one press,
 * because on a real Mac that press is the one that woke it. This machine presses the key
 * once per request, so a request in either state was lost: no dialog, and the Mac kept
 * running. So wake the guest first, and press when it listens again.
 *
 * Bounds: returns true to keep the request pending, for at most 25 s after the request;
 * then the key is pressed as before, whether the guest woke or not (a guest that did not
 * enable USB remote wake cannot be woken here). Both times are guest time: that clock
 * stands still while this process is stopped or the host sleeps. With the host's clock for
 * the 25 s, such a stop used them up and the key came too early again.
 * The sleep is read from the USB controller, so a guest without it is never held back.
 * This sends no key and writes no guest memory. It does not cover a Power key that the
 * user or the window's close box presses. */
extern uint64_t vclk_guest_now_ns(void *);	// main_unix.cpp; the clock the USB controller uses
static double s_power_wake_t = -1.0;	// start of the wait in guest time, -1 = no wait
static bool power_request_waits_for_wake(void)
{
	static const uint64 settle_ns = 10000000000ull;	// the 8 s above, with a margin
	static const double give_up_s = 25.0;
	const bool awake = newworld_wake_guest(settle_ns);
	const double now = vclk_guest_now_ns(NULL) * 1e-9;
	if (!awake && s_power_wake_t < 0.0) {
		s_power_wake_t = now;
		fprintf(stderr, "[BOOT] host power request: guest sleeps or has just woken; "
		        "waking it before the Power key\n");
		fflush(stderr);
	}
	if (!awake && now - s_power_wake_t < give_up_s)
		return true;
	if (s_power_wake_t >= 0.0) {
		fprintf(stderr, "[BOOT] host power request: guest %s after %.1f s\n",
		        awake ? "ready" : "not ready", now - s_power_wake_t);
		fflush(stderr);
	}
	s_power_wake_t = -1.0;
	return false;
}

static void e2e_check_host_shutdown(void)
{
	enum {
		PH_IDLE, PH_HOLD_POWER, PH_WAIT_DIALOG, PH_SETTLE_DIALOG,
		PH_PAUSED, PH_VERIFY, PH_DONE
	};

	/* #1126/#1128: split the guest half of the Power-key path.
	 *
	 * It is established that the key reaches the guest -- both ADB edges are delivered, and
	 * because Cuda autopoll cannot deliver packet N+1 until the guest drains packet N, the
	 * up-edge delivery proves the guest's ISR drained the down packet. What is NOT known is
	 * whether the guest's KEYBOARD DRIVER then processed it. That is the split:
	 *
	 *   KeyMap shows the key   -> the driver ran; the loss is downstream (event posting,
	 *                             Process Manager, Finder) and the ADB path is exonerated.
	 *   KeyMap never shows it  -> the loss is at or below completion dispatch, inside the
	 *                             guest's own service routine.
	 *
	 * KeyMap ($174) is dumped RAW, all 16 bytes, and the event queue header ($14a) with it.
	 * Deliberately no bit-masking: this repo has twice paid for a mechanism built on an
	 * assumed field layout, so the raw bytes go in the log and the reader does the decoding
	 * against a verified layout. CurApName ($910) identifies who would consume the event.
	 * Observation only -- never writes guest state. Gated by NS_ADB_KEY_TRACE. */
	/* POINT SAMPLES FAILED THEIR POSITIVE CONTROL. Sampling KeyMap/EvtQ at two instants read
	 * all-zero on a PASSING run -- one that demonstrably raised the dialog and shut down -- so
	 * the instrument could not distinguish "never happened" from "happened between samples".
	 * Both fields are transient: the guest consumes a posted event within an idle cycle or two.
	 * So accumulate across the whole shutdown window instead, and report whether either field
	 * was EVER non-zero. A run where nothing is ever seen while the dialog appears means the
	 * Power key does not travel this path at all, which is itself the answer. */
	static unsigned kp_keymap_hits = 0, kp_evtq_hits = 0, kp_samples = 0;
	static uint32 kp_vec_first = 0, kp_vec_last = 0;
	static unsigned kp_vec_changed = 0;
	static uint8 kp_keymap_seen[16] = {0};
	auto keypath_accumulate = []() {
		static int on = -1;
		if (on < 0) {
			const char *e = getenv("NS_ADB_KEY_TRACE");
			on = (e && *e && *e != '0') ? 1 : 0;
		}
		if (!on)
			return;
		kp_samples++;
		bool any = false;
		uint8 km_bytes[16] = {};
		if (e2e_read_bytes(0x174, km_bytes, sizeof(km_bytes))) {
			for (int i = 0; i < 16; i++) {
				if (km_bytes[i]) { any = true; kp_keymap_seen[i] |= km_bytes[i]; }
			}
		}
		if (any)
			kp_keymap_hits++;
		uint32 qhead = 0, qtail = 0;
		if (e2e_read_word(0x14a + 2, 4, &qhead) && e2e_read_word(0x14a + 6, 4, &qtail) &&
		    (qhead || qtail))
			kp_evtq_hits++;
		/* The adapter tail-jumps through [ADBBase($cf8)]+4. If the guest rebuilds that
		 * table post-boot the jump lands somewhere else and the packet evaporates with
		 * no trace, so watch the target for a change rather than assuming it is stable. */
		uint32 adbbase = 0, vec = 0xffffffffu;
		if (e2e_read_word(0x0cf8, 4, &adbbase) && adbbase && guest_ptr_ok(adbbase)) {
			uint32 v = 0;
			if (e2e_read_field(adbbase, 4, 4, &v))
				vec = v;
		}
		if (kp_vec_first == 0) kp_vec_first = vec ? vec : 1;
		if (vec != (kp_vec_first == 1 ? 0 : kp_vec_first)) kp_vec_changed++;
		kp_vec_last = vec;
	};

	/* #1126: stop guessing which cell matters -- let the guest say.
	 *
	 * The Power key is delivered, drained, and dispatched through a stable vector, then
	 * consumed by a path that is neither KeyMap nor the OS event queue. Rather than guess
	 * the next global to watch (four guesses have now been refuted), snapshot low memory at
	 * key-up and diff it at the moment of truth. On a PASS the diff names the cells the
	 * successful path touches; on a FAIL the same diff shows which of them never change.
	 * That is a differential over guest state, not another hypothesis. */
	static uint32 kp_snap[0x300];      /* $000..$C00 as longs */
	static bool kp_snapped = false;
	auto keypath_snapshot = []() {
		uint8 bytes[0xc00];
		kp_snapped = false;
		if (!e2e_read_bytes(0, bytes, sizeof(bytes))) {
			fprintf(stderr, "[KEYDIFF] snapshot UNMEASURED: guest read refused\n");
			return;
		}
		for (unsigned i = 0; i < 0x300; i++) {
			const uint8 *word = bytes + i * 4;
			kp_snap[i] = ((uint32)word[0] << 24) | ((uint32)word[1] << 16) |
			             ((uint32)word[2] << 8) | word[3];
		}
		kp_snapped = true;
	};
	auto keypath_diff = [](const char *when) {
		static int on = -1;
		if (on < 0) {
			const char *e = getenv("NS_ADB_KEY_TRACE");
			on = (e && *e && *e != '0') ? 1 : 0;
		}
		if (!on || !kp_snapped)
			return;
		uint8 bytes[0xc00];
		if (!e2e_read_bytes(0, bytes, sizeof(bytes))) {
			fprintf(stderr, "[KEYDIFF] %s UNMEASURED: guest read refused\n", when);
			fflush(stderr);
			return;
		}
		char buf[512];
		int o = 0, n = 0;
		for (unsigned i = 0; i < 0x300 && o < (int)sizeof buf - 24; i++) {
			const uint8 *word = bytes + i * 4;
			const uint32 now = ((uint32)word[0] << 24) | ((uint32)word[1] << 16) |
			                   ((uint32)word[2] << 8) | word[3];
			if (now == kp_snap[i])
				continue;
			n++;
			if (n <= 18)
				o += snprintf(buf + o, sizeof buf - o, " %03x:%08x->%08x",
				              i * 4, kp_snap[i], now);
		}
		buf[o] = 0;
		fprintf(stderr, "[KEYDIFF] %s changed=%d%s\n", when, n, buf);
		fflush(stderr);
	};

	/* #1126: dump the guest's ADB keyboard service routine, once, for static RE.
	 *
	 * The failure is now bounded to inside this routine -- the key is delivered, the ROM ISR
	 * drains it, the completion adapter dispatches it through [ADBBase($cf8)]+4, and the
	 * guest then changes nothing in low memory on ~1 run in 3. The next question is what the
	 * driver tests before acting on a power report, and that needs its code.
	 *
	 * Read live rather than at atexit: this is loaded-System scratch, which an atexit dump
	 * reads as zero. One-shot, at key-up, gated by NS_ADB_KEY_TRACE. */
	auto keypath_dump_driver = []() {
		static int on = -1;
		if (on < 0) {
			const char *e = getenv("NS_ADB_KEY_TRACE");
			on = (e && *e && *e != '0') ? 1 : 0;
		}
		static bool done = false;
		if (!on || done)
			return;
		done = true;
		uint32 adbbase = 0;
		if (!e2e_read_word(0x0cf8, 4, &adbbase) || !adbbase || !guest_ptr_ok(adbbase)) {
			fprintf(stderr, "[KBDRV] ADBBase=%08x out of range\n", (unsigned)adbbase);
			return;
		}
		uint32 vec = 0;
		if (!e2e_read_field(adbbase, 4, 4, &vec)) {
			fprintf(stderr, "[KBDRV] ADBBase=%08x vec unreadable\n", (unsigned)adbbase);
			return;
		}
		fprintf(stderr, "[KBDRV] ADBBase=%08x vec=[ADBBase+4]=%08x\n",
		        (unsigned)adbbase, (unsigned)vec);
		if (!vec || !guest_ptr_ok(vec)) {
			fprintf(stderr, "[KBDRV] vec out of range; no dump\n");
			return;
		}
		uint8 code[0x400];
		if (!e2e_read_bytes(vec, code, sizeof(code))) {
			fprintf(stderr, "[KBDRV] vec out of range; no dump\n");
			return;
		}
		/* The routine decides on a TABLE LOOKUP, from its hand-disassembly:
		 *   cmpi.b #$ff,d0 / beq   -- the "no key" byte, skip
		 *   moveq #$7f,d1 / and.b d0,d1
		 *   movea.l (a2),a1 / move.b (4,a1,d1.w),d3 / bpl
		 * The adapter enters with a2 = [ADBBase+8], so the entry that decides the Power
		 * key's fate is [[ADBBase+8]] + 4 + 0x7f. Dump it and its neighbours: if it differs
		 * between a passing and a failing run, that is the mechanism. */
		uint32 a2 = 0, tbl = 0;
		if (e2e_read_field(adbbase, 8, 4, &a2) && a2 && guest_ptr_ok(a2)) {
			if (e2e_read_word(a2, 4, &tbl) && tbl && guest_ptr_ok(tbl) &&
			    tbl <= 0xffffffffu - (4u + 0x87u)) {
				uint8 tbl_slice[16];
				if (e2e_read_bytes(tbl + 4 + 0x78, tbl_slice, sizeof(tbl_slice))) {
					char row[80]; int o = 0;
					for (unsigned i = 0; i < 16; i++)
						o += snprintf(row + o, sizeof row - o, "%02x", tbl_slice[i]);
					fprintf(stderr, "[KBDRV] a2=[ADBBase+8]=%08x tbl=[a2]=%08x "
					        "entry[0x7f]=%02x  tbl[0x78..0x87]=%s\n",
					        (unsigned)a2, (unsigned)tbl,
					        (unsigned)tbl_slice[0x7f - 0x78], row);
				} else {
					fprintf(stderr, "[KBDRV] a2=%08x tbl=%08x OUT OF RANGE\n",
					        (unsigned)a2, (unsigned)tbl);
				}
			} else {
				fprintf(stderr, "[KBDRV] a2=%08x tbl=%08x OUT OF RANGE\n",
				        (unsigned)a2, (unsigned)tbl);
			}
		} else {
			fprintf(stderr, "[KBDRV] a2=[ADBBase+8]=%08x OUT OF RANGE\n", (unsigned)a2);
		}
		for (unsigned row = 0; row < 0x400; row += 16) {
			char line[80];
			int o = 0;
			for (unsigned i = 0; i < 16; i++)
				o += snprintf(line + o, sizeof line - o, "%02x", code[row + i]);
			fprintf(stderr, "[KBDRV] %08x %s\n", (unsigned)(vec + row), line);
		}
		fflush(stderr);
	};

	auto keypath_sample = [](const char *when) {
		static int on = -1;
		if (on < 0) {
			const char *e = getenv("NS_ADB_KEY_TRACE");
			on = (e && *e && *e != '0') ? 1 : 0;
		}
		if (!on)
			return;
		char km[64], nm[36];
		int o = 0;
		uint8 km_bytes[16] = {};
		const bool km_ok = e2e_read_bytes(0x174, km_bytes, sizeof(km_bytes));
		for (int i = 0; i < 16; i++)
			o += snprintf(km + o, sizeof km - o, km_ok ? "%02x" : "??", km_bytes[i]);
		uint32 qhead = 0, qtail = 0;
		(void)e2e_read_word(0x14a + 2, 4, &qhead);
		(void)e2e_read_word(0x14a + 6, 4, &qtail);
		uint8 cur_app[32] = {};
		unsigned n = 0;
		if (e2e_read_bytes(0x910, cur_app, sizeof(cur_app))) {
			n = cur_app[0] > 31 ? 31 : cur_app[0];
			for (unsigned i = 0; i < n; i++)
				nm[i] = (char)cur_app[1 + i];
		}
		nm[n] = 0;
		char seen[36]; int so = 0;
		for (int i = 0; i < 16; i++)
			so += snprintf(seen + so, sizeof seen - so, "%02x", kp_keymap_seen[i]);
		fprintf(stderr, "[KEYPATH] %s KeyMap=%s EvtQ head=%08x tail=%08x front='%s' "
		        "| window: samples=%u keymap-nonzero=%u evtq-nonzero=%u union=%s "
		        "adbvec=%08x changed=%u\n",
		        when, km, (unsigned)qhead, (unsigned)qtail, nm,
		        kp_samples, kp_keymap_hits, kp_evtq_hits, seen,
		        (unsigned)kp_vec_last, kp_vec_changed);
		fflush(stderr);
	};

	/* Key release is owed after four hold cycles even if observer metadata is
	 * unreadable. Do it before optional telemetry or any dialog observation. */
	if (s_shutdown_phase == PH_HOLD_POWER) {
		if (++s_shutdown_counter < 4)
			return;
		ADBKeyUp(0x7f);
		const int held_idle_samples = s_shutdown_counter;
		s_shutdown_phase = PH_WAIT_DIALOG;
		s_shutdown_counter = 0; s_returns_sent = 0;
		keypath_sample("at-key-up");
		keypath_dump_driver();
		keypath_snapshot();
		fprintf(stderr, "[BOOT] Power key up; waiting for Shut Down dialog held_idle_samples=%d required=4\n", held_idle_samples);
		fflush(stderr);
		return;
	}

	// The owed HOLD release above precedes all request handling, including
	// unreadable observation and lifecycle acknowledgement. Never start another
	// Power sequence after the guest has acknowledged this operation.
	if (power_off_requested || restart_requested) {
		if (host_restart_requested || host_shutdown_requested) {
			fprintf(stderr, "[BOOT] host power request discarded after lifecycle acknowledgement\n");
			fflush(stderr);
		}
		host_restart_requested = 0;
		host_shutdown_requested = 0;
		quiet_shutdown_cleanup();
		return;
	}

	if ((host_restart_requested || host_shutdown_requested) && s_shutdown_phase != PH_IDLE) {
		// Phase alone is insufficient: VERIFY can return to WAIT after an
		// action key. Only an unconfirmed attempt, or a post-confirm PH_DONE
		// that has quiesced modal-free without guest shutdown/RESET (such as
		// after cancelling an app's Save dialog), may be explicitly replaced;
		// disappearance alone never authorizes another Power press or a key.
		const bool preconfirm = s_returns_sent == 0 &&
			(s_shutdown_phase == PH_WAIT_DIALOG || s_shutdown_phase == PH_SETTLE_DIALOG);
		const bool postconfirm_quiesced = s_shutdown_phase == PH_DONE && s_done_quiesced;
		if (preconfirm || postconfirm_quiesced) {
			fprintf(stderr, "[BOOT] explicit host power request supersedes %s "
			        "attempt phase=%d old=%s new=%s\n",
			        postconfirm_quiesced ? "quiesced post-confirm" : "unconfirmed",
			        s_shutdown_phase,
			        s_action_kind ? "restart" : "shutdown",
			        host_restart_requested ? "restart" : "shutdown");
			e2e_clear_shutdown_state();
		} else {
			// Confirmation/flush and manual pause remain authoritative. Do not
			// carry a conflicting queued request into the next boot generation.
			fprintf(stderr, "[BOOT] host power request discarded phase=%d action_keys_sent=%d; "
			        "existing operation remains authoritative\n", s_shutdown_phase, s_returns_sent);
			fflush(stderr);
			host_restart_requested = 0;
			host_shutdown_requested = 0;
		}
	}

	if (s_shutdown_phase != PH_IDLE)
		keypath_accumulate();

	if (s_shutdown_phase == PH_IDLE) {
		if (!host_restart_requested && !host_shutdown_requested) {
			s_power_wake_t = -1.0;	// a retired request must not shorten the next wait
			return;	// a signal that lands now is for the next pass, or it would skip the wait
		}
		if (power_request_waits_for_wake())
			return;
		if (host_restart_requested) {
			// Both flags set means that Restart was asked for last (sigusr1_handler).
			host_restart_requested = 0;
			host_shutdown_requested = 0;
			s_action_kind = 1;
			power_release_held_modifiers();	// #2502 mitigation, logged; before the Power key
			ns_nm_queue_request();	// #3175: queue snapshot precedes the request marker
			fprintf(stderr, "[BOOT] host restart requested — ADB Power key down\n");
			fflush(stderr);
			power_receipt_begin();	// #2502: pre-press KeyMap, after the request line
			quiet_shutdown_engage();
			ADBKeyDown(0x7f);
			s_shutdown_phase = PH_HOLD_POWER; s_shutdown_counter = 0;
			return;
		}
		if (host_shutdown_requested) {
			host_shutdown_requested = 0;
			host_restart_requested = 0;
			s_action_kind = 0;
			power_release_held_modifiers();	// #2502 mitigation, logged; before the Power key
			ns_nm_queue_request();	// #3175: queue snapshot precedes the request marker
			fprintf(stderr, "[BOOT] host shutdown requested — ADB Power key down\n");
			fflush(stderr);
			keypath_sample("pre-press");
			ns_dr_r24_stream_arm_host_shutdown();
			power_receipt_begin();	// #2502: pre-press KeyMap, after the request line
			quiet_shutdown_engage();
			ns_wp3_phase::emit(ns_wp3_phase::Event::shutdown_request);
			ns_wp3_line_witness::emit("shutdown-request");
#if EMULATED_PPC
			wp4_ext_trial::phase(wp4_ext_trial::Phase::shutdown);
#endif
			ns_wp3_bridge::emit(ns_wp3_bridge::Event::shutdown_request);
			ADBKeyDown(0x7f);
			s_shutdown_phase = PH_HOLD_POWER; s_shutdown_counter = 0;
			return;
		}
		return;
	}

	// Is a fully constructed, visible modal dialog up front? WindowRecord.kind is
	// set before the Window Manager makes the window visible, and can also name an
	// invisible Power Manager dialog while Finder remains on screen. Requiring the
	// visible bit plus a real DITL/default item keeps the harness from treating that
	// construction/hidden state as an actionable Shut Down confirmation.
	uint32 fw, kind = 0, visible = 0, dialog_items = 0, default_word = 0;
	if (!e2e_read_word(0x9d6, 4, &fw) ||
	    (fw && !e2e_read_field(fw, 0x6c, 2, &kind)) ||
	    (fw && (int16)kind == 2 &&
	     (!e2e_read_field(fw, 0x6e, 1, &visible) ||
	      !e2e_read_field(fw, 0x9c, 4, &dialog_items) ||
	      !e2e_read_field(fw, 0xa8, 2, &default_word)))) {
		s_shutdown_counter = 0; // unreadable is neither disappeared nor settled
		s_dialog_dwell.reset();
		return;
	}
	bool dialog_record = fw && (int16)kind == 2;
	bool dialog_visible = dialog_record && visible != 0;
	int16 dialog_default = (int16)default_word;
	bool dialog_up = dialog_visible && dialog_items != 0 && dialog_default > 0;
	static uint32 logged_dialog_record = 0;
	if (dialog_record && fw != logged_dialog_record) {
		logged_dialog_record = fw;
		fprintf(stderr,
		        "[BOOT] modal candidate fw=%08x visible=%u items=%08x default=%d\n",
		        (unsigned)fw, dialog_visible ? 1u : 0u,
		        (unsigned)dialog_items, (int)dialog_default);
		fflush(stderr);
	}

	switch (s_shutdown_phase) {
	case PH_WAIT_DIALOG:		// gate on the authentic guest dialog becoming actionable
		if (dialog_up) {
			// If we returned from PH_VERIFY after confirming once, only an
			// authentic Shut Down/Restart modal warrants re-settling; a
			// different app's modal (e.g. SimpleText "Save changes?") means
			// Finder's dialog already cleared. Route through PH_VERIFY to
			// emit the cleared transition and release quiet-shutdown audio.
			if (s_returns_sent > 0) {
				ns_shutdown::Target reconfirm_target;
				if (!ns_shutdown::probe(e2e_read_bytes, fw, dialog_items, dialog_default,
				                        s_action_kind == 1, reconfirm_target)) {
					s_shutdown_phase = PH_VERIFY;
					s_shutdown_counter = 29;
					break;
				}
			}
			// WindowRecord.kind becomes movable-modal before Finder finishes building
			// the DITL/control list. Confirming on that first edge can dismiss the
			// half-constructed dialog without ever calling _ShutDown. Require the
			// live action control to survive a bounded guest-clock dwell first.
			keypath_sample("dialog-up");
			keypath_diff("dialog-up");
			if (!e2e_read_bytes(0x910, s_dialog_owner, sizeof(s_dialog_owner)) ||
                s_dialog_owner[0] == 0 || s_dialog_owner[0] > 31) {
				s_shutdown_counter = 0;
				break; // withhold owner capture and confirmation on refusal
			}
			s_settle_foreign = 0;
			s_dialog_dwell.reset();
			s_shutdown_phase = PH_SETTLE_DIALOG;
			s_shutdown_counter = 0;
			break;
		}
		// Post-confirm WAIT only exists to re-confirm a dialog that was still up
		// at PH_VERIFY tick 30. If it stays absent across 30 idle callbacks (not
		// a single foreign-process slice), finish via PH_VERIFY -> PH_DONE.
		if (s_returns_sent > 0) {
			if (++s_shutdown_counter >= 30) {
				s_shutdown_phase = PH_VERIFY;
				s_shutdown_counter = 29;
			}
			break;
		}
		// Never send a key to a hidden/half-constructed record. A wrapper timeout is an
		// honest failed shutdown/restart attempt; a blind key can manufacture a
		// cleared-dialog sink and falsely imply Shutdown Manager entry.
		if (++s_shutdown_counter >= 150) {
			keypath_sample("waiting");
			keypath_diff("waiting");
			fprintf(stderr,
			        "[BOOT] no visible/actionable Shut Down dialog yet; "
			        "continuing to wait without input\n");
			fflush(stderr);
			s_shutdown_counter = 0;
		}
		break;
	case PH_SETTLE_DIALOG: {
		uint8 current_owner[32];
		if (!e2e_read_bytes(0x910, current_owner, sizeof(current_owner)) ||
            current_owner[0] == 0 || current_owner[0] > 31) {
			s_shutdown_counter = 0;
			s_dialog_dwell.reset();
			break; // cannot classify owner/disappearance or send a key
		}
		if (memcmp(s_dialog_owner, current_owner,
		                         (size_t)s_dialog_owner[0] + 1) != 0) {	// Str31: len + chars
			// #2082: the window state read above belongs to the CURRENT process. Under
			// cooperative multitasking background-only apps (Control Strip, Folder Actions,
			// FBC) take a time slice every ~0.7 s while Finder's dialog stays up, so a
			// sample from their context shows "no dialog" without the dialog having gone.
			// Resetting on those samples meant the 30-sample settle could never complete
			// and Return was never sent (#2082 H5: dialog up for the whole run, "disappeared
			// before settle" every slice, no shutdown). Such a sample neither counts toward
			// nor resets the settle; only the owning process's own view can end it.
			if (++s_settle_foreign == 1 || (s_settle_foreign % 256) == 0) {
				fprintf(stderr, "[BOOT] Shut Down dialog settle: sample from another process "
				        "context ignored (%u so far)\n", (unsigned)s_settle_foreign);
				fflush(stderr);
			}
			break;
		}
		if (!dialog_up) {
            fprintf(stderr, "[BOOT] Shut Down dialog disappeared before readiness; waiting again idle_samples=%d ready_samples=%u\n",
                    s_shutdown_counter, s_dialog_dwell.samples);
            fflush(stderr);
            quiet_shutdown_cleanup();
            s_shutdown_phase = s_returns_sent > 0 ? PH_DONE : PH_WAIT_DIALOG;
            s_shutdown_counter = 0;
            s_dialog_dwell.reset();
            break;
        }
        ++s_shutdown_counter;
        ns_shutdown::Target target;
        uint32 ticks = 0;
        // Construction and modal visibility alone do not authorize a key. Read
        // the live action control through the CPU-owned HLE READ scope, then
        // require identical controls across 30 guest ticks, not 30 idle calls.
        // Sparse IdleTime callbacks otherwise stretch half a second into many
        // seconds. This proves input readiness, never shutdown/RESET acceptance.
        if (!ns_shutdown::probe(e2e_read_bytes, fw, dialog_items, dialog_default,
                                s_action_kind == 1, target) ||
            !e2e_read_word(0x16a, 4, &ticks)) {
            s_dialog_dwell.reset();
            break;
        }
        if (!s_dialog_dwell.observe(target, ticks))
            break;
        fprintf(stderr, "[BOOT] action control ready fw=%08x item=%u control=%08x guest_ticks=%u ready_samples=%u idle_samples=%d\n",
                fw, target.action_item, target.action_control.handle,
                (unsigned)(ticks-s_dialog_dwell.first), s_dialog_dwell.samples, s_shutdown_counter);
		// #336 teardown diagnostic: leave the authentic guest-created modal untouched
		// so VNC + NS_UI_DUMP_DIR can identify and click its real control. This is
		// deliberately a pause, not a lifecycle shortcut: no A-trap, button, key,
		// callback, result, or guest value is synthesized.
		{
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
			const char *e = getenv("NS_E2E_SHUTDOWN_PAUSE_AT_MODAL");
			if (dialog_up && e && *e && strcmp(e, "0") != 0) {
				fprintf(stderr,
				        "[BOOT] Shut Down dialog control ready for 30 guest ticks; "
				        "confirmation paused for guest UI input\n");
				fflush(stderr);
				quiet_shutdown_cleanup();
				s_shutdown_phase = PH_PAUSED;
				break;
			}
#endif
		}
		if (s_action_kind == 1) {
			fprintf(stderr,
			        "[BOOT] confirming stable Shut Down/Restart dialog (ADB 'R' key, attempt %d)\n",
			        s_returns_sent + 1);
			fflush(stderr);
			ADBKeyDown(0x0f); ADBKeyUp(0x0f);	// 'R' / 'r' = "Restart" button
		} else {
			fprintf(stderr,
			        "[BOOT] confirming stable Shut Down dialog (ADB Return, attempt %d)\n",
			        s_returns_sent + 1);
			fflush(stderr);
			wp3_observe_shutdown_action(target, s_returns_sent + 1);
			ADBKeyDown(0x24); ADBKeyUp(0x24);	// Return = the default "Shut Down" button
		}
		s_returns_sent++;
		s_shutdown_phase = PH_VERIFY; s_shutdown_counter = 0;
		power_receipt_confirmed();	// #2502: arm the post-confirm receipt schedule
		break;
	}
	case PH_PAUSED:				// guest UI remains authoritative; VNC supplies real input
		break;
	case PH_VERIFY: {			// if the dialog didn't clear, the keystroke didn't take -> resend
		if (++s_shutdown_counter < 30)		// retry cadence in idle callbacks; not a half-second guarantee
			break;
		// Only re-send when the authentic Shut Down/Restart modal is still up;
		// an app's "Save changes?" modal means Finder's dialog already cleared.
		ns_shutdown::Target still_target;
		const bool shutdown_modal = dialog_up &&
			ns_shutdown::probe(e2e_read_bytes, fw, dialog_items, dialog_default,
			                   s_action_kind == 1, still_target);
		if (shutdown_modal && s_returns_sent < 4) {
			fprintf(stderr, "[BOOT] dialog still modal; re-sending action key\n");
			fflush(stderr);
			s_shutdown_phase = PH_WAIT_DIALOG; s_shutdown_counter = 0;
		} else {
			// A cleared dialog proves only that the UI accepted/dismissed it.
			// OP_POWEROFF (shutdown) / the authentic guest RESET (restart) and the
			// process outcome remain the lifecycle authority.
			fprintf(stderr, "[BOOT] dialog cleared; awaiting guest %s\n",
			        s_action_kind == 1 ? "RESET" : "OP_POWEROFF");
			fflush(stderr);
			quiet_shutdown_cleanup();
			s_shutdown_phase = PH_DONE; s_shutdown_counter = 0;
		}
		break;
	}
	case PH_DONE: {
		// Once the guest runs modal-free across 60 guest ticks (~1s) without
		// acknowledging OP_POWEROFF or RESET (e.g. user clicked Cancel on an
		// app's Save dialog), re-enable explicit host retries. Never auto-retry.
		if (s_done_quiesced)
			break;
		uint32 ticks = 0;
		if (dialog_up || !e2e_read_word(0x16a, 4, &ticks)) {
			s_done_dwell_active = false;
			break;
		}
		if (!s_done_dwell_active) {
			s_done_dwell_start = ticks;
			s_done_dwell_active = true;
			break;
		}
		if ((uint32)(ticks - s_done_dwell_start) >= 60) {
			s_done_quiesced = true;
			fprintf(stderr, "[BOOT] post-confirm shutdown quiesced without guest %s; "
			        "explicit host retry re-enabled\n",
			        s_action_kind == 1 ? "RESET" : "OP_POWEROFF");
			fflush(stderr);
		}
		break;
	}
	}
}


/*
 *  Operation NewSheep — on-demand guest memory pruner (NS_M18_MEM_PRUNE)
 *  ---------------------------------------------------------------------
 *  INFRASTRUCTURE, default-OFF, NewWorld-only. Invokes the GUEST'S OWN Mac OS
 *  reclaim traps (real _SetZone/_FreeMem/_PurgeMem/_MaxMem A-traps executed by
 *  the 68k emulator) — it does NOT free/dispose handles from C. It is
 *  indistinguishable from the guest hitting memory pressure and reclaiming
 *  itself.
 *
 *  WHY: real hardware has finite RAM, so the guest's pressure-triggered reclaim
 *  (PurgeMem/GrowZone) fires naturally. The emulator runs with abundant RAM
 *  (256MB) so that pressure never arrives and the guest's reclaim never fires.
 *  This gives us our own lever to invoke the guest's reclaim when memory
 *  management is genuinely needed (e.g. during the #194 System-load, where heap
 *  usage grows) — restoring behaviour real hardware gets for free.
 *
 *  MECHANISM: the prune tick runs at the top of EmulOp() — every EMUL_OP
 *  dispatch is genuine EMUL_OP mode (Execute68kTrap is legal there; it FATALs
 *  from a pure-PPC context). This is the widest reachable EMUL_OP-mode trigger:
 *  it covers the ~60Hz VBL interrupt EMUL_OP once the guest warm-starts (the
 *  natural pressure-check cadence, mirroring a periodic system-task reclaim) AND
 *  the ADB/Time-Manager EMUL_OPs the NewWorld boot already reaches during
 *  System-load, BEFORE the 'WLSC' warm-start flag is set. The cadence is chosen
 *  by every=/thresh=; the tick self-guards on a valid target-zone pointer, so it
 *  is a safe no-op until the Memory Manager is up.
 *
 *  TRIGGER (env NS_M18_MEM_PRUNE, comma-separated k=v):
 *    every=N       fire every N ticks (a tick = one EMUL_OP dispatch; periodic form).
 *    thresh=0xHEX  fire when the target zone's _FreeMem < HEX bytes (pressure form).
 *    zone=sys|appl|cur   which zone to reclaim (default sys).
 *    once          fire at most once total (demo/one-shot).
 *    Bare "1" == "every=1,once,zone=sys" (a single one-shot demo prune at the
 *    first post-boot interrupt). If neither every= nor thresh= is given a small
 *    default (every=600 ~= once/10s) applies so the gate is never a silent no-op.
 *  A PC-armed form can be layered later by calling M18MemPruneArm() from a JIT
 *  block-entry hook; the pending flag is consumed at the next interrupt tick.
 *
 *  Each prune reports one line to stderr:
 *    [MEM-PRUNE] zone=sys free_before=... free_after=... freed=+... maxblk=...
 *
 *  CAVEAT: heavy Memory Manager ops at interrupt time can move memory while
 *  interrupted foreground code holds a dereferenced handle. This is fine for a
 *  gated diagnostic/infra lever; for #194 prefer the periodic/threshold trigger
 *  at a quiescent load point. Re-entrancy is guarded (g_prune_busy).
 */

// 68k low-memory globals (Inside Macintosh: Memory)
#define LM_THE_ZONE   0x0118	// TheZone   — current heap zone pointer
#define LM_SYS_ZONE   0x02a6	// SysZone   — system heap zone
#define LM_APPL_ZONE  0x02aa	// ApplZone  — application heap zone

// Memory Manager A-traps (register-based calling convention)
#define TRAP_SETZONE  0xa01b	// _SetZone   A0 = new current zone
#define TRAP_FREEMEM  0xa01c	// _FreeMem   -> D0 = free bytes in current zone
#define TRAP_PURGEMEM 0xa04d	// _PurgeMem  D0 = cbNeeded; purges purgeable handles
#define TRAP_MAXMEM   0xa11d	// _MaxMem    compact+purge current zone -> D0 = largest free block

static bool     g_prune_inited  = false;
static bool     g_prune_on      = false;
static bool     g_prune_once    = false;
static bool     g_prune_done    = false;
static bool     g_prune_busy    = false;	// re-entrancy guard
static uint32   g_prune_every   = 0;		// fire every N ticks (0 = disabled)
static uint32   g_prune_thresh  = 0;		// fire when _FreeMem < this (0 = disabled)
static uint32   g_prune_zone_lm = LM_SYS_ZONE;	// low-mem cell holding the target zone
static const char *g_prune_zone_name = "sys";
static uint32   g_prune_tick    = 0;
static bool     g_prune_pending = false;	// set by M18MemPruneArm() (PC-armed form)

static void m18_mem_prune_init(void)
{
	g_prune_inited = true;
	const char *cfg = getenv("NS_M18_MEM_PRUNE");
	if (!cfg || !*cfg || *cfg == '0')
		return;
	if (!MachineProfileIsNewWorld())	// NewWorld-only
		return;
	g_prune_on = true;

	if (!strcmp(cfg, "1")) {			// bare "1" == one-shot demo prune
		g_prune_every = 1;
		g_prune_once  = true;
	} else {
		// comma-separated k=v
		char buf[256]; strncpy(buf, cfg, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
		for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
			if (!strncmp(tok, "every=", 6))       g_prune_every  = (uint32)strtoul(tok + 6, NULL, 0);
			else if (!strncmp(tok, "thresh=", 7)) g_prune_thresh = (uint32)strtoul(tok + 7, NULL, 0);
			else if (!strcmp(tok, "once"))        g_prune_once   = true;
			else if (!strcmp(tok, "zone=sys"))  { g_prune_zone_lm = LM_SYS_ZONE;  g_prune_zone_name = "sys"; }
			else if (!strcmp(tok, "zone=appl")) { g_prune_zone_lm = LM_APPL_ZONE; g_prune_zone_name = "appl"; }
			else if (!strcmp(tok, "zone=cur"))  { g_prune_zone_lm = LM_THE_ZONE;  g_prune_zone_name = "cur"; }
		}
		if (g_prune_every == 0 && g_prune_thresh == 0)
			g_prune_every = 600;		// never a silent no-op
	}
	fprintf(stderr, "[MEM-PRUNE] armed: zone=%s every=%u thresh=0x%x once=%d\n",
	        g_prune_zone_name, g_prune_every, g_prune_thresh, (int)g_prune_once);
	fflush(stderr);
}

// Invoke the guest's own reclaim traps on the target zone. Runs a fresh
// M68kRegisters (independent of the interrupt frame).
static void m18_mem_prune_run(void)
{
	M68kRegisters mr;
	memset(&mr, 0, sizeof(mr));

	uint32 target = ReadMacInt32(g_prune_zone_lm);
	if (target == 0)					// zone not up yet
		return;
	uint32 saved_zone = ReadMacInt32(LM_THE_ZONE);

	// _SetZone(target) — make the target zone current for the register traps.
	mr.a[0] = target;
	Execute68kTrap(TRAP_SETZONE, &mr);

	// free_before = _FreeMem()
	memset(&mr, 0, sizeof(mr));
	Execute68kTrap(TRAP_FREEMEM, &mr);
	uint32 free_before = mr.d[0];

	// _PurgeMem(cbNeeded = huge) — purge every purgeable (HPurge) handle. This
	// reclaims the font/Bass caches Mac OS marks purgeable, exactly like real
	// memory pressure. memFullErr is expected and ignored.
	memset(&mr, 0, sizeof(mr));
	mr.d[0] = 0x7fffffff;
	Execute68kTrap(TRAP_PURGEMEM, &mr);

	// _MaxMem() — compact + purge the current zone; D0 = largest free block.
	memset(&mr, 0, sizeof(mr));
	Execute68kTrap(TRAP_MAXMEM, &mr);
	uint32 maxblk = mr.d[0];

	// free_after = _FreeMem()
	memset(&mr, 0, sizeof(mr));
	Execute68kTrap(TRAP_FREEMEM, &mr);
	uint32 free_after = mr.d[0];

	// Restore the previously-current zone (_SetZone).
	memset(&mr, 0, sizeof(mr));
	mr.a[0] = saved_zone;
	Execute68kTrap(TRAP_SETZONE, &mr);

	int32 freed = (int32)free_after - (int32)free_before;
	fprintf(stderr, "[MEM-PRUNE] zone=%s free_before=%u free_after=%u freed=%+d maxblk=%u\n",
	        g_prune_zone_name, free_before, free_after, (int)freed, maxblk);
	fflush(stderr);
}

// Arm a one-shot prune from an external hook (e.g. a JIT block-entry PC hook).
// Consumed at the next interrupt tick, in legal EMUL_OP mode.
extern "C" void M18MemPruneArm(void) { g_prune_pending = true; }

// Called from the Level-1 interrupt EMUL_OP (OP_IRQ / OP_IRQ_NW), in EMUL_OP
// mode, once per ~60Hz tick after the Mac has started.
static void m18_mem_prune_tick(void)
{
	if (!g_prune_inited) m18_mem_prune_init();
	if (!g_prune_on || g_prune_busy) return;
	if (g_prune_once && g_prune_done) return;

	g_prune_tick++;
	bool fire = g_prune_pending;			// PC-armed one-shot
	if (g_prune_every && (g_prune_tick % g_prune_every) == 0) fire = true;
	if (g_prune_thresh) {
		uint32 target = ReadMacInt32(g_prune_zone_lm);
		if (target) {
			// Peek free bytes via the guest _FreeMem trap on the target zone.
			uint32 saved_zone = ReadMacInt32(LM_THE_ZONE);
			M68kRegisters mr; memset(&mr, 0, sizeof(mr));
			mr.a[0] = target; Execute68kTrap(TRAP_SETZONE, &mr);
			memset(&mr, 0, sizeof(mr)); Execute68kTrap(TRAP_FREEMEM, &mr);
			uint32 freebytes = mr.d[0];
			memset(&mr, 0, sizeof(mr)); mr.a[0] = saved_zone; Execute68kTrap(TRAP_SETZONE, &mr);
			if (freebytes < g_prune_thresh) fire = true;
		}
	}
	if (!fire) return;

	g_prune_busy = true;
	g_prune_pending = false;
	m18_mem_prune_run();
	g_prune_done = true;
	g_prune_busy = false;
}


/*
 *  Guest idle seam (SynchIdleTime) + NS_IDLE_STAT instrument
 *
 *  OP_IDLE_TIME is the guest's OWN idle hook, so it is the one site that can say
 *  whether the emulation thread reaches an idle sleep at all, and for how long.
 *  #421 (idle Finder desktop costs ~80% of a core) had eliminated ADB, the event
 *  pump and MMIOBusRead's usleep path by measurement without naming a consumer;
 *  every remaining theory turned on this seam, and nothing measured it.
 *
 *  Split by OUTCOME rather than counting calls: "did not sleep" means something
 *  different when events are pending than when the preference is off, and an
 *  aggregate incremented at several sites is unattributable. The emulation-thread CPU clock is
 *  sampled from HERE because
 *  this handler runs on that thread, so the report states the executing
 *  fraction directly instead of inferring it from a correlate.
 */

static bool     idlestat_on = false;
static uint64_t idlestat_calls, idlestat_slept, idlestat_evtpending, idlestat_prefoff;
static uint64_t idlestat_sleep_ns, idlestat_hist[8];
static uint64_t idlestat_t0_ns, idlestat_last_ns;
static uint64_t idlestat_cpu0_ns, idlestat_cpu_last_ns;
static uint64_t idlestat_report_ns, idlestat_report_calls;

static inline uint64_t idlestat_clock_ns(clockid_t clk)
{
	struct timespec ts;
	clock_gettime(clk, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
static void idlestat_dump(void)
{
	if (!idlestat_on || !idlestat_calls)
		return;
	const double secs = (double)(idlestat_last_ns - idlestat_t0_ns) / 1e9;
	const double cpu  = (double)(idlestat_cpu_last_ns - idlestat_cpu0_ns) / 1e9;
	const double slep = (double)idlestat_sleep_ns / 1e9;
	fprintf(stderr, "[IDLE-STAT] window=%.1fs calls=%llu (%.0f/s) slept=%llu "
	        "evtpending=%llu prefoff=%llu\n",
	        secs, (unsigned long long)idlestat_calls,
	        secs > 0 ? idlestat_calls / secs : 0.0,
	        (unsigned long long)idlestat_slept,
	        (unsigned long long)idlestat_evtpending,
	        (unsigned long long)idlestat_prefoff);
	fprintf(stderr, "[IDLE-STAT] idle_wait wall=%.2fs (%.1f%% of window)  "
	        "emu-thread cpu=%.2fs (%.1f%% of window)\n",
	        slep, secs > 0 ? 100.0 * slep / secs : 0.0,
	        cpu,  secs > 0 ? 100.0 * cpu  / secs : 0.0);
	fprintf(stderr, "[IDLE-STAT] sleep_hist <100us:%llu <500us:%llu <1ms:%llu <5ms:%llu "
	        "<10ms:%llu <20ms:%llu <50ms:%llu >=50ms:%llu\n",
	        (unsigned long long)idlestat_hist[0], (unsigned long long)idlestat_hist[1],
	        (unsigned long long)idlestat_hist[2], (unsigned long long)idlestat_hist[3],
	        (unsigned long long)idlestat_hist[4], (unsigned long long)idlestat_hist[5],
	        (unsigned long long)idlestat_hist[6], (unsigned long long)idlestat_hist[7]);
}
#endif

// Common body of both SynchIdleTime patch variants (they differ only in the
// register they hand back).  Behaviour is unchanged when NS_IDLE_STAT is unset.
// Only the opt-in owner experiment suppresses nested idle services. An install
// trap may run SynchIdleTime again before its DCE/Open witness is complete.
#if EMULATED_PPC
extern "C" unsigned ns_m18_cpu_execute_depth(void);
#endif
struct NsSharedOwnerIdleGuard {
	bool &active;
	bool held;
	NsSharedOwnerIdleGuard(bool &a, bool enabled) : active(a), held(enabled) { if (held) active = true; }
	~NsSharedOwnerIdleGuard() { if (held) active = false; }
};

static void ns_idle_time_service(uint32 caller_a5)
{
	static bool owner_idle_active = false;
	const bool owner_requested = ns_shared_disk_owner_status(g_detected_sysv) != NS_SHARED_OWNER_OFF;
	if (owner_requested && owner_idle_active) return;
#if EMULATED_PPC
	if (owner_requested && ns_m18_cpu_execute_depth() != 1) return;
#endif
	NsSharedOwnerIdleGuard owner_guard(owner_idle_active, owner_requested);

#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
	static bool inited = false;
	if (!inited) {
		inited = true;
		const char *e = getenv("NS_IDLE_STAT");
		idlestat_on = (e && e[0] && e[0] != '0');
		if (idlestat_on) {
			idlestat_t0_ns = idlestat_last_ns = idlestat_clock_ns(CLOCK_MONOTONIC);
			idlestat_report_ns = idlestat_t0_ns;
			idlestat_cpu0_ns = idlestat_cpu_last_ns =
				idlestat_clock_ns(CLOCK_THREAD_CPUTIME_ID);
			atexit(idlestat_dump);
			fprintf(stderr, "[IDLE-STAT] guest-idle instrument ENABLED "
			        "(diagnostic only; idlewait pref=%s)\n",
			        PrefsFindBool("idlewait") ? "true" : "false");
		}
	}
#endif

	force_altivec_idle_service();
	hybrid_gestalt_idle_service();
	ns_m18_memsize_legacy_idle_rebase();
	e2e_emit_idle_signals();
	ns_nm_queue_idle();	// #3175: NS_NM_QUEUE poll (default off; reads only)
	file_mapping_gestalt_idle_service();
	// NewWorld and New Classic do not run the classic .Sony driver's accRun callback, which is the
	// historical PatchAfterStartup()->InstallExtFS() trigger. Once the guest's own Finder has
	// settled, install ExtFS through the real File System Manager traps from this sanctioned EMUL_OP
	// context. This authors no VCB/catalog state on the host: InstallFS, AddDrive, and
	// PBVolumeMount remain guest operations. On New Classic, unit 62 (UTableBase[62]) must already
	// hold a live DCE (the boot .Disk) before mounting ExtFS, or Shut Down crashes walking -63;
	// fail closed if unit 62 is empty or unreadable. OldWorld keeps its original accRun sequence.
	const bool extfs_configured = ss_extfs_has_roots();
	const bool is_newworld = MachineProfileIsNewWorld();
	const bool is_newclassic = MachineProfileIsNewClassic();
	const int owner_status = ns_shared_disk_owner_status(g_detected_sysv);
	// Unix waits while the owner is WAIT/INSTALLING (continue below to the Work installer).
	// #38: FAILED no longer withholds Unix.  The owner sits at a free unit, never 62, and
	// only a VERIFIED owner moves the Unix label (ExtFSUnixDriveRefNum), so a failed owner
	// leaves Unix on the classic path with the classic -63 label, which cannot route to the
	// failed owner's DCE.  FAILED still stops the owner: no retry, no second driver, no
	// runtime volume requests.  A pre-mutation refusal (FALLBACK) already reads as OFF.
	const bool owner_allows_extfs = owner_status == NS_SHARED_OWNER_OFF ||
                                owner_status == NS_SHARED_OWNER_VERIFIED ||
                                owner_status == NS_SHARED_OWNER_FAILED;
	const bool boot_emitted = g_boot_emitted;
	// Snapshot restore reloads the ExtFS guest allocation and CNIDs before
	// the first idle, but this process starts with a cold installer latch.
	// A second InstallFS fails with -435 and clears fs_data while the guest
	// still calls the original stubs. Adopt only an existing live mount.
	if (g_newworld_extfs_state == EXTFS_IDLE_DISABLED &&
	    (is_newworld || is_newclassic) && ss_extfs_is_mounted())
		g_newworld_extfs_state = EXTFS_IDLE_MOUNTED;
	if (owner_allows_extfs && (is_newworld || is_newclassic) && extfs_configured && boot_emitted &&
	    (g_newworld_extfs_state == EXTFS_IDLE_DISABLED ||
	     g_newworld_extfs_state == EXTFS_IDLE_ARMED)) {
		bool utable_readable = false;
		uint32 utable = 0;
		uint32 unit_count = 0;
		uint32 unit62_handle = 0;
		if (is_newclassic) {
			utable = ReadMacInt32(0x11c);
			unit_count = ReadMacInt16(0x1d2);
			utable_readable = utable != 0 && unit_count > 62 && unit_count <= 512 &&
			                  (uint64_t)utable >= RAMBase &&
			                  (uint64_t)utable + (uint64_t)unit_count * 4 <= (uint64_t)RAMBase + RAMSize;
			if (utable_readable)
				unit62_handle = ReadMacInt32(utable + 62 * 4);
		}
		if (!ns_extfs_idle_install_admit(is_newworld, is_newclassic, extfs_configured,
		                                 boot_emitted, utable_readable,
		                                 unit_count, unit62_handle)) {
			g_newworld_extfs_state = EXTFS_IDLE_FAILED;
			fprintf(stderr, "[EXTFS-NEWWORLD] [EXTFS-NEWCLASSIC] refused: unit 62 empty/unreadable "
			        "(UTableBase=0x%08x UnitNtryCnt=%u UT[62]=0x%08x)\n",
			        (unsigned)utable, (unsigned)unit_count, (unsigned)unit62_handle);
			fflush(stderr);
		} else if (g_newworld_extfs_state == EXTFS_IDLE_DISABLED) {
			g_newworld_extfs_state = EXTFS_IDLE_ARMED;
			fprintf(stderr, "[EXTFS-NEWWORLD] armed after guest idle sysv=0x%04x\n",
			        (unsigned)g_detected_sysv);
			fflush(stderr);
		} else if (g_newworld_extfs_state == EXTFS_IDLE_ARMED) {
			// Set INSTALLING before entering guest traps. PBVolumeMount calls back through the ExtFS
			// stubs and can nest guest execution; a nested idle must never begin a second install.
			g_newworld_extfs_state = EXTFS_IDLE_INSTALLING;
			fprintf(stderr, "[EXTFS-NEWWORLD] install begin seam=next-independent-idle sysv=0x%04x\n",
			        (unsigned)g_detected_sysv);
			if (owner_status == NS_SHARED_OWNER_FAILED)
				fprintf(stderr, "[EXTFS-SINGLE-OWNER] FALLBACK classic reason=owner-failed-after-install "
				        "generation=%u (Unix keeps the classic label %d; the owner stays failed)\n",
				        (unsigned)ns_shared_disk_owner_generation(), (int)DiskRefNum);
			const uint32 owner_generation = ns_shared_disk_owner_generation();
			bool mounted = InstallExtFS();
			if (owner_status != NS_SHARED_OWNER_OFF &&
				owner_generation != ns_shared_disk_owner_generation()) return;
			if (mounted && owner_status == NS_SHARED_OWNER_VERIFIED) {
				int16 drive = 0;
				char name[32];
				// Re-verified label: still the owner's unit, or -63 if the owner changed
				// since, in which case the Unix element (labelled with the owner's unit)
				// cannot match and publication is reported UNVERIFIED.
				const int16 unix_refnum = ExtFSUnixDriveRefNum();
				mounted = DiskFindExtfsVolume(unix_refnum, &drive, name, sizeof(name));
				fprintf(stderr, "[EXTFS-SINGLE-OWNER] Unix %s drive=%d refnum=%d generation-owner=verified\n",
				mounted ? "PUBLISHED" : "UNVERIFIED", (int)drive, (int)unix_refnum);
			}
			g_newworld_extfs_state = mounted ? EXTFS_IDLE_MOUNTED : EXTFS_IDLE_FAILED;
			fprintf(stderr, "[EXTFS-NEWWORLD] install %s\n",
			        mounted ? "mounted" : "failed-closed");
			fflush(stderr);
		}
	}
	// #1650: default OFF.  Runs on LATER idles than the ExtFS install (its own settle delay), so
	// the .Disk install never nests inside PBVolumeMount's guest execution.
	ns_extfs_disk_unit62_tick(g_newworld_extfs_state == EXTFS_IDLE_MOUNTED);
	VideoServiceDynamicMode(caller_a5);	// #632: apply a settled host window resize at task time
	ns_m18_disk_newworld_mount_tick();	// #332: selector-reviewed event-loop seam
	ns_disk_classic_nw_install_tick();	// #1010: NewWorld native-display .Disk install (default OFF)
	const bool ready_emitted = g_ready_emitted;
	NsIiBootDiskReceiptTick(ready_emitted);	// #2847 (ii) D0 boot-volume receipt (default OFF)
	ns_disk_volume_probe_tick();	// #1012: guest-side volume probe (gate instrument, default OFF)
	e2e_check_host_shutdown();	// inject Power key (with dwell) if host asked (A5)
	/* #2851 PK-8: newclassic posts no 68k interrupt level, so OP_IRQ's
	 * INTFLAG_ADB -> ADBInterrupt() never runs and queued ADB input (the Power
	 * key above, Disk First Aid's Return, VNC keys and mouse) never reached the
	 * guest. Drain it here, from this sanctioned EMUL_OP context, with the same
	 * HLE call OldWorld makes from its level-1 handler. Limit: input lands only
	 * when the guest reaches SynchIdleTime; a modal loop that never idles still
	 * starves it. Every other profile keeps its own delivery path. */
	if (MachineProfileIsNewClassic() && (InterruptFlags & INTFLAG_ADB)) {
		static bool rx = false;
		if (!rx) {
			rx = true;
			fprintf(stderr, "[PK-DEV] ADB input drained from the idle hook (ADBInterrupt; no 68k IRQ level)\n");
		}
		ClearInterruptFlag(INTFLAG_ADB);
		PkTicksRefresh();	/* #2851: stamp input with a current Ticks (double-click) */
		ADBInterrupt();
	}
	// Process Manager queries are prospective and request-gated. Do not make
	// them available before the existing guest-authored Finder READY witness.
	ui_introspect_service(ready_emitted ? ns_process_census::guest_census : nullptr,
	                      ready_emitted ? ns_process_census::guest_foreground_snapshot : nullptr,
                             ready_emitted ? ns_ui_dialog_text::guest_dialog_text : nullptr);
	ns_ui_snapshot_mailbox_service_idle(ready_emitted ? ns_process_census::guest_census : nullptr,
	                                    ready_emitted ? ns_process_census::guest_foreground_snapshot : nullptr,
	                                    ready_emitted ? ns_ui_dialog_text::guest_dialog_text : nullptr);

	// Sleep if no events pending
	const bool pref_on = PrefsFindBool("idlewait");
	const bool no_events = (ReadMacInt32(0x14c) == 0);
	if (idlestat_on) {
		idlestat_calls++;
		if (!pref_on)         idlestat_prefoff++;
		else if (!no_events)  idlestat_evtpending++;
	}
	if (pref_on && no_events) {
		const bool clamp_relax = ns_guest_clock_armed() && ns_guest_clock_idle_relax_armed();
		if (!idlestat_on) {
			if (clamp_relax) ns_guest_clock_idle_begin(10000000ull);
			ns_cpu_pace_idle_begin();
			idle_wait();
			ns_cpu_pace_idle_end();
			if (clamp_relax) ns_guest_clock_idle_end();
			return;
		}
		const uint64_t t0 = idlestat_clock_ns(CLOCK_MONOTONIC);
		if (clamp_relax) ns_guest_clock_idle_begin(10000000ull);
		ns_cpu_pace_idle_begin();
		idle_wait();
		ns_cpu_pace_idle_end();
		if (clamp_relax) ns_guest_clock_idle_end();
		const uint64_t t1 = idlestat_clock_ns(CLOCK_MONOTONIC);
		const uint64_t dt = t1 - t0;
		idlestat_slept++;
		idlestat_sleep_ns += dt;
		const unsigned b = dt <    100000ull ? 0 :
		                   dt <    500000ull ? 1 :
		                   dt <   1000000ull ? 2 :
		                   dt <   5000000ull ? 3 :
		                   dt <  10000000ull ? 4 :
		                   dt <  20000000ull ? 5 :
		                   dt <  50000000ull ? 6 : 7;
		idlestat_hist[b]++;
	}
	if (idlestat_on) {
		idlestat_last_ns = idlestat_clock_ns(CLOCK_MONOTONIC);
		idlestat_cpu_last_ns = idlestat_clock_ns(CLOCK_THREAD_CPUTIME_ID);
		if (idlestat_last_ns - idlestat_report_ns >= 30000000000ull) {
			// #2107: this is a positive control that the guest completed the idle seam,
			// including UI servicing. If checkpoints stop while a separate heartbeat
			// continues, the missing UI reply is real; this cannot locate the code
			// that kept the guest from returning to idle.
			fprintf(stderr, "[IDLE-STAT] checkpoint elapsed=%.1fs window=%.1fs "
			        "completed=%llu total=%llu\n",
			        (double)(idlestat_last_ns - idlestat_t0_ns) / 1e9,
			        (double)(idlestat_last_ns - idlestat_report_ns) / 1e9,
			        (unsigned long long)(idlestat_calls - idlestat_report_calls),
			        (unsigned long long)idlestat_calls);
			idlestat_report_ns = idlestat_last_ns;
			idlestat_report_calls = idlestat_calls;
		}
	}
}


extern bool AudioNativeRefillEmulOp(uint32 tag, uint32 pb_cell);

/*
 *  Execute EMUL_OP opcode (called by 68k emulator)
 */


/* #1151 NS_XPRAM_TRACE (default-off, read-only instrument): log every guest
 * XPRAM/NVRAM access that reaches the EMUL_OP HLE (the NewWorld ROM's nvram2..7
 * patch sites route here; xpram_unix.cpp persists the array as
 * $HOME/.sheepshaver_nvram). Names WHICH PRAM offsets the guest reads/writes and
 * from which 68k PC, so the VM-enable byte can be located from the guest's own
 * traffic instead of assumed. Bounded (first NS_XPRAM_TRACE_MAX lines) and
 * summarised at exit so a silent run is a measured zero, not a missing marker. */
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
static unsigned long g_xpram_reads, g_xpram_writes, g_xpram_lines;
static int g_xpram_trace = -1;
static void xpram_trace_summary(void)
{
	fprintf(stderr, "[XPRAM-TRACE] SUMMARY reads=%lu writes=%lu (emul-op HLE sites; "
	        "a zero here with the gate armed means the guest never reached the "
	        "patched XPRAM routines)\n", g_xpram_reads, g_xpram_writes);
}
static void xpram_trace(const char *what, uint32 pc, unsigned ofs, unsigned len,
                        const uint8 *bytes, bool is_write)
{
	if (g_xpram_trace < 0) {
		const char *e = getenv("NS_XPRAM_TRACE");
		g_xpram_trace = (e && *e && *e != '0') ? 1 : 0;
		if (g_xpram_trace) atexit(xpram_trace_summary);
	}
	if (is_write) g_xpram_writes++; else g_xpram_reads++;
	if (!g_xpram_trace || g_xpram_lines >= 4096) return;
	g_xpram_lines++;
	fprintf(stderr, "[XPRAM-TRACE] %s pc=0x%08x ofs=0x%02x len=%u", what, (unsigned)pc, ofs & 0xff, len);
	if (bytes && len) {
		fprintf(stderr, " bytes=");
		for (unsigned i = 0; i < len && i < 32; i++) fprintf(stderr, "%02x", bytes[i]);
		if (len > 32) fprintf(stderr, "...");
	}
	fprintf(stderr, "\n");
}
#else
static inline void xpram_trace(const char *, uint32, unsigned, unsigned, const uint8 *, bool) {}
#endif

void EmulOp(M68kRegisters *r, uint32 pc, int selector)
{
	D(bug("EmulOp %04x at %08x\n", selector, pc));
	// S48 FM-1 RESIDUAL (NS_M18_EMULOP_TRACE, default-off, HEAVY-only): log EVERY
	// EMUL_OP dispatch (selector + pc) so the (OF-quiesce .. loader-entry 0x500019b6)
	// window can be inspected for ANY host EMUL_OP context. Correlate against the
	// loader-walk lines ([S40-NR]). Fires at the real EmulOp dispatch entry, so
	// absence in the window is a measured NONE, not a missing marker.
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
	{
		static int g = -1;
		if (g < 0) { const char *o = getenv("NS_M18_EMULOP_TRACE");
			g = (o && *o && *o != '0' && MachineProfileIsNewWorld()) ? 1 : 0; }
		if (g == 1)
			fprintf(stderr, "[EMULOP] selector=0x%04x pc=0x%08x\n",
			        (unsigned)(selector & 0xffff), (unsigned)pc);
	}
	{
		static int fp_round_probe = -1;
		if (fp_round_probe < 0) {
			const char *o = getenv("NS_TEST_EMULOP_FP_ROUND");
			fp_round_probe = (o && *o && strcmp(o, "0") != 0) ? 1 : 0;
		}
		if (fp_round_probe == 1) {
			const int rmode = fegetround();
			fprintf(stderr, "[EMULOP-FP-ROUND] selector=%d round=%d nearest=%d match=%d\n",
			        selector, rmode, FE_TONEAREST, rmode == FE_TONEAREST ? 1 : 0);
		}
	}
#endif
	// NS_M18_MEM_PRUNE (default-off): every EMUL_OP dispatch is genuine EMUL_OP
	// mode, so this is the widest reachable trigger surface for the guest-reclaim
	// prune — it covers the VBL EMUL_OP (once the boot warm-starts) AND the
	// EMUL_OPs the NewWorld boot already reaches pre-warm-start (ADB/Time Mgr).
	// The tick self-guards on cadence + a valid target-zone pointer, and is
	// re-entrancy protected, so it is a safe no-op when the gate is off or the
	// Memory Manager is not yet up.
	m18_mem_prune_tick();
	switch (selector) {
		case OP_BREAK:				// Breakpoint
			printf("*** Breakpoint\n");
			Dump68kRegs(r);
			break;


		case OP_XPRAM1: {			// Read/write from/to XPRam
			uint32 len = r->d[3];
			int ofs = len & 0xffff;
			len >>= 16;
			const bool is_write = (len & 0x8000u) != 0;
			const uint32 actual_len = is_write ? (len & 0x7fffu) : len;
			const uint32 buf_addr = r->a[3];
			D(bug("XPRAMReadWrite d3: %08lx, a3: %08lx\n", (unsigned long)r->d[3], (unsigned long)buf_addr));
			if (actual_len > 0 &&
			    !hle_guest_fields_ok_access(NS_HLE_SITE(XPRAM_BUF), buf_addr, actual_len,
			                                is_write ? VMGB_ACCESS_READ : VMGB_ACCESS_WRITE)) {
				r->d[0] = (uint32)-50;	// paramErr: refuse out-of-bounds/unmapped guest buffer
				break;
			}
			if (is_write) {
				uint8 trace_bytes[32];
				const uint32 trace_len = actual_len < 32u ? actual_len : 32u;
				for (uint32 i = 0; i < trace_len; i++)
					trace_bytes[i] = ReadMacInt8(buf_addr + i);
				xpram_trace("XPRAM1-write", pc, ofs, actual_len, trace_bytes, true);
				for (uint32 i = 0; i < actual_len; i++)
					XPRAM[((ofs + i) & 0xff) + 0x1300] = ReadMacInt8(buf_addr + i);
			} else {
				xpram_trace("XPRAM1-read", pc, ofs, actual_len, XPRAM + ((ofs & 0xff) + 0x1300), false);
				for (uint32 i = 0; i < actual_len; i++)
					WriteMacInt8(buf_addr + i, XPRAM[((ofs + i) & 0xff) + 0x1300]);
			}
			break;
		}

		case OP_XPRAM2:				// Read from XPRam
			xpram_trace("XPRAM2-read", pc, r->d[1] & 0xff, 1, XPRAM + ((r->d[1] & 0xff) + 0x1300), false);
			r->d[1] = XPRAM[(r->d[1] & 0xff) + 0x1300];
			break;

		case OP_XPRAM3: {			// Write to XPRam
			uint8 v = (uint8)r->d[2];
			xpram_trace("XPRAM3-write", pc, r->d[1] & 0xff, 1, &v, true);
			XPRAM[(r->d[1] & 0xff) + 0x1300] = r->d[2];
			break;
		}

		case OP_NVRAM1: {			// Read from NVRAM
			int ofs = r->d[0];
			xpram_trace("NVRAM1-read", pc, (ofs - 0x1300) & 0xff, 1, XPRAM + (ofs & 0x1fff), false);
			r->d[0] = XPRAM[ofs & 0x1fff];
			bool localtalk = !(XPRAM[0x13e0] || XPRAM[0x13e1]);	// LocalTalk enabled?
			switch (ofs) {
				case 0x13e0:			// Disable LocalTalk (use EtherTalk instead)
					if (localtalk)
						r->d[0] = 0x00;
					break;
				case 0x13e1:
					if (localtalk)
						r->d[0] = 0x01;
					break;
				case 0x13e2:
					if (localtalk)
						r->d[0] = 0x00;
					break;
				case 0x13e3:
					if (localtalk)
						r->d[0] = 0x0a;
					break;
			}
			break;
		}

		case OP_NVRAM2: {			// Write to NVRAM
			uint8 v = (uint8)r->d[1];
			xpram_trace("NVRAM2-write", pc, (r->d[0] - 0x1300) & 0xff, 1, &v, true);
			XPRAM[r->d[0] & 0x1fff] = r->d[1];
			break;
		}

		case OP_NVRAM3:				// Read/write from/to NVRAM
			if (r->d[3]) {
				xpram_trace("NVRAM3-read", pc, r->d[4] & 0xff, 1, XPRAM + ((r->d[4] + 0x1300) & 0x1fff), false);
				r->d[0] = XPRAM[(r->d[4] + 0x1300) & 0x1fff];
			} else {
				uint8 v = (uint8)r->d[5];
				xpram_trace("NVRAM3-write", pc, r->d[4] & 0xff, 1, &v, true);
				XPRAM[(r->d[4] + 0x1300) & 0x1fff] = r->d[5];
				r->d[0] = 0;
			}
			break;

		case OP_FIX_MEMTOP: {
			D(bug("Fix MemTop\n"));
			WriteMacInt32(BootGlobsAddr - 20, RAMBase + RAMSize);	// MemTop
			r->a[6] = RAMBase + RAMSize;
			break;
		}


		case OP_FIX_MEMSIZE: {		// Fixes physical/logical RAM size during startup
			D(bug("Fix MemSize\n"));
			uint32 diff = ReadMacInt32(0x1ef8) - ReadMacInt32(0x1ef4);
			WriteMacInt32(0x1ef8, RAMSize);			// Physical RAM size
			WriteMacInt32(0x1ef4, RAMSize - diff);	// Logical RAM size
			break;
		}

		case OP_FIX_BOOTSTACK:		// Fixes boot stack pointer in boot 3 resource
			D(bug("Fix BootStack\n"));
			/* #2847 B-prime E4: under XLATE, run the instruction this EmulOp replaced
			 * (boot 3's movea.l a1,a7) instead of the legacy override.
			 * WHY (technical): the legacy treatment forces a1=a7=RAMBase+RAMSize*3/4, a
			 * PHYSICAL RAM figure from the days RAMBase was not 0.  Under XLATE the guest
			 * runs in its own logical map, and with VM on the Process Manager computes
			 * a1 = 3/4 of the LOGICAL MemTop (0x0c0c0000 on the 256 MiB VM-on arm) and
			 * page-touches the stack window below it (68k tst.b/suba/dbra loop just
			 * before this word) so the new stack is resident.  The override moved the
			 * stack to 0x0c000000, outside that window: the first push faulted, and the
			 * emulator built the bus-error frame on the same non-resident stack, a
			 * double fault the emulator traps (twnei at 0x6806d444) -> SuspendBlueTask ->
			 * NanoKernel debugger (E4 V1-V4).  WHY (plain): with real memory mapping on,
			 * let the Mac put its stack where it prepared it.
			 * NOT established: the authentic value is right under the paravirtual/flat
			 * lanes (RAMBase may be non-zero there), so those keep the legacy path and
			 * the #1575 contract receipts unchanged. */
			if (&ns_xlate_armed != NULL && ns_xlate_armed) {
				static unsigned s_xl_bootstack_receipts;
				if (s_xl_bootstack_receipts++ < 4)
					fprintf(stderr, "[XLATE] BOOTSTACK authentic movea.l a1,a7 pc=%08x a1=%08x "
					        "a7=%08x->%08x (legacy override 3/4 RAMSize=%08x not applied)\n",
					        pc, r->a[1], r->a[7], r->a[1], RAMBase + RAMSize / 4u * 3u);
				r->a[7] = r->a[1];
				break;
			}
			NsBootStackResourceHandle(pc, RAMBase, RAMSize, &r->a[1], &r->a[7]);
			break;

		case OP_SONY_OPEN:			// Floppy driver functions
			r->d[0] = SonyOpen(r->a[0], r->a[1]);
			break;
		case OP_SONY_PRIME:
			r->d[0] = SonyPrime(r->a[0], r->a[1]);
			break;
		case OP_SONY_CONTROL:
			r->d[0] = SonyControl(r->a[0], r->a[1]);
			break;
		case OP_SONY_STATUS:
			r->d[0] = SonyStatus(r->a[0], r->a[1]);
			break;

		case OP_DISK_OPEN:			// Disk driver functions
			r->d[0] = DiskOpen(r->a[0], r->a[1]);
			break;
		case OP_DISK_PRIME:
			r->d[0] = DiskPrime(r->a[0], r->a[1]);
			break;
		case OP_DISK_CONTROL:
			r->d[0] = DiskControl(r->a[0], r->a[1]);
			break;
		case OP_DISK_STATUS:
			r->d[0] = DiskStatus(r->a[0], r->a[1]);
			break;

		case OP_CDROM_OPEN:			// CD-ROM driver functions
			r->d[0] = CDROMOpen(r->a[0], r->a[1]);
			break;
		case OP_CDROM_PRIME:
			r->d[0] = CDROMPrime(r->a[0], r->a[1]);
			break;
		case OP_CDROM_CONTROL:
			r->d[0] = CDROMControl(r->a[0], r->a[1]);
			break;
		case OP_CDROM_STATUS:
			r->d[0] = CDROMStatus(r->a[0], r->a[1]);
			break;

		case OP_AUDIO_DISPATCH:		// Audio component functions
			// #992's moreRtn wrapper reuses this established EmulOp with a
			// private A3 tag; ordinary component dispatch remains byte-identical.
			if (!AudioNativeRefillEmulOp(r->a[3], r->a[4]))
				r->d[0] = AudioDispatch(r->a[3], r->a[4]);
			break;

		case OP_SOUNDIN_OPEN:		// Sound input driver functions
			r->d[0] = SoundInOpen(r->a[0], r->a[1]);
			break;
		case OP_SOUNDIN_PRIME:
			if (r->a[0] == 0u && r->d[0] == FOURCC('S','I','T','M')) {
				uint32 dt_out = 0;
				r->d[0] = SoundInTmPoll(&dt_out);
				if (r->d[0] == 2u)
					r->a[0] = dt_out;
			} else {
				r->d[0] = SoundInPrime(r->a[0], r->a[1]);
			}
			break;
		case OP_SOUNDIN_CONTROL:
			r->d[0] = SoundInControl(r->a[0], r->a[1]);
			break;
		case OP_SOUNDIN_STATUS:
			r->d[0] = SoundInStatus(r->a[0], r->a[1]);
			break;
		case OP_SOUNDIN_CLOSE:
			r->d[0] = SoundInClose(r->a[0], r->a[1]);
			break;

		case OP_ADBOP: {			// ADBOp() replacement
			/* #1967: A0 is the ADBOpBlock; its first long is the data buffer
			 * pointer the guest stored there, and ADBOp() reads/writes that
			 * buffer through ONE host pointer (a count byte plus at most 8
			 * register bytes: Talk R1 writes data[0..8], adb.cpp).  Under guest
			 * VM-on either address can be a logical one above RAMSize that the
			 * flat accessor cannot translate (#1691 shape), so each is resolved
			 * or refused.  REFUSAL = ADBOp() is not called: no byte moves, and
			 * the 68k glue still runs the completion routine (rom_patches.cpp
			 * ADBOp stub), which sees the buffer as it was.  This EmulOp has no
			 * error channel, so a refusal is not an error return; it replaces a
			 * host SIGSEGV with one skipped ADB transaction.
			 * Reach: post-publish depth-1 fe5f arrives once per VM-on run (230
			 * of 249 retained HIST logs), so this is boot-path. */
			const uint32 adb_block = r->a[0];
			if (!hle_guest_fields_ok(NS_HLE_SITE(ADB_OP_BLOCK), adb_block, 4))
				break;
			/* ADBOp() touches the buffer only for Listen (cmd 2) and Talk
			 * (cmd 3) of a non-reset op (adb.cpp).  SendReset and Flush pass a
			 * NULL dataBuffPtr, which is not an address at all: resolving it
			 * refused SendReset on the OldWorld e2e arm (RAMBase 0x10000000,
			 * #1967 B1) and skipped the ADB state reset.  So only an op that
			 * will touch the buffer asks; the others keep the flat pointer,
			 * which ADBOp() never dereferences. */
			const uint8 adb_op = (uint8)r->d[0];
			const bool adb_touches_buf = (adb_op & 0x0f) != 0 && ((adb_op >> 2) & 3) >= 2;
			const uint32 adb_buf_addr = ReadMacInt32(adb_block);
			if (!adb_touches_buf) {
				ADBOp(r->d[0], Mac2HostAddr(adb_buf_addr));
				break;
			}
			if (!hle_guest_fields_ok(NS_HLE_SITE(ADB_OP_BUF), adb_buf_addr, 9))
				break;
			uint8 adb_buf[9];
			for (uint32 i = 0; i < 9; ++i)
				adb_buf[i] = ReadMacInt8(adb_buf_addr + i);
			ADBOp(r->d[0], adb_buf);
			if (((adb_op >> 2) & 3) == 3) {
				for (uint32 i = 0; i < 9; ++i)
					WriteMacInt8(adb_buf_addr + i, adb_buf[i]);
			}
			break;
		}

		case OP_INSTIME:			// InsTime() replacement
			r->d[0] = InsTime(r->a[0], r->d[1]);
			break;
		case OP_RMVTIME:			// RmvTime() replacement
			r->d[0] = RmvTime(r->a[0]);
			break;
		case OP_PRIMETIME:			// PrimeTime() replacement
			r->d[0] = PrimeTime(r->a[0], r->d[0]);
			break;

		case OP_MICROSECONDS:		// Microseconds() replacement
			Microseconds(r->a[0], r->d[0]);
			/* #1953 (NS_DETLOG, default off): the returned 64-bit count is guest clock
			 * (host time x NS_TIME_SCALE) and lands in A0:D0, where the caller can branch on
			 * it.  CPU ring: EmulOps run on the CPU thread.  NOT established: which 68k
			 * caller asked (pc is the PPC side of the emulator; see ns_detlog.h). */
			if (ns_detlog_armed())
				ns_detlog_cpu_here(NS_DETLOG_K_MICROSECONDS,
				                   ((uint64_t)r->a[0] << 32) | (uint64_t)r->d[0], 0, 1);
			break;

		case OP_ZERO_SCRAP:			// ZeroScrap() patch
			ZeroScrap();
			break;

		/* #1967/#2871: PutScrap/GetScrap/DebugStr read their arguments off the 68k
		 * stack (A7+4..A7+15).  Under Coherent VM-on, PutScrap buffers (often
		 * hundreds of KiB) and DebugStr Pascal strings can cross discontiguous
		 * 4 KiB physical pages, so both validate page-wise and stage across
		 * page boundaries when discontiguous. */
		case OP_PUT_SCRAP: {		// PutScrap() patch
			if (!hle_guest_fields_ok(NS_HLE_SITE(EMULOP_STACK), r->a[7] + 4, 12))
				break;
			const uint32 scrap_addr = ReadMacInt32(r->a[7] + 4);
			const uint32 scrap_type = ReadMacInt32(r->a[7] + 8);
			const int32 scrap_len = (int32)ReadMacInt32(r->a[7] + 12);
			/* PutScrap() ignores length <= 0 (clip_macosx64.mm), so only a
			 * positive length names bytes to resolve. Cap at 64 MiB so a
			 * crafted PutScrap length cannot trigger a multi-GiB staging alloc. */
			if (scrap_len <= 0) {
				PutScrap(scrap_type, nullptr, scrap_len);
				break;
			}
			static constexpr int32 kMaxScrapPutBytes = 64 * 1024 * 1024;
			if (scrap_len > kMaxScrapPutBytes)
				break;
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(SCRAP_PUT_BUF), scrap_addr,
			                                (uint32)scrap_len, VMGB_ACCESS_READ))
				break;
			uint8 *const direct = ns_m18_hle_guest_buffer_xlate_on()
			    ? vm_guest_buffer_host_access_ex(scrap_addr, (uint32)scrap_len,
			                                     VMGB_ACCESS_READ, NULL, NULL, NULL)
			    : Mac2HostAddr(scrap_addr);
			if (direct != NULL) {
				PutScrap(scrap_type, direct, scrap_len);
			} else {
				std::vector<uint8> staged((size_t)scrap_len);
				uint32 remaining = (uint32)scrap_len;
				uint32 cur = scrap_addr;
				uint8 *dst = staged.data();
				bool ok = true;
				while (remaining > 0) {
					const uint32 page_rem = 0x1000u - (cur & 0xfffu);
					const uint32 chunk = remaining < page_rem ? remaining : page_rem;
					const uint8 *const host = vm_guest_buffer_host_access_ex(
					    cur, chunk, VMGB_ACCESS_READ, NULL, NULL, NULL);
					if (host == NULL) {
						ok = false;
						break;
					}
					memcpy(dst, host, chunk);
					cur += chunk;
					dst += chunk;
					remaining -= chunk;
				}
				if (ok)
					PutScrap(scrap_type, staged.data(), scrap_len);
			}
			break;
		}

		case OP_GET_SCRAP: {		// GetScrap() staged-import stub step (#3741)
			/* INVARIANT: host-only. The stub (scrap_import_stub_bytes.hpp) makes
			 * every guest call itself at the GetScrap trap's depth; nothing here
			 * may Execute68k: a nested guest call runs at depth 2 with DEC and
			 * external interrupts deferred, and a large nested PutScrap that
			 * waited on one of them never returned, VM on or off (#3741). The
			 * caller's stack arguments are not read: the ROM GetScrap the stub
			 * jumps to consumes them unchanged. Fail closed without the magic:
			 * a stub this build did not write must not drive a step. */
			if (r->d[2] != kScrapImportMagic) {
				static unsigned unrouted = 0;
				if (++unrouted <= 4)
					fprintf(stderr, "[CLIPBOARD] REFUSED: OP_GET_SCRAP without the staged-import "
					        "magic (d1=%08x d2=%08x); no import\n", r->d[1], r->d[2]);
				r->d[0] = 0;
				break;
			}
			switch (r->d[1]) {
			case kScrapImportStepStage:
				/* CurrentA5 ($904), A7 and Ticks ($16A) identify the caller (stale-replay check). */
				r->d[0] = ClipImportStage(ReadMacInt32(0x904), r->a[7], ReadMacInt32(0x16a)) ? 1 : 0;
				break;
			case kScrapImportStepConvert:
				r->d[0] = ClipImportConvert((int32)r->d[0], (int32)r->a[0]);
				break;
			case kScrapImportStepNext:
				r->d[0] = ClipImportNextLength();
				break;
			case kScrapImportStepFill: {
				/* A0 = the stub's NewPtrSysClear block (NIL on memFullErr). Copy
				 * the current item in page by page with write intent, the same
				 * resolve-or-refuse rule as OP_PUT_SCRAP's read side: under
				 * Coherent VM-on the block may span discontiguous 4 KiB pages.
				 * Any refused page skips the item (the stub then disposes the
				 * block without calling PutScrap), so no partial scrap entry. */
				uint32 type = 0, len = 0;
				const uint8 *src = ClipImportCurrent(&type, &len);
				const uint32 block = r->a[0];
				bool ok = src != NULL && len != 0 && block != 0;
				if (ok && !hle_guest_fields_ok_access(NS_HLE_SITE(SCRAP_IMPORT_FILL), block, len,
				                                      VMGB_ACCESS_WRITE))
					ok = false;
				if (ok && !ns_m18_hle_guest_buffer_xlate_on()) {
					Host2Mac_memcpy(block, src, len);
				} else if (ok) {
					uint32 remaining = len, cur = block;
					const uint8 *s = src;
					while (remaining > 0) {
						const uint32 page_rem = 0x1000u - (cur & 0xfffu);
						const uint32 chunk = remaining < page_rem ? remaining : page_rem;
						uint8 *const host = vm_guest_buffer_host_access_ex(
						    cur, chunk, VMGB_ACCESS_WRITE, NULL, NULL, NULL);
						if (host == NULL) {
							ok = false;
							break;
						}
						memcpy(host, s, chunk);
						cur += chunk;
						s += chunk;
						remaining -= chunk;
					}
				}
				if (src != NULL && !ok) {
					static unsigned skips = 0;
					if (++skips <= 16)
						fprintf(stderr, "[CLIPBOARD] host import item skipped: type=%08x bytes=%u "
						        "reason=%s\n", type, len, block == 0 ? "guest-alloc-failed" : "guest-block-unwritable");
				}
				ClipImportFilled(ok, block != 0);
				r->d[0] = ok ? 1 : 0;
				if (ok) {
					r->d[1] = len;
					r->d[2] = type;
				}
				break;
			}
			case kScrapImportStepDone:
				ClipImportPutResult((int32)r->d[0]);
				break;
			case kScrapImportStepFinish:
				ClipImportFinish();
				break;
			default:
				r->d[0] = 0;
				break;
			}
			break;
		}

		case OP_DEBUG_STR: {		// DebugStr() shows warning message
			/* Validate the stack argument, then the length byte, then the whole
			 * Pascal string page-wise so strings crossing a discontiguous VM-on
			 * page boundary are never dropped. #1897: a string that starts
			 * "[VM-STATE]" is ours, so it always goes to stderr as a log line. */
			if (!hle_guest_fields_ok(NS_HLE_SITE(EMULOP_STACK), r->a[7] + 4, 4))
				break;
			const uint32 pstr_addr = ReadMacInt32(r->a[7] + 4);
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(DEBUG_STR), pstr_addr, 1, VMGB_ACCESS_READ))
				break;
			const uint8 pstr_len = ReadMacInt8(pstr_addr);
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(DEBUG_STR), pstr_addr, 1u + pstr_len, VMGB_ACCESS_READ))
				break;
			char str[256];
			for (uint32 i = 0; i < pstr_len; ++i)
				str[i] = (char)ReadMacInt8(pstr_addr + 1 + i);
			str[pstr_len] = 0;
			if (!uc3_mem_ops_wired) {
				unclassic.set_mem_ops(uc3_make_mem_ops());
				uc3_mem_ops_wired = true;
			}
			if (unclassic.dispatch(str, pstr_len, r->d))
				break;
			if (pstr_len >= 10 && memcmp(str, "[VM-STATE]", 10) == 0) {
				fprintf(stderr, "%.*s\n", (int)pstr_len, str);
				break;
			}
			/* Deliberately allowlist ONLY "devices.classicsoftware" for the
			 * GetClassicSoftware guest-to-host trigger: never forward arbitrary
			 * guest strings to host actions. Reuses OP_DEBUG_STR (0xfe67) rather
			 * than appending a selector so the sealed ROM compat plan stays unchanged. */
			static_assert(M68K_EMUL_OP_DEBUG_STR == 0xfe67,
				"GetClassicSoftware 68k stub expects M68K_EMUL_OP_DEBUG_STR == 0xfe67");
			static const char kHostClassicSoftware[] = "[SHEEPSTATION-ACTION]devices.classicsoftware";
			if (pstr_len == sizeof(kHostClassicSoftware) - 1 &&
			    memcmp(str, kHostClassicSoftware, sizeof(kHostClassicSoftware) - 1) == 0) {
#if !defined(_WIN32)
				r->d[0] = (ns_rpc_emit_guest_menu_action &&
				           ns_rpc_emit_guest_menu_action("devices.classicsoftware")) ? 1u : 0u;
#else
				r->d[0] = 0u;
#endif
				break;
			}
#if defined(__APPLE__)
            // Older settings dispatchers reject this reserved subcommand with
            // zero registers. Only the host can enable the private inbox.
            constexpr size_t prefix_size = sizeof(station_disk::prefix)-1;
            if (pstr_len >= prefix_size && !memcmp(str, station_disk::prefix, prefix_size)) {
                const char *share = PrefsFindString("extfs");
                // A live mount can appear after the startup preference check.
                const char *root = share && (!strcmp(share, "false") || !strcmp(share, "/dev/null")) &&
                    !PrefsFindString("extfs_root") && !ss_extfs_has_roots()
                    ? getenv("NS_STATION_INBOX") : nullptr;
                station_disk::Device disk{};
                disk.bytes = ns_station_ata_capacity(&disk.writable);
                uint32_t reply[4];
                station_service.dispatch(root, disk, ns_guest_settings_now_ms(),
                    reinterpret_cast<const unsigned char *>(str+prefix_size),
                    pstr_len-prefix_size, reply);
                for (int i=0; i<4; ++i) r->d[i]=reply[i];
                break;
            }
#endif
			/* Issue #35: In-guest SheepStation Settings bridge on OP_DEBUG_STR (0xfe67).
			 * Consumes every "[SHEEPSTATION-SETTINGS]..." request cleanly (zero guest RAM
			 * writes, strict allowlist + pre-queue rate limiter, never leaks to WarningAlert). */
			if (pstr_len >= 23 && memcmp(str, "[SHEEPSTATION-SETTINGS]", 23) == 0) {
#if !defined(_WIN32)
				const int sub_connected = (ns_rpc_has_event_subscriber && ns_rpc_has_event_subscriber()) ? 1 : 0;
#else
				const int sub_connected = 0;
#endif
				const NsGuestSettingsFallback fallback = ns_build_guest_settings_fallback();
				uint32_t out_d0 = 0u, out_d1 = 0u, out_d2 = 0u, out_d3 = 0u;
				ns_guest_settings_dispatch(
				    str, pstr_len, sub_connected, &fallback,
				    ns_guest_settings_now_ms(), ns_guest_settings_emit_trampoline,
				    &out_d0, &out_d1, &out_d2, &out_d3);
				r->d[0] = out_d0;
				r->d[1] = out_d1;
				r->d[2] = out_d2;
				r->d[3] = out_d3;
				break;
			}
			/* Issue #159 C2: Cooperative Guest Agent bridge on OP_DEBUG_STR (0xfe67).
			 * Consumes every "[SHEEPSTATION-AGENT]..." request cleanly (default-off
			 * unless NS_GUEST_AGENT_ARM=1 + 32-hex NS_GUEST_AGENT_NONCE; VM-safe
			 * bounded guest buffer checks; never leaks to WarningAlert). */
			if (pstr_len >= 20 && memcmp(str, "[SHEEPSTATION-AGENT]", 20) == 0) {
				ns_guest_agent_sync_config_once();
				GuestAgentMemOps mem_ops{};
				mem_ops.ram_base = static_cast<uint32_t>(RAMBase);
				mem_ops.ram_size = static_cast<uint32_t>(RAMSize);
				mem_ops.rom_base = static_cast<uint32_t>(ROMBase);
				mem_ops.rom_area_size = ROMBase != 0 ? static_cast<uint32_t>(ROM_AREA_SIZE) : 0u;
				mem_ops.sheepmem_base = uc3_sheepmem_base();
				mem_ops.sheepmem_size = uc3_sheepmem_size();
				mem_ops.kernel_data_base = static_cast<uint32_t>(KERNEL_DATA_BASE);
				mem_ops.kernel_data2_base = static_cast<uint32_t>(KERNEL_DATA2_BASE);
				mem_ops.kernel_area_size = KERNEL_AREA_SIZE;
#if defined(EMULATED_PPC) && EMULATED_PPC
				mem_ops.paged_vm_active = (&PagedMmuEnabled != nullptr) ? PagedMmuEnabled() : false;
#else
				mem_ops.paged_vm_active = false;
#endif
				mem_ops.is_mmio = ga_is_mmio;
				mem_ops.is_logical_mapped = ga_is_logical_mapped;
				mem_ops.resolve_span = ga_resolve_span;
				uint32_t out_regs[4] = {};
				ns_guest_agent_dispatch_0xfe67(
				    str, pstr_len, r->d[0], r->d[1], r->d[2], r->d[3],
				    ns_guest_agent_now_ms(), &mem_ops, out_regs);
				r->d[0] = out_regs[0];
				r->d[1] = out_regs[1];
				r->d[2] = out_regs[2];
				r->d[3] = out_regs[3];
				break;
			}
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
			/* In-guest [SHEEPSTATION-TESTBENCH] verdict channel on OP_DEBUG_STR (0xfe67).
			 * Gated on NS_TESTBENCH=1 so an ordinary guest cannot quit the emulator. */
			if (pstr_len >= 24 && memcmp(str, "[SHEEPSTATION-TESTBENCH]", 24) == 0) {
				const NsTestbenchDecision tb = ns_testbench_parse_and_decide(
				    str, pstr_len, getenv("NS_TESTBENCH"), getenv("NS_TESTBENCH_NONCE"));
				r->d[0] = tb.regs[0];
				r->d[1] = tb.regs[1];
				r->d[2] = tb.regs[2];
				r->d[3] = tb.regs[3];
				if (tb.kind == NS_TB_REPORT) {
					fprintf(stderr, "[TESTBENCH] rc=%u nonce=%s\n",
					        (unsigned)tb.rc, tb.nonce);
					fflush(stderr);
					if (NSSetFatalExitCode)
						NSSetFatalExitCode(NS_TB_EXIT_BASE + (int)tb.rc);
					RequestHostForceQuit();
				} else if (tb.kind == NS_TB_NONCE_MISMATCH) {
					fprintf(stderr, "[TESTBENCH] REFUSED nonce mismatch\n");
					fflush(stderr);
				} else if (tb.kind == NS_TB_MALFORMED) {
					fprintf(stderr, "[TESTBENCH] REFUSED malformed payload\n");
					fflush(stderr);
				}
				break;
			}
#endif
			/*
			 * Clean-room Phase 2 Guest Tools CursorDeviceMoveTo pointer channel on
			 * OP_DEBUG_STR (0xfe67).
			 *
			 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
			 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
			 * GPL-2.0-or-later):
			 *   - guest/tools-classic/agent.c (agent_pointer, agent_init, L777-816):
			 *     60 Hz Time Manager task querying host coordinates for CursorDeviceMoveTo
			 *   - src/devices.c & src/input.c: suppressing relative motion while direct
			 *     placement is active and gating button transitions on cursor arrival.
			 * Implemented independently over SheepStation's OP_DEBUG_STR (0xfe67) allowlist
			 * without modifying rom_compat_plan.hpp's sealed FE40..FE79 bridge.
			 */
			if (pstr_len >= 22 && memcmp(str, "[SHEEPSTATION-POINTER]", 22) == 0) {
				uint32_t active = 0;
				int32_t px = 0;
				int32_t py = 0;
#if !defined(_WIN32)
				if (ns_usb_pointer_guest_poll)
					(void)ns_usb_pointer_guest_poll(&active, &px, &py);
#endif
				r->d[0] = active;
				r->d[1] = (uint32_t)px;
				r->d[2] = (uint32_t)py;
				r->d[3] = 0x50545231u; /* 'PTR1' */
				break;
			}
			/* Registered opt-in host services (Hybrid, WebView) on OP_DEBUG_STR (0xfe67).
			 * Consumes any matching wire prefix cleanly and never leaks to WarningAlert. */
			ensure_host_services_registered();
			{
				Uc3GuestMemOps host_svc_mem_ops{};
#ifdef __APPLE__
				Uc3PeerPageFilter host_svc_uc_pages;
#endif
				uint32_t host_svc_d[4] = {};
				if (ns_host_services().dispatch_0xfe67(
				        str, pstr_len,
				        [&]() -> HostServiceDispatchCtx {
					        host_svc_mem_ops = uc3_make_mem_ops();
					        if (!uc3_mem_ops_wired) {
						        unclassic.set_mem_ops(host_svc_mem_ops);
						        uc3_mem_ops_wired = true;
					        }
#ifdef __APPLE__
					        unclassic.collectActivePeerPages(host_svc_uc_pages);
					        return HostServiceDispatchCtx(&host_svc_mem_ops, &host_svc_uc_pages);
#else
					        return HostServiceDispatchCtx(&host_svc_mem_ops, nullptr);
#endif
				        },
				        host_svc_d)) {
					for (int i = 0; i < 4; ++i)
						r->d[i] = host_svc_d[i];
					break;
				}
			}
			if (PrefsFindBool("nogui"))
				WarningAlert(str);
			break;
		}

		case OP_INSTALL_DRIVERS: {	// Patch to install our own drivers during startup
			// #2847 option (ii) D0: on the native-display NewWorld product this selector is
			// otherwise never patched into the ROM (#336 keeps the genuine 0x500009c4
			// routine), so when NS_II_BOOT_DISK_HLE has written its seam
			// (NsIiBootDiskPatchSeam), the ONLY OP_INSTALL_DRIVERS on the boot is that seam.
			// WHY reuse this selector rather than append one: the sealed plan models exactly
			// 58 genuine ROM dispatcher rows FE40..FE79 (rom_compat_plan.hpp
			// "emul-opcode-bridge"), so a 56th 68k selector would need a new plan schema.
			// WHY bypass the body below: it would also re-point DebugStr (0x1dfc) and run
			// the #42 skip prints, side effects the product boot never has.  The seam does
			// only the .Disk install.  Default OFF: the predicate is false unless armed.
			if (NsIiBootDiskSeamOwnsInstallDriversOp()) {
				NsIiBootDiskInstall();
				// #2847 (ii) follow-up: only the 0x2c-byte StartLib stub reads a0 (it saved
				// the caller's a0 first and restores it); the 8-byte stub jumps straight to
				// 0x5002b69c, so a0 must stay the caller's there.
				if (NsIiBootDiskStartLibStub())
					r->a[0] = NsIiBootDiskStartLibBlock();
				break;
			}
			// FAITHFUL NewWorld skip (Operation NewSheep #42; POKE-LEDGER #11). Two of the three
			// things this classic-Mac patch does re-enter the 68k via a synchronous nested
			// Execute68k() that NEVER returns under NewWorld, hanging the HEAVY boot at this
			// EMUL_OP (arena 0x500009c6; dec_expiries frozen at 2, ring frozen). Same family as
			// the S37 PatchNameRegistry hang (POKE #10, aa93d22f):
			//   1. InstallDrivers() drives in the .Sony/.Disk/.AppleCD drivers — which are
			//      SheepShaver FABRICATIONS memcpy'd into ROM (rom_patches.cpp:3880-3890) — via
			//      the NewWorld-gated DrvrInstallRsrvMem A-trap (0xa43d, rom_patches.cpp:4298),
			//      whose nested Execute68kTrap() never returns.
			//   2. The MakeExecutable patch resolves FindLibSymbol("PrivateInterfaceLib") — which
			//      re-enters the 68k identically (the S37 hang shape) and also never returns.
			// NewWorld owns disk/IO via native ndrv loaded from the OF device tree (the S40
			// thrust), so the classic driver install is INAPPROPRIATE here; and the JIT
			// self-invalidates its translation cache on guest icbi/isync (ppc-jit.cpp:2775,
			// ppc-cpu.cpp:4578) so the MakeExecutable code-cache funnel is not needed for ndrv/
			// CFM-fragment coherence on this backend.
			//
			// Whole-classic skip — INTERVENTION-CONFIRMED A/B (#42; red-team's narrow-gate
			// alternative was REFUTED empirically: keeping MakeExecutable just moved the hang to
			// its FindLibSymbol). Gate-on (skip both): dec_expiries 2->1801 (scheduler ALIVE),
			// blocks 6058->6421, ring advances past 0x500009c6 to RAM code 0x10066722. The
			// DebugStr patch below has no nested-68k call, so it still runs. Paravirtual/OldWorld
			// path is byte-identical (guard is NewWorld-only).
			const bool skip_classic_drivers = MachineProfileIsNewWorld();

			// Install drivers
			if (!skip_classic_drivers) {
				InstallDrivers();
			} else {
				fprintf(stderr, "[ROMPATCH] SKIP InstallDrivers on NewWorld (#42: classic multi-driver HLE hangs in nested Execute68kTrap; NewWorld disk substrate is provided separately)\n");

				// ---- #194 disk-load substrate: Path-1 classic .Disk producer ----------------
				// WHY: epic #194 needs the boot disk's Drive Queue Element ([0x308]) linked so a
				//   NewWorld mount can find the volume. The full classic InstallDrivers() is
				//   skipped on NewWorld (#42 nested-Execute68kTrap hang), but the .Disk driver
				//   ALONE can be installed so the guest's own ROM Device-Manager Open runs
				//   _AddDrive ($A04E) and builds the DQE over shared/disk.cpp's synchronous reader.
				// WHY THIS WAY: sequence-faithful, not a forge — the DQE is written by real ROM
				//   AddDrive code (measured writer r24=0x500009c8), never a host store. This is the
				//   proven 8.6 mechanism; only the stub relocation is NewWorld-specific.
				// ALTERNATIVES REJECTED: (a) native dev_ata transport — NO-GO, measured: the boot
				//   .dsk is bare HFS (no APM driver partition) and keylargo drives via DBDMA not the
				//   PIO taskfile dev_ata models (A2 §5b); (b) host-writing [0x308]/DCE directly = the
				//   #209 forge (host forges the exact success signal); (c) restoring the ROM's
				//   bypassed .ATALoad earlier = sequence-forge and inert (it is DOWNSTREAM of the
				//   #201 park, A2 §5c).
				// HISTORY: this was BLOCKED by #201 (a #194-gated deadlock upstream of _MountVol).
				//   #201 closed 2026-07-12 and #194 closed 2026-07-24. Note this handler still only
				//   runs where OP_INSTALL_DRIVERS is patched in, which the NewWorld NATIVE-DISPLAY
				//   profile deliberately is not (#336) — that profile reaches the same installer
				//   through ns_disk_classic_nw_install_tick() on the idle seam instead (#1010).
				// EXPLICIT NS_M18_DISK_CLASSIC=1 ONLY, deliberately - NOT the new default.
				//
				// #1012 flipped NS_M18_DISK_CLASSIC to default ON, but only for the IDLE-SEAM
				// call site (ns_disk_classic_nw_install_tick), which is the one that has been
				// measured.  THIS is the BOOT-TIME install, which #1010 explicitly did not
				// attempt and which is where #42's nested-Execute68kTrap history lives.  Letting
				// the new default reach it would silently enable an unmeasured seam on every
				// profile that patches OP_INSTALL_DRIVERS in.  MachineEnvFlag() is false when the
				// variable is unset, which is exactly the "explicit only" behaviour wanted here -
				// so this line does not change, and this comment is why it must not.
				// NewWorld-only; OldWorld path untouched.
				// PR #211 (https://github.com/khawkins98/NewSheep/pull/211); issue #194.
				if (MachineEnvFlag("NS_M18_DISK_CLASSIC")) {
					fprintf(stderr, "[DISK-CLASSIC] NS_M18_DISK_CLASSIC=1 - installing classic .Disk (guest _AddDrive path)\n");
					InstallDiskClassicNW();
				}
			}

			// Patch MakeExecutable()
			if (!skip_classic_drivers) {
				MakeExecutableTvec = FindLibSymbol("\023PrivateInterfaceLib", "\016MakeExecutable");
				D(bug("MakeExecutable TVECT at %08x\n", MakeExecutableTvec));
				WriteMacInt32(MakeExecutableTvec, NativeFunction(NATIVE_MAKE_EXECUTABLE));
#if !EMULATED_PPC
				WriteMacInt32(MakeExecutableTvec + 4, (uint32)TOC);
#endif
			} else {
				fprintf(stderr, "[ROMPATCH] SKIP MakeExecutable patch on NewWorld (#42: FindLibSymbol(PrivateInterfaceLib) re-enters 68k and hangs; JIT icbi/isync covers code-cache coherence)\n");
			}

			// Patch DebugStr()
			static const uint8 proc_template[] = {
				M68K_EMUL_OP_DEBUG_STR >> 8, M68K_EMUL_OP_DEBUG_STR & 0xFF,
				0x4e, 0x74,			// rtd	#4
				0x00, 0x04
			};
			BUILD_SHEEPSHAVER_PROCEDURE(proc);
			WriteMacInt32(0x1dfc, proc);

			// S40 (#48) ROUTE 1 build step 0 — NameRegistry-create smoke test.
			// We are in MODE_EMUL_OP here, so nested Execute68k is sanctioned.
			// Gated NS_M18_NR_CREATE_SMOKE ∧ NewWorld, one-shot, default-off.
			ns_m18_nr_create_smoke();
			break;
		}

		case OP_NAME_REGISTRY:		// Patch Name Registry and initialize CallUniversalProc
			r->d[0] = (uint32)-1;
			PatchNameRegistry();
			InitCallUniversalProc();
			break;

		case OP_RESET:				// Early in MacOS reset
			D(bug("*** RESET ***\n"));
			tick_inhibit = true;
			EmulOpResetGuestServices();
#ifdef USE_SDL_AUDIO
			PlayStartupSound();
#endif
			// Enable DR emulator (disabled for now)
			if (PrefsFindBool("jit68k") && 0) {
				D(bug("DR activated\n"));
				WriteMacInt32(KernelDataAddr + 0x17a0, 3);		// Prepare for DR emulator activation
				WriteMacInt32(KernelDataAddr + 0x17c0, DR_CACHE_BASE);
				WriteMacInt32(KernelDataAddr + 0x17c4, DR_CACHE_SIZE);
				WriteMacInt32(KernelDataAddr + 0x1b04, DR_CACHE_BASE);
				WriteMacInt32(KernelDataAddr + 0x1b00, DR_EMULATOR_BASE);
				memcpy((void *)DR_EMULATOR_BASE, (void *)(ROMBase + 0x370000), DR_EMULATOR_SIZE);
				MakeExecutable(0, DR_EMULATOR_BASE, DR_EMULATOR_SIZE);
			}
			tick_inhibit = false;
			break;

		case OP_IRQ:			// Level 1 interrupt
			/* #284 (NS_IRQ_TRACE=1, default-OFF): is the FAITHFUL 60Hz rail alive?
			 *
			 * OP_IRQ is the terminus of the documented chain
			 *     CHRP level-1 @0xec50 -> via_int -> OP_IRQ -> Ticks
			 * and it is the ONLY thing that calls ClearInterruptFlag(INTFLAG_VIA) --
			 * which is what RE-ARMS the once-per-edge host latch. If OP_IRQ never
			 * runs, the latch never re-arms, exactly ONE interrupt is ever delivered
			 * (measured: edges=1, eois=0), Ticks is never incremented by the ROM, and
			 * a host thread has to fake it (POKE #19). So "is OP_IRQ reached, and is
			 * HasMacStarted() true?" is THE question for the whole milestone: it
			 * separates "the rail is broken upstream (NK never dispatches to 68k
			 * level-1)" from "the rail runs but HasMacStarted() gates the body off".
			 * HasMacStarted() == (ReadMacInt32(0xcfc) == 'WLSC'), the warm-start flag. */
			{
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
				static int s_irq_trace = -1;
				if (s_irq_trace < 0) {
					const char *e = getenv("NS_IRQ_TRACE");
					s_irq_trace = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
				}
				static int s_irq_n = 0;
				if (s_irq_trace && s_irq_n < 8) {
					s_irq_n++;
					fprintf(stderr, "[IRQ-TRACE] OP_IRQ #%d REACHED: HasMacStarted=%d "
					        "(warmflag[0xcfc]=0x%08x, want 0x574c5343) InterruptFlags=0x%x VIA=%d\n",
					        s_irq_n, (int)HasMacStarted(), (unsigned)ReadMacInt32(0xcfc),
					        (unsigned)InterruptFlags, (InterruptFlags & INTFLAG_VIA) ? 1 : 0);
					fflush(stderr);
				}
#endif
			}
			/* #2851 PK-10: newclassic reaches OP_IRQ only from the PK's level-1
			 * stub (0x2fd840, fronting 0x5000ed08 via 0x5000bbc8), on every 68k
			 * hardware level-1 entry. The PseudoKernel owns the IPL cell it posted
			 * at [KDP+0x67c] and the tick (PkVblIrqService clears the cell; d0=1 ->
			 * the ROM body runs Ticks++ and VBLQueue).
			 * ADB is drained here too, at a genuine 68k interrupt level, so input
			 * reaches boot-time modal loops that never call SynchIdleTime. Video
			 * VBL and timers stay with the PK host poll. */
			if (MachineProfileIsNewClassic()) {
				r->d[0] = PkVblIrqService();
				if (InterruptFlags & INTFLAG_ETHER) {
					static bool eth_rx = false;
					if (!eth_rx) {
						eth_rx = true;
						fprintf(stderr, "[PK-DEV] Ethernet IRQ drained at 68k level 1 (OP_IRQ)\n");
					}
					ClearInterruptFlag(INTFLAG_ETHER);
					ExecuteNative(NATIVE_ETHER_IRQ);
				}
				if (InterruptFlags & INTFLAG_ADB) {
					static bool rx = false;
					if (!rx) {
						rx = true;
						fprintf(stderr, "[PK-DEV] ADB input drained at 68k level 1 (OP_IRQ via the VBL rail)\n");
					}
					ClearInterruptFlag(INTFLAG_ADB);
					PkTicksRefresh();	/* #2851: stamp input with a current Ticks (double-click) */
					ADBInterrupt();
				}
				if (InterruptFlags & INTFLAG_SOUNDIN) {
					ClearInterruptFlag(INTFLAG_SOUNDIN);
					SoundInInterrupt();
				}
				/* #2851: after the ADB drain, so a move staged this tick is
				 * drawn this tick. Only on a due tick (60 Hz), the cadence a
				 * display VBL interrupt would have; see PkVblCursorService. */
				if (r->d[0])
					PkVblCursorService();
				break;
			}
			WriteMacInt16(ReadMacInt32(KernelDataAddr + 0x67c), 0);	// Clear interrupt
			r->d[0] = 0;
			if (HasMacStarted()) {
				if (InterruptFlags & INTFLAG_VIA) {
					ClearInterruptFlag(INTFLAG_VIA);
#if !PRECISE_TIMING
					TimerInterrupt();
#endif
					ExecuteNative(NATIVE_VIDEO_VBL);

					static int tick_counter = 0;
					if (++tick_counter >= 60) {
						tick_counter = 0;
						SonyInterrupt();
						DiskInterrupt();
						CDROMInterrupt();
					}

					r->d[0] = 1;		// Flag: 68k interrupt routine executes VBLTasks etc.
				}
				if (InterruptFlags & INTFLAG_SERIAL) {
					ClearInterruptFlag(INTFLAG_SERIAL);
					SerialInterrupt();
				}
				if (InterruptFlags & INTFLAG_ETHER) {
					ClearInterruptFlag(INTFLAG_ETHER);
					ExecuteNative(NATIVE_ETHER_IRQ);
				}
				if (InterruptFlags & INTFLAG_TIMER) {
					ClearInterruptFlag(INTFLAG_TIMER);
					TimerInterrupt();
				}
				if (InterruptFlags & INTFLAG_AUDIO) {
					ClearInterruptFlag(INTFLAG_AUDIO);
					AudioInterrupt();
				}
				if (InterruptFlags & INTFLAG_SOUNDIN) {
					ClearInterruptFlag(INTFLAG_SOUNDIN);
					SoundInInterrupt();
				}
				if (InterruptFlags & INTFLAG_ADB) {
					ClearInterruptFlag(INTFLAG_ADB);
					ADBInterrupt();
				}
			} else
				r->d[0] = 1;
			break;

		case OP_IRQ_NW: {		// Level 1 interrupt — frame-aware (NewWorld via_nw901_int patch)
			// 0x5000ed08 is reached both via 68k interrupt (exception frame on A7) and
			// via JSR during early 68k init (return address on A7).  Detect which case
			// from the high byte of [A7]:
			//   interrupt — 68020 short frame format/offset word: high byte = 0x00
			//   interrupt — 68000 SR first: high byte = 0x20-0x27 (supervisor + IPL mask)
			//   JSR from ROM (0x5000xxxx): high byte = 0x50
			// Threshold 0x40 splits them cleanly for our ROM layout.
			uint8 frame_hi = ReadMacInt8(r->a[7]);
			if (frame_hi >= 0x40) {
				// JSR caller: pop 4-byte return address, redirect PC to skip the rte
				uint32 ret = ReadMacInt32(r->a[7]);
				r->a[7] += 4;
				r->pc = ret;
				static int jsr_count = 0;
				if (++jsr_count <= 5) {
					fprintf(stderr, "[OP_IRQ_NW] JSR caller #%d: ret=%08x sp=%08x\n",
					        jsr_count, ret, r->a[7]);
					fflush(stderr);
				}
			} else {
				/* #681 plan-C seam probe. OP_IRQ_NW is the NewWorld level-1
				 * interrupt EmulOp and a genuine 68k interrupt context, which
				 * makes it the only safe place found so far to drive the cursor
				 * task from the host side. But Round 56 measured the OLD-world
				 * level-1 handler (0x5000ef20) never running on either arm, so
				 * "there is a NewWorld variant" is not evidence this one fires.
				 * Count it with the shared uptime axis before building anything
				 * on it: if it is not ~60Hz on the ATI arm, plan C dies here too. */
				{
					static uint64_t nw_irq_n = 0;
					static double nw_irq_first = -1.0, nw_irq_last = 0.0;
					const double t = ns_m18_uptime_s();
					if (nw_irq_first < 0.0) nw_irq_first = t;
					nw_irq_last = t;
					if (++nw_irq_n == 1) {
						static bool reg = false;
						if (!reg) {
							reg = true;
							atexit([]() {
								fprintf(stderr, "[OP-IRQ-NW] fired %llu times, "
								        "t=+%.1fs..+%.1fs -> %.1f Hz\n",
								        (unsigned long long)nw_irq_n,
								        nw_irq_first, nw_irq_last,
								        (nw_irq_last > nw_irq_first)
								          ? (double)nw_irq_n /
								            (nw_irq_last - nw_irq_first) : 0.0);
							});
						}
					}
				}
				// Interrupt path: run normal OP_IRQ work; rte fires on return.
				// NOTE: do NOT write to ReadMacInt32(KernelDataAddr+0x67c) here.
				// In NewWorld, [KDP+0x67c] = ECB+0x70 = the NK's interrupt-pending
				// halfword cell.  Writing 0 to it corrupts the NK's DEC scheduler:
				// the NK uses ECB+0x70 to track pending-interrupt state; clearing it
				// from the 68k side causes the NK to load DEC=0x7fffffff (idle mode)
				// instead of the normal short timeslice.  The NK manages this cell;
				// the 68k handler must leave it alone.
				r->d[0] = 0;
				if (HasMacStarted()) {
					if (InterruptFlags & INTFLAG_VIA) {
						ClearInterruptFlag(INTFLAG_VIA);
#if !PRECISE_TIMING
						TimerInterrupt();
#endif
						ExecuteNative(NATIVE_VIDEO_VBL);
						static int tick_counter_nw = 0;
						if (++tick_counter_nw >= 60) {
							tick_counter_nw = 0;
							SonyInterrupt();
							DiskInterrupt();
							CDROMInterrupt();
						}
						r->d[0] = 1;
					}
					if (InterruptFlags & INTFLAG_SERIAL) {
						ClearInterruptFlag(INTFLAG_SERIAL);
						SerialInterrupt();
					}
					if (InterruptFlags & INTFLAG_ETHER) {
						ClearInterruptFlag(INTFLAG_ETHER);
						ExecuteNative(NATIVE_ETHER_IRQ);
					}
					if (InterruptFlags & INTFLAG_TIMER) {
						ClearInterruptFlag(INTFLAG_TIMER);
						TimerInterrupt();
					}
					if (InterruptFlags & INTFLAG_AUDIO) {
						ClearInterruptFlag(INTFLAG_AUDIO);
						AudioInterrupt();
					}
					if (InterruptFlags & INTFLAG_SOUNDIN) {
						ClearInterruptFlag(INTFLAG_SOUNDIN);
						SoundInInterrupt();
					}
					if (InterruptFlags & INTFLAG_ADB) {
						ClearInterruptFlag(INTFLAG_ADB);
						ADBInterrupt();
					}
				} else
					r->d[0] = 1;
			}
			break;
		}

		case OP_SCSI_DISPATCH: {	// SCSIDispatch() replacement
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_STACK), r->a[7], 6, VMGB_ACCESS_READ) ||
			    r->a[7] > UINT32_MAX - 6u) {
				r->d[0] = (uint32)-50;
				break;
			}
			uint32 ret = ReadMacInt32(r->a[7]);
			uint16 sel = ReadMacInt16(r->a[7] + 4);
			r->a[7] += 6;
//			D(bug("SCSIDispatch(%d)\n", sel));
			int stack;
			auto stack_rw_ok = [&](uint32 arg_bytes) -> bool {
				if (r->a[7] > UINT32_MAX - arg_bytes - 2u)
					return false;
				if (arg_bytes > 0 &&
				    !hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_STACK), r->a[7], arg_bytes, VMGB_ACCESS_READ))
					return false;
				return hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_STACK), r->a[7] + arg_bytes, 2, VMGB_ACCESS_WRITE);
			};
			switch (sel) {
				case 0:		// SCSIReset
					stack = 0;
					if (stack_rw_ok(0))
						WriteMacInt16(r->a[7], SCSIReset());
					break;
				case 1:		// SCSIGet
					stack = 0;
					if (stack_rw_ok(0))
						WriteMacInt16(r->a[7], SCSIGet());
					break;
				case 2:		// SCSISelect
				case 11:	// SCSISelAtn
					stack = 2;
					if (stack_rw_ok(2))
						WriteMacInt16(r->a[7] + 2, SCSISelect(ReadMacInt8(r->a[7] + 1)));
					break;
				case 3:		// SCSICmd
					stack = 6;
					if (stack_rw_ok(6)) {
						const int cmd_len = (int)(int16)ReadMacInt16(r->a[7]);
						const uint32 cmd_addr = ReadMacInt32(r->a[7] + 2);
						int16 err;
						if (cmd_len != 6 && cmd_len != 10 && cmd_len != 12) {
							err = SCSICmd(cmd_len, nullptr);
						} else {
							uint8 *cmd_host = hle_guest_span_access(NS_HLE_SITE(SCSI_CDB), cmd_addr, (uint32)cmd_len, VMGB_ACCESS_READ);
							err = cmd_host ? SCSICmd(cmd_len, cmd_host) : 4; // scBadParmsErr
						}
						WriteMacInt16(r->a[7] + 6, err);
					}
					break;
				case 4:		// SCSIComplete
					stack = 12;
					if (stack_rw_ok(12))
						WriteMacInt16(r->a[7] + 12, SCSIComplete(ReadMacInt32(r->a[7]), ReadMacInt32(r->a[7] + 4), ReadMacInt32(r->a[7] + 8)));
					break;
				case 5:		// SCSIRead
				case 8:		// SCSIRBlind
					stack = 4;
					if (stack_rw_ok(4))
						WriteMacInt16(r->a[7] + 4, SCSIRead(ReadMacInt32(r->a[7])));
					break;
				case 6:		// SCSIWrite
				case 9:		// SCSIWBlind
					stack = 4;
					if (stack_rw_ok(4))
						WriteMacInt16(r->a[7] + 4, SCSIWrite(ReadMacInt32(r->a[7])));
					break;
				case 10:	// SCSIStat
					stack = 0;
					if (stack_rw_ok(0))
						WriteMacInt16(r->a[7], SCSIStat());
					break;
				case 12:	// SCSIMsgIn
					stack = 4;
					if (stack_rw_ok(4))
						WriteMacInt16(r->a[7] + 4, 0);
					break;
				case 13:	// SCSIMsgOut
					stack = 2;
					if (stack_rw_ok(2))
						WriteMacInt16(r->a[7] + 2, 0);
					break;
				case 14:	// SCSIMgrBusy
					stack = 0;
					if (stack_rw_ok(0))
						WriteMacInt16(r->a[7], SCSIMgrBusy());
					break;
				default:
					printf("FATAL: SCSIDispatch: illegal selector\n");
					stack = 0;
					//!! SysError(12)
			}
			r->a[0] = ret;
			if (r->a[7] <= UINT32_MAX - (uint32)stack)
				r->a[7] += stack;
			break;
		}

		case OP_SCSI_ATOMIC:		// SCSIAtomic() replacement
			D(bug("SCSIAtomic\n"));
			r->d[0] = (uint32)-7887;
			break;

		case OP_CHECK_SYSV: {		// Check we are not using MacOS < 8.1 with a NewWorld ROM
			r->a[1] = r->d[1];
			r->a[0] = ReadMacInt32(r->d[1]);
			uint32 sysv = ReadMacInt16(r->a[0]);
			D(bug("Detected MacOS version %d.%d.%d\n", (sysv >> 8) & 0xf, (sysv >> 4) & 0xf, sysv & 0xf));
			if (ROMType == ROMTYPE_NEWWORLD && sysv < 0x0801)
				r->d[1] = 0;
			break;
		}

		case OP_NTRB_17_PATCH:
			r->a[2] = ReadMacInt32(r->a[7]);
			r->a[7] += 4;
			if (ReadMacInt16(r->a[2] + 6) == 17)
				PatchNativeResourceManager();
			break;

		case OP_NTRB_17_PATCH2:
			r->a[7] += 8;
			PatchNativeResourceManager();
			break;

		case OP_NTRB_17_PATCH3:
			r->a[2] = ReadMacInt32(r->a[7]);
			r->a[7] += 4;
		 	D(bug("%d %d\n", ReadMacInt16(r->a[2]), ReadMacInt16(r->a[2] + 6)));
			if (ReadMacInt16(r->a[2]) == 11 && ReadMacInt16(r->a[2] + 6) == 17)
				PatchNativeResourceManager();
			break;

		case OP_NTRB_17_PATCH4:
			r->d[0] = ReadMacInt16(r->a[7]);
			r->a[7] += 2;
		 	D(bug("%d %d\n", ReadMacInt16(r->a[2]), ReadMacInt16(r->a[2] + 6)));
			if (ReadMacInt16(r->a[2]) == 11 && ReadMacInt16(r->a[2] + 6) == 17)
				PatchNativeResourceManager();
			break;

		case OP_CHECKLOAD: {		// vCheckLoad() patch
            // Revoke before servicing a pending End, even when resolution of
            // the replacement resource later fails. Preserve A7 during service.
            uint32 type = ReadMacInt32(r->a[7]);
            int16 id = ReadMacInt16(r->a[2]);
            NSVMHybridLoadScope vm_load(type,id);
			ns_publish_guest_host_signatures();
			// #632: optional alternate seam for the display-mode switch --
			// application task time rather than inside the event-loop wait.
			VideoServiceDynamicModeFromCheckLoad(r->a[5]);
			// S48 FM-1: OP_CHECKLOAD fires PRE-loader (post-OF-quiesce, before the
			// 0x50001980 walk) — measured 30x ahead of the walk. Fire the same
			// one-shot NR-create smoke from HERE (gated NS_M18_NR_SMOKE_AT_CHECKLOAD)
			// to test: does a node created at this pre-loader host MODE_EMUL_OP
			// context appear in the loader walk + get 'ndrv'-queried?
			{ const char *o = getenv("NS_M18_NR_SMOKE_AT_CHECKLOAD");
			  if (o && *o && *o != '0') ns_m18_nr_create_smoke(); }
			r->a[7] += 4;
			if (r->a[0] == 0)
				break;
			/* #1954: the 68k twin of #1772's native CheckLoad funnel, under the
			 * same NS_M18_HLE_GUEST_BUFFER_XLATE gate (default ON since #1883).
			 *
			 * WHY (technical).  A0 is a resource handle; the master pointer read
			 * out of it, the block-header size word at adr-8 and the `size`-byte
			 * payload CheckLoad scans are all guest pointers, and the flat
			 * ReadMacInt32/Mac2HostAddr accessors add VMBaseDiff with no bound.
			 * Post-publish the depth-1 bridge (default ON since #1946) delivers
			 * this EmulOp while guest VM is on, and the native twin has already
			 * been handed a handle above RAMSize (`[RSRC-CHECKLOAD] span=handle
			 * ... addr=10000250 ... REFUSED`, #1883 review 4.1).  A flat read of
			 * such a pointer walks off the NATMEM mapping and SIGSEGVs, the
			 * #1758 shape (#1760 class).
			 *
			 * WHY (plain).  The guest can hand us a resource that lives above
			 * the end of emulated RAM; reading it the flat way crashes the
			 * emulator instead of just skipping one compatibility patch.
			 *
			 * A refusal is the bare `break` this case already takes for a NULL
			 * handle or master pointer: skip patching THIS resource, nothing the
			 * guest must handle.  The stack pop above has already happened, so
			 * the 68k stub's frame is unchanged either way.  The resolver prints
			 * the bounded [RSRC-CHECKLOAD] ... site=emulop witness (first 8
			 * spans, plus a reserve of 8 refusals, separate from the native
			 * site's budget).
			 *
			 * NOT COVERED: the two stack reads above (type at A7, id at A2) stay
			 * flat -- they address the 68k stack frame the ROM stub just built,
			 * not a resource.  A refusal does NOT establish that the pointer is
			 * bogus (a consult miss and an identity mapping look alike; see
			 * vm_guest_buffer.h).  No fault on this path has been observed;
			 * the guard is preventive (#1954, SUSPECTED exposure).
			 *
			 * Same armed-only caveat as the native twin: on the SERVED_TRANSLATED
			 * path `p` is derived from the PHYSICAL address, so a Host2MacAddr()
			 * inside CheckLoad yields the physical EA; `adr` (passed as
			 * resource_ea) stays logical.  That path is only taken for a pointer
			 * the flat code would have faulted on.  In-RAM spans take the fast
			 * path and get the byte-identical Mac2HostAddr(adr) pointer. */
			uint32 adr;
			uint32 size;
			uint32 declared_size;
			uint16 *p;
			if (ns_m18_hle_guest_buffer_xlate_on()) {
				uint8 *payload;
				if (!ns_check_load_resolve(NS_CHECKLOAD_SITE_EMULOP, type, r->a[0], &adr, &size, &declared_size, &payload)) {
					ns_lodr_candidate_view(type,id,r->a[0],0,0,NULL,1,false);
					break;
				}
				p = (uint16 *)payload;
			} else {
				adr = ReadMacInt32(r->a[0]);
				if (adr == 0)
					break;
				p = (uint16 *)Mac2HostAddr(adr);
				/* Logical length, not the raw block size at adr-8: see
				 * ns_checkload_logical_size (rsrc_patches.cpp). */
				size = ns_checkload_logical_size(ReadMacInt32(adr - 12), ReadMacInt32(adr - 8), &declared_size);
			}
			/* ONE call site on purpose: #1575's coupling control
			 * (tools/test_bootstack_resource_coupling.py, "missing-emulop-handle")
			 * anchors on this exact line and requires it to be unique. */
			ns_lodr_candidate_view(type,id,r->a[0],adr,size,p,1,ns_m18_hle_guest_buffer_xlate_on());
			CheckLoad(type, id, p, size, declared_size, adr, r->a[0], vm_load.attempt);
			ns_check_load_stage_commit();   /* #2847 B-prime: no-op unless staged */
			break;
		}

		/* #1967: the ExtFS stubs are Pascal functions (EmulOp; RTD #10 / #16,
		 * extfs.cpp), so their arguments AND the result word are on the 68k
		 * stack: fe74 touches A7+4..A7+15, fe75 A7+4..A7+21.  #1958 guarded
		 * every pointer ExtFS reads out of those arguments but left these stack
		 * words flat.  The caller's stack is a guest logical address that VM-on
		 * can place above RAMSize, and fe75 is the most frequent guarded EmulOp
		 * on the recipe arm (149-273 depth-1 arrivals per run).
		 * Pre-call refusal prevents ExtFS service and result writes. Post-call
		 * refusal withholds only the result; service may already have run.  The guest
		 * then reads whatever its caller pushed there.  That is neither a
		 * success we report nor a forged error: it is the only non-faulting
		 * outcome, stated so a refused call is not mistaken for a served one. */
		case OP_EXTFS_COMM: {
			// Pascal arguments are READ-only; the separate result word is WRITE.
			// ExtFS can re-enter the guest, so copy arguments before calling it and
			// revalidate the result afterward. A pre-call grant cannot survive a remap.
			if (r->a[7] > UINT32_MAX - 16u) break;
			const uint32 result_addr = r->a[7] + 14;
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(EXTFS_COMM_STACK), r->a[7] + 4, 10, VMGB_ACCESS_READ) ||
			    !hle_guest_fields_ok_access(NS_HLE_SITE(EXTFS_COMM_STACK), result_addr, 2, VMGB_ACCESS_WRITE)) break;
			const uint16 message = ReadMacInt16(r->a[7] + 12);
			const uint32 parameter = ReadMacInt32(r->a[7] + 8);
			const uint32 globals = ReadMacInt32(r->a[7] + 4);
			const int16 result = ExtFSComm(message, parameter, globals);
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(EXTFS_COMM_STACK), result_addr, 2, VMGB_ACCESS_WRITE)) break;
			WriteMacInt16(result_addr, result);
			break;
		}

		case OP_EXTFS_HFS: {
			if (r->a[7] > UINT32_MAX - 22u) break;
			const uint32 result_addr = r->a[7] + 20;
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(EXTFS_HFS_STACK), r->a[7] + 4, 16, VMGB_ACCESS_READ) ||
			    !hle_guest_fields_ok_access(NS_HLE_SITE(EXTFS_HFS_STACK), result_addr, 2, VMGB_ACCESS_WRITE)) break;
			const uint32 hfs_parameter = ReadMacInt32(r->a[7] + 16);
			const uint16 selector = ReadMacInt16(r->a[7] + 14);
			const uint32 parameter = ReadMacInt32(r->a[7] + 10);
			const uint32 globals = ReadMacInt32(r->a[7] + 6);
			const uint16 message = ReadMacInt16(r->a[7] + 4);
			const ExtFSSaveTraceCall trace = ExtFSSaveTraceBegin(hfs_parameter, selector, parameter, message);
			const int16 result = ExtFSHFS(hfs_parameter, selector, parameter, globals, message);
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(EXTFS_HFS_STACK), result_addr, 2, VMGB_ACCESS_WRITE)) {
				ExtFSSaveTraceEnd(trace, result, false);
				break;
			}
			WriteMacInt16(result_addr, result);
			ExtFSSaveTraceEnd(trace, result, true);
			break;
		}

		case OP_VOLUME_MOUNT:
			ns_disk_volume_mount_step(r);
			break;

		case OP_IDLE_TIME: {
			ns_classic_watch_reset("idle");
			ns_idle_time_service(r->a[5]);
			r->a[0] = ReadMacInt32(0x2b6);
			const uint32 idle_pc = r->pc;
			ns_disk_volume_service_tick(r);
			if (r->pc == idle_pc)
				ns_soundin_newworld_install_tick(r);
			break;
		}

		case OP_IDLE_TIME_2: {
			ns_classic_watch_reset("idle");
			ns_idle_time_service(r->a[5]);		// some ROMs patch the 0x70fe SynchIdleTime variant (A5)
			r->d[0] = (uint32)-2;
			const uint32 idle_pc = r->pc;
			ns_disk_volume_service_tick(r);
			if (r->pc == idle_pc)
				ns_soundin_newworld_install_tick(r);
			break;
		}

		case OP_POWEROFF:			// Guest Mac OS shut down (Special > Shut Down)
			/* #2851 PK-8: on newclassic this selector also sits at the Egret ($A092)
			 * veneer (rom_patches.cpp) and the Cuda send primitive it leads to
			 * (pseudo_kernel.cpp, 0x9bfa; a0 = the packet). There it answers every command noErr, as the
			 * classic `moveq #0,d0; rts` patch did, receipts the first few, and hands a
			 * guest-authored PSEUDO/POWERDOWN (Egret PB: type byte 1, command 0x0A) to
			 * the host as the product's Cuda model would. NOT established: that any
			 * other command needed a real reply (none did before PK-8). */
			if ((g_pk_egret_veneer && pc - g_pk_egret_veneer <= 2u) ||
			    (g_pk_cuda_send && pc - g_pk_cuda_send <= 2u)) {
				static unsigned logged = 0, logged_sd = 0;
				const bool veneer = g_pk_egret_veneer && pc - g_pk_egret_veneer <= 2u;
				const uint32 pb = r->a[0];
				const bool pb_ok = pb >= 0x100 && pb < RAMSize - 8;   /* guest RAM only */
				const uint8 type = pb_ok ? ReadMacInt8(pb) : 0, cmd = pb_ok ? ReadMacInt8(pb + 1) : 0;
				/* First 12 of the run, and up to 32 more once a host shutdown is in
				 * progress, so the shutdown's packets are receipted even if their
				 * layout is not the one tested below. */
				const bool sd = !e2e_shutdown_idle() && logged_sd < 32;
				if (sd) logged_sd++;
				if (logged < 12 || sd || (type == 1 && cmd == 0x0a)) {
					logged++;
					fprintf(stderr, "[PK-DEV] %s #%u pb=%08x bytes=%08x%08x -> noErr%s\n",
					        veneer ? "Egret veneer" : "Cuda send", logged, (unsigned)pb,
					        pb_ok ? (unsigned)ReadMacInt32(pb) : 0u, pb_ok ? (unsigned)ReadMacInt32(pb + 4) : 0u,
					        (type == 1 && cmd == 0x0a) ? " (PSEUDO/POWERDOWN: host power-off intent)" : "");
				}
				if (type == 1 && cmd == 0x0a) {
					extern void ns_pk_cuda_system_control(uint8 command);
					ns_pk_cuda_system_control(0x0a);   /* CUDA_CMD_POWERDOWN */
				}
				r->d[0] = 0;
				break;
			}
			printf("\n"
			       "    ┌───────────┐\n"
			       "    │  ┌─────┐  │\n"
			       "    │  │ ◠ ◠ │  │\n"
			       "    │  │ ╰─╯ │  │\n"
			       "    │  └─────┘  │\n"
			       "    └────┬──────┘\n"
			       "         │\n"
			       "  Shutdown complete.\n\n");
			power_off_requested = true;
			break;

		default:
			/* pc is the guest 68k PC already passed to EmulOp across all backends
			 * (sheepshaver_glue.cpp passes gpr(24), emul_ppc.cpp passes r[24]), so
			 * no EmulOp ABI change is needed. All 64 6-bit execute_sheep slots are
			 * occupied; PPC-only out-of-catalog selectors fail-stop earlier in
			 * execute_emul_op(). */
			printf("FATAL: EMUL_OP called with bogus selector %08x pc=%08x\n",
			       selector, (unsigned)pc);
			QuitEmulator();
			break;
	}
}
