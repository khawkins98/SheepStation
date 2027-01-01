/*
 *  rom_patches.cpp - ROM patches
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

/*
 * TODO:
 *  IRQ_NEST must be handled atomically
 *  Don't use r1 in extra routines
 */

#include <string.h>
#include <pthread.h>	// #1012: the runtime-volume request mailbox

#include "sysdeps.h"
#include "rom_patches.h"
#include "main.h"
#include "prefs.h"
#include "machine_profile.h"
#include "ns_diagnostics_gate.h"
#include "trampoline_loader.h"	// NS_M18 S2b T5: TrampolineLoaderGateEnabled() — loader-gate the forge
#include "exc_core.h"		// M8 Task A: ExcRiserWindow (trap_return window export)
#include "cpu_emulation.h"
#include "emul_op.h"
#include "pseudo_kernel.h"
#include "xlowmem.h"
#include "sony.h"

#include "disk.h"
#include "disk_mount_state.h"
#include "extfs.h"	// #38: ExtFSUnixDriveRefNum() is defined here
#include "cdrom.h"
#include "audio.h"
#include "audio_defs.h"
#include "serial.h"
#include "macos_util.h"
#include "thunks.h"
#include "user_strings.h"	// #1010: STR_EXTFS_VOLUME_NAME for the ExtFS regression probe
#include "extfs_unit62_state.h"	// #1650: unit-62 install admission (unit-tested)
#include "ns_kdp_inforec_alias.h"	// #3482: ns_coherent_vmon_active (unit-62 receipt; refusal is Routed-only, #3494)
#include "rom_decode.hpp"	// decode_lzss/decode_parcels/decode_rom_image/rom_detect_type
#include "rom_compat_plan.hpp"
#include "vm_guest_buffer.h"
#include "rsrc_patches.h"
#include "hle_guest_span.h"
#include "ns_dispatch_observe.h"	// #2927 C4 3a: the Ticks producer route bit
#include "ns_ram_producer.h"

// NS_M18 S3-impl T4: the NK-supervisor master gate (defined in
// kpx_cpu/src/cpu/ppc/ppc-cpu.cpp; declared in ppc-cpu.hpp, which is not
// includeable from this translation unit). Forward-declared here so the
// P-3 additive-clause forge-retirement (below) can consult it.
extern bool NkSupervisorEnabled(void);
#if EMULATED_PPC
extern "C" unsigned ns_m18_cpu_execute_depth(void);
#endif

#define DEBUG 0
#include "debug.h"


// 68k breakpoint address
//#define M68K_BREAK_POINT 0x29e0		// BootMe
//#define M68K_BREAK_POINT 0x2a1e		// Boot block code returned
//#define M68K_BREAK_POINT 0x3150		// CritError
//#define M68K_BREAK_POINT 0x187ce		// Unimplemented trap

// PowerPC breakpoint address
//#define POWERPC_BREAK_POINT 0x36e6c0	// 68k emulator start

#define DISABLE_SCSI 1

// S2b.1 (#101 continuation-entry): WARM-ENTRY seed gate. Default OFF => the 68k
// reset PC stays ROMBase+0x2a (cold in-place StartBoot, byte-identical to today).
// When NS_M18_WARM_ENTRY=1, seed the reset PC to ROMBase+0xb4 so the first 68k PC
// becomes 0x500000b6 (the WARM/post-OF entry: move.w #$2700,sr ; init regs) which
// the oracle uses to cooperatively load the System. This is a plain getenv (NOT
// MachineFrontierGate, which defaults ON for NewWorld) so default = OFF.
static inline bool ns_m18_warm_entry(void)
{
	const char *v = getenv("NS_M18_WARM_ENTRY");
	return v != NULL && *v != '\0' && strcmp(v, "0") != 0;
}
// 68k reset-PC offset from ROMBase: 0x2a cold (default), 0xb4 warm.
static inline uint32 ns_m18_reset_off(void)
{
	return ns_m18_warm_entry() ? 0xb4 : 0x2a;
}


// Other ROM addresses
const uint32 CHECK_LOAD_PATCH_SPACE = 0x2fcf00;
const uint32 ZERO_SCRAP_PATCH_SPACE = 0x2fcf80;
const uint32 PUT_SCRAP_PATCH_SPACE = 0x2fcfc0;
// #3741: GetScrap's staged-import replay stub (kScrapImportStubSize = 0xa0 bytes
// in a 0x100 window),
// relocated from the old 8-byte 0x2fd100 slot that AddrMap bounds at 0x2fd118.
// One constant owner, shared with the sealed plan: scrap_import_stub_bytes.hpp.
const uint32 GET_SCRAP_PATCH_SPACE = kScrapImportStubOffset;
const uint32 ADDR_MAP_PATCH_SPACE = 0x2fd140;
const uint32 TIME_MANAGER_PATCH_SPACE = 0x2fd240;	// 4 TM EMUL_OP stub bodies (NS_NW_TM_TRAPS; checked at the site, not in PatchROM's global check, so non-newworld ROMs are unaffected)
const uint32 IRQ_POST_PATCH_SPACE = 0x2fd280;	// M8 Task B (Q-C3): from-emulator post-leg deferred-pair staging stub (NS_NW_IRQ_CONSUME; checked at the site)
// S48 (#48) ROUTE 1 LEG A — guest-stream NameRegistry storage-node author proc + data.
// A pure-68k proc spliced in front of the OF-device-tree loader (0x50001980) call site
// (bsr.l @ 0x50000334). It issues $abe9 NameRegistry creates IN-STREAM (DR-dispatched,
// the same regime the loader's own selectors run in — NOT host Execute68k, which hangs
// the create pre-loader, FM-1). 0x303100 is a large free patch-space run well clear of the
// 0x2fcf00..0x2fd2c0 band (verified free in the decompressed 9.0.1 image). Gated
// NS_M18_NR_AUTHOR ∧ NewWorld, default-off, checked at the site. Sized 0x400.
// NOTE: 0x303100 SysError'd the boot before the call site ran (0x303xxx is near the
// 0x310000+ PPC-nanokernel region, NOT 68k-toolbox-safe). 0x2fd300 is inside the proven
// 68k-toolbox EmulOp patch band (right after IRQ_POST_PATCH_SPACE 0x2fd280), free in image.
const uint32 NR_AUTHOR_PATCH_SPACE = 0x2fd300;
// [S101-CFM-CONNECT] (#101) — 68k stub: drive ConnectLibrary (FLAGS.low=0x26) for NRLib
// via JSR $50033660 → FC12 → builder → NK syscall 8 → trap table installed → [0x1da4] = NRLib RD.
// 50 bytes; right after NR_AUTHOR_PATCH_SPACE+0x400 (verified free in 9.0.1 image).
const uint32 CFM_CONNECT_PATCH_SPACE = 0x2fd700;
// #334 native Cuda request completion. CFM_CONNECT reserves through 0x2fd74f
// and ACCL_DISPOSE begins at 0x2fd780. This checked 48-byte gap holds a 46-byte
// pure-68k HLE callback adapter.
const uint32 ADB_HLE_CALLBACK_PATCH_SPACE = 0x2fd750;
// [#201-ACCL-DISPOSE] (Track Y confirming DIAGNOSTIC, never-landed) — 12-byte 68k trampoline
// (jsr dispose 0x50067224; jmp create 0x50066fa8), right after CFM_CONNECT_PATCH_SPACE+0x50.
const uint32 ACCL_DISPOSE_PATCH_SPACE = 0x2fd780;
// [#201-ACCL-DISPOSE-CADENCE] (Direction-2 FAITHFUL, NS_M18_ACCL_DISPOSE_CADENCE, default-off) —
// 60-byte 68k trampoline that reuses the SAME 0x2fd780 space (mutually exclusive with the crude
// NS_M18_ACCL_DISPOSE poke). Replicates the accl worker's already-current fast-path check
// (0x50066f56..0x50066f7c) so the HOT retain path is left UNTOUCHED (that was the crude poke's
// UAF source), and only on a genuine REBUILD (mode/fract mismatch) runs the REAL ROM teardown
// 0x50067224 (clr +0x1d6; anchor +0x1d2:=NIL; DisposeHandle) + the REAL create 0x50066fa8 —
// dispose-old-before-rebuild instead of grow-the-same-handle-in-place.
const uint32 ACCL_DISPOSE_CADENCE_PATCH_SPACE = 0x2fd780;

// Global variables
int ROMType;				// ROM type
static uint32 sony_offset;	// Offset of .Sony driver resource
static uint32 adb_hle_completion_proc;
static uint32 adb_native_completion_proc;
uint32 g_guest_ticks_instruction_r24;
/* #2927 C4 3a: the one way to publish the guest Ticks producer: state first, then the route
 * bit (ns_dispatch_observe.h), so a settle that ran before publication cannot leave the bit
 * clear while the latch is unseen.  Both PatchROM paths and the NS_TEST_JIT_GUEST_CLOCK_LATCH
 * fixture call it, so the fixture exercises the production publication. */
void ns_publish_guest_ticks_producer(uint32 r24)
{
	g_guest_ticks_instruction_r24 = r24;
	ns_dispatch_observe_arm(NS_DOBS_GUEST_TICKS);
}
uint32 g_pk_egret_veneer = 0;
uint32 g_pk_cuda_send = 0;      /* #2851 PK-8: newclassic Cuda send primitive EMUL_OP address */   /* #2851 PK-8: newclassic Egret veneer EMUL_OP address, 0 = none */
static std::vector<uint8_t> g_loaded_rom_container;

uint32 ADBHLECompletionProc(void)
{
	return adb_hle_completion_proc;
}

uint32 ADBNativeCompletionProc(void)
{
	return adb_native_completion_proc;
}

// M8 slot-4 consumption Task A (2026-06-12 plan, coordinator ACK note 1):
// the trap_return riser/reload windows for the deferred-EE-edge rfi-atomicity
// emulation (ppc-execute.cpp/ppc-cpu.cpp). SINGLE SOURCE OF TRUTH: filled at
// the trap_return patch site below from the very values that patch emits —
// no hand-copied magic ranges anywhere else. All-zero (e.g. trap_return
// skipped, or pre-patch) = empty windows = the latch is dead.
ExcRiserWindow g_exc_riser_window = { 0, 0, 0, 0, 0 };

// Prototypes
static bool patch_nanokernel_boot(void);
static bool patch_68k_emul(void);
static bool patch_nanokernel(void);
static bool patch_68k(void);


/*
 *  Decode ROM image, 4 MB plain images or NewWorld images
 *
 *  The decode logic (LZSS, parcels, CHRP container parsing) now lives in the
 *  reusable header rom_decode.hpp so that standalone tools (rom-inspect) share
 *  one code path.  This wrapper just supplies the emulator's ROMBaseHost/ROM_SIZE.
 */

bool DecodeROM(uint8 *data, uint32 size)
{
	g_loaded_rom_container.clear();
	if (!decode_rom_image(data, size, ROMBaseHost, ROM_SIZE, NULL))
		return false;
	g_loaded_rom_container.assign(data, data + size);
	return true;
}


/*
 *  ROM-version discrimination for multi-version NewWorld patching.
 *
 *  The byte-pattern patches below are calibrated to the 1998 LZSS "Mac OS ROM 1.1"
 *  (ROMTYPE_NEWWORLD, checksum 0xfd86d120). Newer NewWorld ROMs (e.g. the G4-era 9.0.4
 *  parcels ROM, checksum 0xb8d0b672, which carries the 'ppcf' AltiVec gestalt) share the
 *  same ROMTYPE but have a drifted/rewritten layout. `g_rom_904_lenient` enables a
 *  best-effort port path for that ROM WITHOUT disturbing the byte-identical 1.1 path:
 *    - find_rom_data falls back to a whole-image search (handles RELOCATED patterns), and
 *    - patch sites may treat a miss as skip-with-warning (handles ABSENT patterns).
 *  See docs/archive/2026-06/planning/NEW-WORLD-ROM-SUPPORT-PLAN.md (Phase 2),
 *  docs/archive/2026-06/planning/PATCH-68K-SHIM-INVENTORY.md (per-pattern status table),
 *  and SheepShaver/docs/DIAGNOSTICS.md ("ROM patching diagnostics") for usage.
 */
/* An env flag where "0" and "" mean OFF, matching MachineEnvFlag's semantics. A
 * presence-only getenv() makes `FLAG=0` indistinguishable from `FLAG=1`, so a documented
 * opt-out silently does nothing (#481). */
static inline bool ns_env_flag_on(const char *name)
{
	const char *v = getenv(name);
	return v != NULL && *v != '\0' && strcmp(v, "0") != 0;
}

static bool g_rom_904_lenient = false;
static RomCompatParityProbeStatus g_rom_compat_parity_status =
	ROM_COMPAT_PARITY_INACTIVE;
static bool g_rom_compat_launch_refused = false;
struct RomCompatRuntimeContract {
	bool committed;
	bool is_v0213;
	bool is_v0224;
	bool is_v0227;
	bool is_v0228;
	uint32 capabilities;
	uint32 direct_external_int_rfi_pc;
};
static RomCompatRuntimeContract g_rom_compat_runtime = {
	false, false, false, false, false, 0, 0
};
static uint32 g_rom_compat_v2p_offset = 0;
static uint32 g_rom_compat_v2p_expected[3] = {0, 0, 0};
static uint32 g_rom_compat_emulop_raise_pc = 0;
static uint32 g_rom_compat_emulop_loop_top_pc = 0;

bool RomCompatParityProbeCompleted(void)
{
	return g_rom_compat_parity_status == ROM_COMPAT_PARITY_MATCHED;
}

RomCompatParityProbeStatus RomCompatParityProbeStatusValue(void)
{
	return g_rom_compat_parity_status;
}

bool RomCompatLaunchRefused(void)
{
	return g_rom_compat_launch_refused;
}

bool RomCompatIsV0213(void)
{
	return g_rom_compat_runtime.committed && g_rom_compat_runtime.is_v0213;
}

bool RomCompatIsV0224(void)
{
	return g_rom_compat_runtime.committed && g_rom_compat_runtime.is_v0224;
}

bool RomCompatIsV0227(void)
{
	return g_rom_compat_runtime.committed && g_rom_compat_runtime.is_v0227;
}

bool RomCompatIsV0228(void)
{
	return g_rom_compat_runtime.committed && g_rom_compat_runtime.is_v0228;
}

bool RomCompatRuntimeHasCapability(RomCompatRuntimeCapability capability)
{
	if (!g_rom_compat_runtime.committed)
		return false;
	switch (capability) {
	case ROM_COMPAT_RUNTIME_MP_POOL_FLAT_PAGE_INVERSE:
	case ROM_COMPAT_RUNTIME_DIRECT_EXTERNAL_INT_RFI:
		return (g_rom_compat_runtime.capabilities & (1u << capability)) != 0;
	default:
		return false;
	}
}

bool RomCompatDirectExternalIntRfiPC(uint32 *rfi_pc)
{
	if (rfi_pc == NULL ||
	    !RomCompatRuntimeHasCapability(ROM_COMPAT_RUNTIME_DIRECT_EXTERNAL_INT_RFI) ||
	    !g_rom_compat_runtime.direct_external_int_rfi_pc)
		return false;
	*rfi_pc = g_rom_compat_runtime.direct_external_int_rfi_pc;
	return true;
}

bool RomCompatRelocatedV2PRecipe(uint32 *decoded_offset,
	                             uint32 expected_words[3])
{
	if (!g_rom_compat_v2p_offset || decoded_offset == NULL ||
	    expected_words == NULL)
		return false;
	*decoded_offset = g_rom_compat_v2p_offset;
	expected_words[0] = g_rom_compat_v2p_expected[0];
	expected_words[1] = g_rom_compat_v2p_expected[1];
	expected_words[2] = g_rom_compat_v2p_expected[2];
	return true;
}

bool RomCompatEmulOpBridgeRecipe(uint32 *raise_pc, uint32 *loop_top_pc)
{
	if (!g_rom_compat_emulop_raise_pc || !g_rom_compat_emulop_loop_top_pc ||
	    raise_pc == NULL || loop_top_pc == NULL)
		return false;
	*raise_pc = g_rom_compat_emulop_raise_pc;
	*loop_top_pc = g_rom_compat_emulop_loop_top_pc;
	return true;
}

static bool rom_compat_read_container(const char *path, std::vector<uint8_t> *bytes)
{
	bytes->clear();
	FILE *f = fopen(path, "rb");
	if (f == NULL)
		return false;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return false;
	}
	const long length = ftell(f);
	if (length <= 0 || (unsigned long)length > UINT32_MAX ||
	    fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return false;
	}
	bytes->resize((size_t)length);
	const size_t got = fread(&(*bytes)[0], 1, bytes->size(), f);
	const bool read_ok = got == bytes->size() && ferror(f) == 0;
	fclose(f);
	if (!read_ok)
		bytes->clear();
	return read_ok;
}

static bool rom_compat_any_diagnostic_rom_poke(void)
{
	static const char *const names[] = {
		"NS_NW_MODEL", "NS_M18_NW_MERGE_ONLY", "NS_M18_UI_USB_FEATURE",
		"NS_M18_UI_CORE99_FLAGS", "NS_NW_TM_TASK_FORCE", "NS_M18_NR_INIT",
		"NS_M18_NR_AUTHOR", "NS_M18_CFM_CONNECT", "NS_M18_ACCL_DISPOSE",
		"NS_M18_ACCL_DISPOSE_CADENCE", "NS_NW_SYNTH_ENTRY", "NS_M6A_USER_MSR"
	};
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
		if (MachineEnvFlag(names[i]))
			return true;
	return getenv("NS_ROM_SKIP_JUMP68K") != NULL;
}

static RomCompatProfile rom_compat_active_production_profile(void)
{
	RomCompatProfile profile;
	profile.kernel_data_addr = KernelDataAddr;
	profile.rom_guest_base = ROMBase;
	profile.ram_base = RAMBase;
	profile.ram_size = RAMSize;
	profile.reset_offset = ns_m18_reset_off();
	profile.irq_post_required = ExcIrqConsumeEnabled() != 0;
	profile.ee_riser_enabled = MachineFrontierGate("NS_NW_EE_RISER");
#if EMULATED_PPC
	profile.emulated_ppc = true;
#else
	profile.emulated_ppc = false;
#endif
	profile.heavy_newworld_identity =
		MachineProfileIsNewWorld() && MachineHeavy68kEnabled();
	profile.newworld_memory_carve = MachineFrontierGate("NS_M18_NK_MEM_CARVE");
	/* #1665: same reserve as main.cpp's BootGlobs and the glue's forge Bank0.  Not
	 * conditioned on the carve gate: the plan's lea never was, and keeping that
	 * keeps NS_M18_NK_MEM_CARVE=0 byte-identical to before. */
	profile.newworld_nk_reserve_bytes = NewWorldNkReserveBytes(RAMBase, RAMSize);
	profile.native_display = MachineNativeDisplayEnabled();
	profile.adb_hle_bridge = MachineFrontierGate("NS_M18_ADB_HLE_BRIDGE");
	// Same resolved policy used by ns_newworld_configure_core: timer on is
	// active; HLE-only timer delivery is passive and keeps its old buffer ABI.
	profile.cuda_active_receive = MachineProfileIsNewWorld() &&
	    MachineFrontierGate("NS_CUDA_SR_TIMER");
	profile.time_manager_traps = MachineFrontierGate("NS_NW_TM_TRAPS");
	profile.suppress_classic_via_interrupts =
		MachineFrontierGate("NS_M18_NW_NO_CLASSIC_VIAINT");
	const char *boot_stack = getenv("NS_M18_BOOTSTACK_PATCH");
	const char *no_boot_stack = getenv("NS_M18_NO_BOOTSTACK_PATCH");
	profile.boot_stack_patch =
		boot_stack != NULL && *boot_stack != '\0' && strcmp(boot_stack, "0") != 0 &&
		!(no_boot_stack != NULL && *no_boot_stack != '\0' &&
		  strcmp(no_boot_stack, "0") != 0);
	profile.diagnostic_rom_pokes = rom_compat_any_diagnostic_rom_poke();
	profile.lenient_patch_search = g_rom_904_lenient;
	profile.trampoline_loader_gate = TrampolineLoaderGateEnabled();
	profile.nk_supervisor_gate = NkSupervisorEnabled();
	profile.dr_r0_invariant = MachineFrontierGate("NS_NW_DR_R0_INVARIANT");
	const char *retain_scsi_var2 = getenv("NS_NW_RETAIN_SCSI_VAR2");
	profile.retain_scsi_var2 =
		retain_scsi_var2 != NULL && strcmp(retain_scsi_var2, "1") == 0;
	const char *experimental_128m_pmdt = getenv("NS_M18_NW_128_PMDT_PROFILE");
	/* The profile itself still validates the exact base/size. Literal 1 merely
	 * permits that one generated PMDT body; any other value remains off. */
	profile.experimental_128m_pmdt = experimental_128m_pmdt != NULL &&
		strcmp(experimental_128m_pmdt, "1") == 0;
	profile.ram_producer_only = NewWorldRamProducerProbeRequested();
	profile.coherent_guest_pagemap = ns_ram_producer_coherent_pagemap_enabled(
	        RAMBase, RAMSize, profile.ram_producer_only,
	        NewWorldRamRequiresGuestPageMap, NewWorldRamProducerProbeAllowedFor);
	return profile;
}

/*
 *  Search ROM for byte string, return ROM offset (or 0)
 */

static uint32 find_rom_data(uint32 start, uint32 end, const uint8 *data, uint32 data_len)
{
#if NS_ENABLE_DIAGNOSTICS
	const bool trace = getenv("NS_ROM_PATCH_TRACE") != NULL;
#else
	const bool trace = false;
#endif
	uint32 ofs = start;
	while (ofs < end) {
		if (!memcmp(ROMBaseHost + ofs, data, data_len)) {
			if (trace)
				fprintf(stderr, "[ROMPATCH] find_rom_data [%06x,%06x) len=%u pat=%02x%02x%02x%02x -> HIT @%06x\n",
				        start, end, data_len, data[0], data_len>1?data[1]:0, data_len>2?data[2]:0, data_len>3?data[3]:0, ofs);
			return ofs;
		}
		ofs++;
	}
	// 9.0.4 lenient: pattern may have RELOCATED — retry across the whole image.
	if (g_rom_904_lenient) {
		for (uint32 o = 0; o + data_len <= ROM_SIZE; o++) {
			if (!memcmp(ROMBaseHost + o, data, data_len)) {
				if (trace)
					fprintf(stderr, "[ROMPATCH] find_rom_data [%06x,%06x) pat=%02x%02x%02x%02x -> RELOCATED @%06x (904 whole-image fallback)\n",
					        start, end, data[0], data_len>1?data[1]:0, data_len>2?data[2]:0, data_len>3?data[3]:0, o);
				return o;
			}
		}
	}
	if (trace)
		fprintf(stderr, "[ROMPATCH] find_rom_data [%06x,%06x) len=%u pat=%02x%02x%02x%02x -> MISS%s\n",
		        start, end, data_len, data[0], data_len>1?data[1]:0, data_len>2?data[2]:0, data_len>3?data[3]:0,
		        g_rom_904_lenient ? " (absent even whole-image)" : " (abort point)");
	return 0;
}

/* Window-bounded lookup for a literal that is only meaningful INSIDE its
 * declared window.  The two CAFPM redirect literals are exact `bl`
 * displacements measured on one NanoKernel build, so the same four bytes
 * appearing anywhere else in a 4 MiB image is a coincidence, not the site --
 * and following it would rewrite an unrelated instruction.  Measured: in
 * NanoKernel v02.21 the v02.27 literal 4800ced5 occurs at 0x11d050 (68k ROM)
 * and 0x317bb8, with zero hits in the declared window, so the lenient
 * whole-image fallback would have written into unrelated 68k ROM.  Refusing to
 * leave the window is family-free: it is a property of the literal, not of any
 * ROM.  The sealed compatibility plan owns this redirect for every admitted
 * family and resolves it semantically instead. */
static uint32 find_rom_data_in_window(uint32 start, uint32 end,
                                      const uint8 *data, uint32 data_len)
{
#if NS_ENABLE_DIAGNOSTICS
	const bool trace = getenv("NS_ROM_PATCH_TRACE") != NULL;
#else
	const bool trace = false;
#endif
	/* A start address inside the window is insufficient: the whole literal
	 * must fit, or a boundary-straddling coincidence could escape the bound
	 * this helper exists to enforce. */
	if (data_len == 0 || start > end || end > ROM_SIZE || data_len > end - start)
		return 0;
	for (uint32 ofs = start; ofs <= end - data_len; ofs++) {
		if (!memcmp(ROMBaseHost + ofs, data, data_len)) {
			if (trace)
				fprintf(stderr, "[ROMPATCH] find_rom_data_in_window [%06x,%06x) len=%u -> HIT @%06x\n",
				        start, end, data_len, ofs);
			return ofs;
		}
	}
	if (trace)
		fprintf(stderr, "[ROMPATCH] find_rom_data_in_window [%06x,%06x) len=%u -> MISS (no lenient fallback)\n",
		        start, end, data_len);
	return 0;
}

/* Exact-one whole-image lookup for schemas whose cardinality is part of the
 * compatibility proof.  Unlike find_rom_data(), this deliberately has no
 * lenient first-hit fallback. */
static bool find_unique_rom_data(const uint8 *data, uint32 data_len, uint32 *offset)
{
	uint32 match = 0;
	uint32 count = 0;
	for (uint32 o = 0; o + data_len <= ROM_SIZE; ++o) {
		if (memcmp(ROMBaseHost + o, data, data_len) == 0) {
			match = o;
			if (++count > 1)
				return false;
		}
	}
	if (count != 1)
		return false;
	*offset = match;
	return true;
}


/*
 *  Search ROM resource by type/ID, return ROM offset of resource data
 */

static uint32 rsrc_ptr = 0;

// id = 4711 means "find any ID"
static uint32 find_rom_resource(uint32 s_type, int16 s_id = 4711, bool cont = false)
{
	uint32 lp = ROMBase + 0x1a;
	uint32 x = ReadMacInt32(lp);
	uint32 header_size = ReadMacInt8(ROMBase + x + 5);

	if (!cont)
		rsrc_ptr = x;
	else if (rsrc_ptr == 0)
		return 0;

	for (;;) {
		lp = ROMBase + rsrc_ptr;
		rsrc_ptr = ReadMacInt32(lp);
		if (rsrc_ptr == 0)
			break;

		rsrc_ptr += header_size;

		lp = ROMBase + rsrc_ptr + 4;
		uint32 data = ReadMacInt32(lp);
		uint32 type = ReadMacInt32(lp + 4);
		int16 id = ReadMacInt16(lp + 8);
		if (type == s_type && (id == s_id || s_id == 4711))
			return data;
	}
	return 0;
}


/*
 *  Search offset of A-Trap routine in ROM
 */

static uint32 find_rom_trap(uint16 trap)
{
	uint32 lp = ROMBase + ReadMacInt32(ROMBase + 0x22);

	if (trap > 0xa800)
		return ReadMacInt32(lp + 4 * (trap & 0x3ff));
	else
		return ReadMacInt32(lp + 4 * ((trap & 0xff) + 0x400));
}


/*
 *  Return target of branch instruction specified at ADDR, or 0 if
 *  there is no such instruction
 */

static uint32 rom_powerpc_branch_target(uint32 addr)
{
	uint32 opcode = ntohl(*(uint32 *)(ROMBaseHost + addr));
	uint32 primop = opcode >> 26;
	uint32 target = 0;

	if (primop == 18) {			// Branch
		target = opcode & 0x3fffffc;
		if (target & 0x2000000)
			target |= 0xfc000000;
		if ((opcode & 2) == 0)
			target += addr;
	}
	else if (primop == 16) {	// Branch Conditional
		target = (int32)(int16)(opcode & 0xfffc);
		if ((opcode & 2) == 0)
			target += addr;
	}
	return target;
}


/*
 *  Search ROM for instruction branching to target address, return 0 if none found
 */

static uint32 find_rom_powerpc_branch(uint32 start, uint32 end, uint32 target)
{
	for (uint32 addr = start; addr < end; addr += 4) {
		if (rom_powerpc_branch_target(addr) == target)
			return addr;
	}
	return 0;
}


/*
 *  Check that requested ROM patch space is really available
 */

static bool check_rom_patch_space(uint32 base, uint32 size)
{
	size = (size + 3) & -4;
	for (int i = 0; i < size; i += 4) {
		uint32 x = ntohl(*(uint32 *)(ROMBaseHost + base + i));
		if (x != 0x6b636b63 && x != 0)
			return false;
	}
	return true;
}


/*
 *  List of audio sifters installed in ROM and System file
 */

struct sift_entry {
	uint32 type;
	int16 id;
};
constexpr int kMaxSifters = 256;
static sift_entry sifter_list[kMaxSifters];
static int num_sifters = 0;

void AddSifter(uint32 type, int16 id)
{
	if (FindSifter(type, id))
		return;
	if (num_sifters < 0 || num_sifters >= kMaxSifters) {
		static bool warned = false;
		if (!warned) {
			warned = true;
			fprintf(stderr, "[ROMPATCH] sifter_list full (%d entries); ignoring further sifters\n", kMaxSifters);
		}
		return;
	}
	D(bug(" adding sifter type %c%c%c%c (%08x), id %d\n", type >> 24, (type >> 16) & 0xff, (type >> 8) & 0xff, type & 0xff, type, id));
	sifter_list[num_sifters].type = type;
	sifter_list[num_sifters].id = id;
	num_sifters++;
}

bool FindSifter(uint32 type, int16 id)
{
	const int limit = (num_sifters < 0) ? 0 : (num_sifters > kMaxSifters ? kMaxSifters : num_sifters);
	for (int i=0; i<limit; i++) {
		if (sifter_list[i].type == type && sifter_list[i].id == id)
			return true;
	}
	return false;
}


/*
 *  Driver stubs
 */

static const uint8 sony_driver[] = {	// Replacement for .Sony driver
	// Driver header
	SonyDriverFlags >> 8, SonyDriverFlags & 0xff, 0, 0, 0, 0, 0, 0,
	0x00, 0x18,							// Open() offset
	0x00, 0x1c,							// Prime() offset
	0x00, 0x20,							// Control() offset
	0x00, 0x2c,							// Status() offset
	0x00, 0x52,							// Close() offset
	0x05, 0x2e, 0x53, 0x6f, 0x6e, 0x79,	// ".Sony"

	// Open()
	M68K_EMUL_OP_SONY_OPEN >> 8, M68K_EMUL_OP_SONY_OPEN & 0xff,
	0x4e, 0x75,							//  rts

	// Prime()
	M68K_EMUL_OP_SONY_PRIME >> 8, M68K_EMUL_OP_SONY_PRIME & 0xff,
	0x60, 0x0e,							//  bra		IOReturn

	// Control()
	M68K_EMUL_OP_SONY_CONTROL >> 8, M68K_EMUL_OP_SONY_CONTROL & 0xff,
	0x0c, 0x68, 0x00, 0x01, 0x00, 0x1a,	//  cmp.w	#1,$1a(a0)
	0x66, 0x04,							//  bne		IOReturn
	0x4e, 0x75,							//  rts

	// Status()
	M68K_EMUL_OP_SONY_STATUS >> 8, M68K_EMUL_OP_SONY_STATUS & 0xff,

	// IOReturn
	0x32, 0x28, 0x00, 0x06,				//  move.w	6(a0),d1
	0x08, 0x01, 0x00, 0x09,				//  btst		#9,d1
	0x67, 0x0c,							//  beq		1
	0x4a, 0x40,							//  tst.w	d0
	0x6f, 0x02,							//  ble		2
	0x42, 0x40,							//  clr.w	d0
	0x31, 0x40, 0x00, 0x10,				//2 move.w	d0,$10(a0)
	0x4e, 0x75,							//  rts
	0x4a, 0x40,							//1 tst.w	d0
	0x6f, 0x04,							//  ble		3
	0x42, 0x40,							//  clr.w	d0
	0x4e, 0x75,							//  rts
	0x2f, 0x38, 0x08, 0xfc,				//3 move.l	$8fc,-(sp)
	0x4e, 0x75,							//  rts

	// Close()
	0x70, 0xe8,							//  moveq	#-24,d0
	0x4e, 0x75							//  rts
};

static const uint8 disk_driver[] = {	// Generic disk driver
	// Driver header
	DiskDriverFlags >> 8, DiskDriverFlags & 0xff, 0, 0, 0, 0, 0, 0,
	0x00, 0x18,							// Open() offset
	0x00, 0x1c,							// Prime() offset
	0x00, 0x20,							// Control() offset
	0x00, 0x2c,							// Status() offset
	0x00, 0x52,							// Close() offset
	0x05, 0x2e, 0x44, 0x69, 0x73, 0x6b,	// ".Disk"

	// Open()
	M68K_EMUL_OP_DISK_OPEN >> 8, M68K_EMUL_OP_DISK_OPEN & 0xff,
	0x4e, 0x75,							//  rts

	// Prime()
	M68K_EMUL_OP_DISK_PRIME >> 8, M68K_EMUL_OP_DISK_PRIME & 0xff,
	0x60, 0x0e,							//  bra		IOReturn

	// Control()
	M68K_EMUL_OP_DISK_CONTROL >> 8, M68K_EMUL_OP_DISK_CONTROL & 0xff,
	0x0c, 0x68, 0x00, 0x01, 0x00, 0x1a,	//  cmp.w	#1,$1a(a0)
	0x66, 0x04,							//  bne		IOReturn
	0x4e, 0x75,							//  rts

	// Status()
	M68K_EMUL_OP_DISK_STATUS >> 8, M68K_EMUL_OP_DISK_STATUS & 0xff,

	// IOReturn
	0x32, 0x28, 0x00, 0x06,				//  move.w	6(a0),d1
	0x08, 0x01, 0x00, 0x09,				//  btst		#9,d1
	0x67, 0x0c,							//  beq		1
	0x4a, 0x40,							//  tst.w	d0
	0x6f, 0x02,							//  ble		2
	0x42, 0x40,							//  clr.w	d0
	0x31, 0x40, 0x00, 0x10,				//2 move.w	d0,$10(a0)
	0x4e, 0x75,							//  rts
	0x4a, 0x40,							//1 tst.w	d0
	0x6f, 0x04,							//  ble		3
	0x42, 0x40,							//  clr.w	d0
	0x4e, 0x75,							//  rts
	0x2f, 0x38, 0x08, 0xfc,				//3 move.l	$8fc,-(sp)
	0x4e, 0x75,							//  rts

	// Close()
	0x70, 0xe8,							//  moveq	#-24,d0
	0x4e, 0x75							//  rts
};

static const uint8 cdrom_driver[] = {	// CD-ROM driver
	// Driver header
	CDROMDriverFlags >> 8, CDROMDriverFlags & 0xff, 0, 0, 0, 0, 0, 0,
	0x00, 0x1c,							// Open() offset
	0x00, 0x20,							// Prime() offset
	0x00, 0x24,							// Control() offset
	0x00, 0x30,							// Status() offset
	0x00, 0x56,							// Close() offset
	0x08, 0x2e, 0x41, 0x70, 0x70, 0x6c, 0x65, 0x43, 0x44, 0x00,	// ".AppleCD"

	// Open()
	M68K_EMUL_OP_CDROM_OPEN >> 8, M68K_EMUL_OP_CDROM_OPEN & 0xff,
	0x4e, 0x75,							//  rts

	// Prime()
	M68K_EMUL_OP_CDROM_PRIME >> 8, M68K_EMUL_OP_CDROM_PRIME & 0xff,
	0x60, 0x0e,							//  bra		IOReturn

	// Control()
	M68K_EMUL_OP_CDROM_CONTROL >> 8, M68K_EMUL_OP_CDROM_CONTROL & 0xff,
	0x0c, 0x68, 0x00, 0x01, 0x00, 0x1a,	//  cmp.w	#1,$1a(a0)
	0x66, 0x04,							//  bne		IOReturn
	0x4e, 0x75,							//  rts

	// Status()
	M68K_EMUL_OP_CDROM_STATUS >> 8, M68K_EMUL_OP_CDROM_STATUS & 0xff,

	// IOReturn
	0x32, 0x28, 0x00, 0x06,				//  move.w	6(a0),d1
	0x08, 0x01, 0x00, 0x09,				//  btst		#9,d1
	0x67, 0x0c,							//  beq		1
	0x4a, 0x40,							//  tst.w	d0
	0x6f, 0x02,							//  ble		2
	0x42, 0x40,							//  clr.w	d0
	0x31, 0x40, 0x00, 0x10,				//2 move.w	d0,$10(a0)
	0x4e, 0x75,							//  rts
	0x4a, 0x40,							//1 tst.w	d0
	0x6f, 0x04,							//  ble		3
	0x42, 0x40,							//  clr.w	d0
	0x4e, 0x75,							//  rts
	0x2f, 0x38, 0x08, 0xfc,				//3 move.l	$8fc,-(sp)
	0x4e, 0x75,							//  rts

	// Close()
	0x70, 0xe8,							//  moveq	#-24,d0
	0x4e, 0x75							//  rts
};

static uint32 long_ptr;

static void SetLongBase(uint32 addr)
{
	long_ptr = addr;
}

static void Long(uint32 value)
{
	WriteMacInt32(long_ptr, value);
	long_ptr += 4;
}

static void gen_ain_driver(uintptr addr)
{
	SetLongBase(addr);

	// .AIn driver header
	Long(0x4d000000); Long(0x00000000);
	Long(0x00200040); Long(0x00600080);
	Long(0x00a0042e); Long(0x41496e00);
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_NOTHING));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_PRIME_IN));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_CONTROL));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_STATUS));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_NOTHING));
	Long(0x00000000); Long(0x00000000);
};

static void gen_aout_driver(uintptr addr)
{
	SetLongBase(addr);

	// .AOut driver header
	Long(0x4d000000); Long(0x00000000);
	Long(0x00200040); Long(0x00600080);
	Long(0x00a0052e); Long(0x414f7574);
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_OPEN));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_PRIME_OUT));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_CONTROL));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_STATUS));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_CLOSE));
	Long(0x00000000); Long(0x00000000);
};

static void gen_bin_driver(uintptr addr)
{
	SetLongBase(addr);

	// .BIn driver header
	Long(0x4d000000); Long(0x00000000);
	Long(0x00200040); Long(0x00600080);
	Long(0x00a0042e); Long(0x42496e00);
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_NOTHING));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_PRIME_IN));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_CONTROL));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_STATUS));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_NOTHING));
	Long(0x00000000); Long(0x00000000);
};

static void gen_bout_driver(uintptr addr)
{
	SetLongBase(addr);

	// .BOut driver header
	Long(0x4d000000); Long(0x00000000);
	Long(0x00200040); Long(0x00600080);
	Long(0x00a0052e); Long(0x424f7574);
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_OPEN));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_PRIME_OUT));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_CONTROL));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_STATUS));
	Long(0x00000000); Long(0x00000000);
	Long(0xaafe0700); Long(0x00000000);
	Long(0x00000000); Long(0x00179822);
	Long(0x00010004); Long(NativeTVECT(NATIVE_SERIAL_CLOSE));
	Long(0x00000000); Long(0x00000000);
};

static const uint8 adbop_patch[] = {	// Call ADBOp() completion procedure
										// The completion procedure may call ADBOp() again!
	0x40, 0xe7,				//	move	sr,-(sp)
	0x00, 0x7c, 0x07, 0x00,	//	ori		#$0700,sr
	M68K_EMUL_OP_ADBOP >> 8, M68K_EMUL_OP_ADBOP & 0xff,
	0x48, 0xe7, 0x70, 0xf0,	//	movem.l	d1-d3/a0-a3,-(sp)
	0x26, 0x48,				//	move.l	a0,a3
	0x4a, 0xab, 0x00, 0x04,	//	tst.l	4(a3)
	0x67, 0x00, 0x00, 0x18,	//	beq		1
	0x20, 0x53,				//	move.l	(a3),a0
	0x22, 0x6b, 0x00, 0x04,	//	move.l	4(a3),a1
	0x24, 0x6b, 0x00, 0x08,	//	move.l	8(a3),a2
	0x26, 0x78, 0x0c, 0xf8,	//	move.l	$cf8,a3
	0x4e, 0x91,				//	jsr		(a1)
	0x70, 0x00,				//	moveq	#0,d0
	0x60, 0x00, 0x00, 0x04,	//	bra		2
	0x70, 0xff,				//1	moveq	#-1,d0
	0x4c, 0xdf, 0x0f, 0x0e,	//2	movem.l	(sp)+,d1-d3/a0-a3
	0x46, 0xdf,				//	move	(sp)+,sr
	0x4e, 0x75				//	rts
};


/*
 *  Install ROM patches (RAMBase and KernelDataAddr must be set)
 */

bool PatchROM(void)
{
	/* Reset committed authority before any validation can refuse this attempt.
	 * In particular, an invalid startup option must not preserve a prior boot's
	 * exact-family contract in a process that calls PatchROM() again. */
	g_rom_compat_parity_status = ROM_COMPAT_PARITY_INACTIVE;
	g_rom_compat_launch_refused = false;
	g_rom_compat_runtime = RomCompatRuntimeContract{
		false, false, false, false, 0, 0
	};
	g_rom_compat_v2p_offset = 0;
	g_rom_compat_v2p_expected[0] = 0;
	g_rom_compat_v2p_expected[1] = 0;
	g_rom_compat_v2p_expected[2] = 0;
	g_rom_compat_emulop_raise_pc = 0;
	g_rom_compat_emulop_loop_top_pc = 0;

	const char *retain_scsi_var2 = getenv("NS_NW_RETAIN_SCSI_VAR2");
	if (retain_scsi_var2 != NULL && *retain_scsi_var2 != '\0' &&
	    strcmp(retain_scsi_var2, "0") != 0 &&
	    strcmp(retain_scsi_var2, "1") != 0) {
		fprintf(stderr,
		        "[ROMPATCH-SCSI-VAR2] REFUSED: expected exact 0 or 1, got '%s'\n",
		        retain_scsi_var2);
		return false;
	}
	bool sealed_cutover_applied = false;
	std::vector<uint8_t> parity_expected;
	size_t parity_write_count = 0;
	RomCompatRuntimeManifest parity_expected_runtime;
#if NS_ENABLE_DIAGNOSTICS
	const char *parity_container_path = getenv("NS_ROM_COMPAT_PARITY");
	const bool parity_requested =
		parity_container_path != NULL && *parity_container_path != '\0';
#else
	const char *parity_container_path = NULL;
	(void)parity_container_path;
	const bool parity_requested = false;
#endif
	if (parity_requested)
		g_rom_compat_parity_status = ROM_COMPAT_PARITY_REJECTED;
	// Print ROM info
	D(bug("Checksum: %08lx\n", ntohl(*(uint32 *)ROMBaseHost)));
	D(bug("Version: %04x\n", ntohs(*(uint16 *)(ROMBaseHost + 8))));
	D(bug("Sub Version: %04x\n", ntohs(*(uint16 *)(ROMBaseHost + 18))));
	D(bug("Nanokernel ID: %s\n", (char *)ROMBaseHost + 0x30d064));
	D(bug("Resource Map at %08lx\n", ntohl(*(uint32 *)(ROMBaseHost + 26))));
	D(bug("Trap Tables at %08lx\n\n", ntohl(*(uint32 *)(ROMBaseHost + 34))));

	// Detect ROM type (shared with rom-inspect via rom_decode.hpp).
	// rom_detect_type() returns -1 (unrecognized) or 0..5 matching the
	// ROMTYPE_* enum ordering in rom_patches.h.
	ROMType = rom_detect_type(ROMBaseHost);
	const uint32 rom_checksum = ntohl(*(uint32 *)ROMBaseHost);
	const TrampRomIdentity *rom_identity = TrampolineLoaderBindRomIdentity(
		ROMBaseHost, ROM_SIZE,
		g_loaded_rom_container.empty() ? NULL : &g_loaded_rom_container[0],
		g_loaded_rom_container.size());
	if (retain_scsi_var2 != NULL && strcmp(retain_scsi_var2, "1") == 0 &&
	    (ROMType != ROMTYPE_NEWWORLD || rom_checksum != 0xec86128eu ||
	     rom_identity == NULL)) {
		fprintf(stderr,
		        "[ROMPATCH-SCSI-VAR2] REFUSED: gate is limited to the admitted "
		        "canonical parcels ROM (type=%d checksum=%08x admitted=%d)\n",
		        ROMType, rom_checksum, rom_identity != NULL ? 1 : 0);
		return false;
	}
	fprintf(stderr, "[ROMPATCH] ROM type detected: %d (%s)\n", ROMType, rom_type_name(ROMType));
	if (ROMType == ROMTYPE_NEWWORLD) {
		if (rom_identity != NULL)
			fprintf(stderr,
			        "[ROMPATCH] NewWorld ROM identity header=%08x decoded-sha256=%s "
			        "container-md5=%s (%s) is admitted to the sealed compatibility path.\n",
			        rom_checksum, rom_identity->rom_decoded_sha256,
			        rom_identity->rom_file_md5, rom_identity->family);
		else
			fprintf(stderr,
			        "[ROMPATCH] NOTE: NewWorld ROM header %08x has no matching complete "
			        "decoded-SHA-256/container-MD5 identity and is not admitted "
			        "to the sealed compatibility path; boot support remains experimental.\n"
			        "[ROMPATCH]   See docs/planning/MACHINE-LAYER-PLAN.md.\n",
			        rom_checksum);
	}
	if (ROMType < 0)
		return false;
	/* #436 checkpoint boundary: the exact v02.13 plan is intentionally kept
	 * available for classifier, refusal, and research runs, but its live
	 * Finder/Cuda lifecycle is not qualified. Refuse before any ROM mutation
	 * unless an operator explicitly opts into the experimental port. */
	if (!parity_requested && ROMType == ROMTYPE_NEWWORLD &&
	    rom_identity != NULL && strcmp(rom_identity->family, "v02.13") == 0 &&
	    !MachineEnvFlag("NS_M18_V0213_EXPERIMENTAL")) {
		fprintf(stderr,
		        "[ROM-COMPAT-ADMISSION] REFUSED: exact v02.13 identity is a "
		        "default-off research checkpoint; live Finder/Cuda acceptance "
		        "is incomplete and no ROM mutation or guest launch will occur\n"
		        "[ROM-COMPAT-ADMISSION] Research opt-in: "
		        "NS_M18_V0213_EXPERIMENTAL=1 (see issue #436 and "
		        "docs/newworld-boot/SUPPORTED-ROMS.md)\n");
		g_rom_compat_launch_refused = true;
		return false;
	}
	if (!parity_requested && ROMType == ROMTYPE_NEWWORLD &&
	    MachineFrontierGate("NS_M18_TRAMPOLINE") && rom_identity == NULL) {
		fprintf(stderr,
		        "[ROM-COMPAT-ADMISSION] REFUSED: NewWorld ROM header %08x does not "
		        "match a complete decoded-SHA-256/container-MD5 identity for the exact "
		        "v02.13/v02.24/v02.27/v02.28 supported families; no ROM mutation or guest "
		        "launch will occur\n"
		        "[ROM-COMPAT-ADMISSION] Supported source-container MD5: "
		        "v02.13=%s v02.24=%s v02.27=%s v02.28=%s\n"
		        "[ROM-COMPAT-ADMISSION] Identify or add a ROM: "
		        "docs/newworld-boot/SUPPORTED-ROMS.md (PR #435)\n",
		        rom_checksum, TRAMP_ROM_CONTAINER_MD5_V0213,
		        TRAMP_ROM_CONTAINER_MD5_V0224,
		        TRAMP_ROM_CONTAINER_MD5_V0227, TRAMP_ROM_CONTAINER_MD5_V0228);
		/* This is a launch-policy refusal, just like the admitted-but-experimental
		 * v02.13 branch above.  Publishing it through the shared refusal state keeps
		 * the Unix launcher on its bounded pre-guest nonzero exit seam; otherwise the
		 * generic InitAll failure path reports a clean exit and hides the rejection. */
		g_rom_compat_launch_refused = true;
		return false;
	}

	// EXPERIMENTAL (D3 Phase 2): best-effort patching of the G4-era 9.0.4 parcels ROM
	// (checksum 0xb8d0b672), which carries the 'ppcf' AltiVec gestalt. Auto-enabled ONLY
	// for that exact checksum, so the working 1.1 ROM (0xfd86d120) path is byte-identical.
	// Opt-out with NS_ROM_NO_904. See NEW-WORLD-ROM-SUPPORT-PLAN.md.
	{
		uint32 cksum = ntohl(*(uint32 *)ROMBaseHost);
		if (cksum == 0xb8d0b672 && !getenv("NS_ROM_NO_904")) {
			g_rom_904_lenient = true;
			fprintf(stderr, "[ROMPATCH] 9.0.4 G4 ROM (cksum %08x) detected — lenient patch mode ON (experimental)\n", cksum);
		}
		// Exact admitted NewWorld families need the bounded relocated-pattern search described by
		// their sealed compatibility plan. Make that reviewed identity contract own the behavior;
		// otherwise a normal product boot depends on NS_ROM_LENIENT, an intentionally broad
		// diagnostic override whose name and unknown-ROM semantics are inappropriate machine policy.
		else if (ROMType == ROMTYPE_NEWWORLD && rom_identity != NULL) {
			g_rom_904_lenient = true;
			fprintf(stderr, "[ROMPATCH] admitted %s identity — bounded relocated patch search ON\n",
			        rom_identity->family);
		}
		// NS_ROM_LENIENT=1: diagnostic override — force lenient mode for an unadmitted NewWorld ROM.
		// Lets us probe how far PatchROM gets on a new ROM without hardcoding its checksum. The ~17
		// absent patches still need RE; this just stops the early relocated-pattern aborts.
		/* Respect "0" as OFF (#481). This was a PRESENCE-only check, so the documented
		 * opt-out `NS_ROM_LENIENT=0` still turned lenient mode ON -- which made the flag
		 * look innocent during a bisect and cost real time. ss-slot-boot.sh PRESETS
		 * NS_ROM_LENIENT=1 for every boot, and on a ROM this suppresses patch aborts that
		 * are load-bearing: the Mac OS 8.6 boot then branched to PC=0 and died. An env
		 * gate whose "off" value does not turn it off is worse than no gate. */
		else if (ns_env_flag_on("NS_ROM_LENIENT") && ROMType == ROMTYPE_NEWWORLD) {
			g_rom_904_lenient = true;
			fprintf(stderr, "[ROMPATCH] NS_ROM_LENIENT — lenient patch mode FORCED for NewWorld ROM (cksum %08x, diagnostic)\n", cksum);
		}
	}

	/*
	 * #391 Slice 11: every exact admitted NewWorld family consumes the sealed
	 * transaction.  Unknown identities refuse above before mutation/launch.
	 */
	/* #2847 PK-0: newclassic bypasses the sealed cutover (the E1' research-flat
	 * pattern). The sealed plan models only the HEAVY NewWorld acceptance profile
	 * and most of its sites patch the NanoKernel, which newclassic never enters.
	 * The admitted-identity check above still runs, so an unknown ROM still
	 * refuses. Plain terms: without this the research ROM refuses before a byte
	 * is patched (E1 run 2). */
	const bool newclassic_bypass = MachineProfileIsNewClassic() &&
		!parity_requested && ROMType == ROMTYPE_NEWWORLD && rom_identity != NULL;
	if (newclassic_bypass)
		fprintf(stderr,
		        "[ROM-COMPAT-CUTOVER] BYPASSED profile=newclassic identity=%s: no NK "
		        "mutators; 68k-side legacy patches only; not the product patch path\n",
		        rom_identity->family);
	const bool sealed_cutover_requested =
		!parity_requested && ROMType == ROMTYPE_NEWWORLD &&
		rom_identity != NULL && !newclassic_bypass;
	if (sealed_cutover_requested) {
		if (g_loaded_rom_container.empty()) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: loaded ROM container snapshot is absent\n");
			return false;
		}
		std::vector<uint8_t> decoded_source(ROM_SIZE, 0);
		if (!decode_rom_image(
		        &g_loaded_rom_container[0],
		        (uint32)g_loaded_rom_container.size(),
		        &decoded_source[0], decoded_source.size(), NULL)) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: retained ROM container no longer decodes\n");
			return false;
		}
		const RomCompatImageParityResult source_match = rom_compat_validate_loaded_source(
			ROMBaseHost, ROM_SIZE, &decoded_source[0], decoded_source.size());
		if (!source_match.equal()) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: loaded source/container mismatch "
			        "count=%lu first=0x%06lx loaded=%02x decoded=%02x\n",
			        (unsigned long)source_match.mismatch_count(),
			        (unsigned long)source_match.first_mismatch_offset(),
			        source_match.production_byte(), source_match.expected_byte());
			return false;
		}
		const RomCompatProfile profile = rom_compat_active_production_profile();
		const RomCompatibilityPlan plan = rom_compat_build_stage2_slice6(
			&decoded_source[0], decoded_source.size(), &g_loaded_rom_container[0],
			g_loaded_rom_container.size(), profile);
		if (!plan.complete()) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: production-profile plan incomplete "
			        "sites=%lu/%lu errors=%lu\n",
			        (unsigned long)plan.sites().size(),
			        (unsigned long)plan.required_site_count(),
			        (unsigned long)plan.errors().size());
			for (size_t i = 0; i < plan.errors().size(); ++i)
				fprintf(stderr, "[ROM-COMPAT-CUTOVER]   error [%s/%s]: %s\n",
				        plan.errors()[i].site.c_str(),
				        rom_compat_error_name(plan.errors()[i].code),
				        plan.errors()[i].detail.c_str());
			return false;
		}
		uint32 sealed_v2p_offset = 0;
		uint32 sealed_v2p_expected[3] = {0, 0, 0};
		uint32 sealed_emulop_raise_decoded = 0;
		uint32 sealed_emulop_loop_decoded = 0;
		for (size_t i = 0; i < plan.sites().size(); ++i) {
			const RomCompatSite &site = plan.sites()[i];
			if (site.name == "trampoline-elf") {
				const char *raise = rom_compat_named_fact(site, "emulop-raise-decoded");
				const char *loop = rom_compat_named_fact(site, "emulop-loop-decoded");
				if (raise != NULL && loop != NULL) {
					sealed_emulop_raise_decoded = (uint32)strtoul(raise, NULL, 0);
					sealed_emulop_loop_decoded = (uint32)strtoul(loop, NULL, 0);
				}
			}
			if (site.name != "nk-fe0a-selector-0a")
				continue;
			if (sealed_v2p_offset != 0 || site.offset == 0 ||
			    site.expected_preimage.size() < 12) {
				fprintf(stderr,
				        "[ROM-COMPAT-CUTOVER] REFUSED: relocated V2P recipe is "
				        "missing, duplicated, or lacks a 12-byte preimage\n");
				return false;
			}
			sealed_v2p_offset = site.offset;
			for (unsigned w = 0; w < 3; ++w)
				sealed_v2p_expected[w] =
					rom_compat_be32(&site.expected_preimage[w * 4]);
		}
		if (!sealed_v2p_offset) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: sealed plan has no relocated "
			        "V2P source recipe\n");
			return false;
		}
		/* The static EmulatorCode image at decoded 0x360000 is relocated to
		 * LA_EmulatorCode 0x68060000. Refuse any fact outside that exact image
		 * before converting the source offsets to arena PCs. */
		if (sealed_emulop_raise_decoded - kEmulatorCodeRomOffset >= kEmulatorCodeSize ||
		    sealed_emulop_loop_decoded - kEmulatorCodeRomOffset >= kEmulatorCodeSize) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: sealed Trampoline plan has no "
			        "bounded EmulOp bridge recipe\n");
			return false;
		}
		const uint32 sealed_emulop_raise_pc =
			kEmulatorCodeArenaBase + (sealed_emulop_raise_decoded - kEmulatorCodeRomOffset);
		const uint32 sealed_emulop_loop_top_pc =
			kEmulatorCodeArenaBase + (sealed_emulop_loop_decoded - kEmulatorCodeRomOffset);
		if (profile.retain_scsi_var2)
			fprintf(stderr,
			        "[ROMPATCH-SCSI-VAR2] diagnostic mirror identity "
			        "planned=%016llx selected=%016llx\n",
			        (unsigned long long)plan.expected_high_memory_mirror_fnv1a64(),
			        (unsigned long long)tramp_rom_identity_post_plan_mirror_fnv1a64(
				rom_identity, profile.experimental_128m_pmdt,
                    profile.coherent_guest_pagemap && profile.ram_size == 0x20000000u));
		const uint64 expected_mirror_fnv1a64 =
			tramp_rom_identity_post_plan_mirror_fnv1a64(
				rom_identity, profile.experimental_128m_pmdt,
                    profile.coherent_guest_pagemap && profile.ram_size == 0x20000000u);
		/* An armed profile needs an identity-specific postimage manifest. The
		 * default manifest must never be silently widened to bless a changed ROM. */
        const bool mirror_manifest_matches =
            rom_compat_cutover_mirror_manifest_matches(plan, rom_identity);
        if (!mirror_manifest_matches) {
            if (profile.coherent_guest_pagemap)
                fprintf(stderr, "[ROM-COMPAT-CUTOVER] REFUSED: capacity-dependent mirror failed canonical v02.28 manifest verification\n");
            else fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: post-plan mirror FNV-1a-64 "
			        "%016llx disagrees with exact %s manifest value %016llx\n",
			        (unsigned long long)plan.expected_high_memory_mirror_fnv1a64(),
			        rom_identity->family,
			        (unsigned long long)expected_mirror_fnv1a64);
			return false;
		}
		const RomCompatPrivateImageResult private_result =
			rom_compat_apply_private_image(
				plan, &decoded_source[0], decoded_source.size(),
				&g_loaded_rom_container[0],
				g_loaded_rom_container.size(), profile);
		if (!private_result.committed()) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: private transaction errors=%lu\n",
			        (unsigned long)private_result.errors().size());
			return false;
		}
		RomCompatRuntimeValues published(0, 0, 0, 0, 0, 0, 0, 0, 0);
		if (!private_result.publish_to(ROMBaseHost, ROM_AREA_SIZE, &published)) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: committed result publication failed\n");
			return false;
		}
		adb_hle_completion_proc = published.adb_hle_completion_proc();
		adb_native_completion_proc = published.adb_native_completion_proc();
		ns_publish_guest_ticks_producer(published.guest_ticks_instruction_r24());   /* #2927 C4 3a */
		g_exc_riser_window.armed = published.exc_riser_armed();
		g_exc_riser_window.stub_base = published.exc_riser_stub_base();
		g_exc_riser_window.stub_end = published.exc_riser_stub_end();
		g_exc_riser_window.reload_start = published.exc_riser_reload_start();
		g_exc_riser_window.reload_end = published.exc_riser_reload_end();
		sony_offset = published.sony_driver_offset();
		const RomCompatRuntimeValues production_runtime(
			adb_hle_completion_proc, adb_native_completion_proc,
			g_guest_ticks_instruction_r24,
			(uint32_t)g_exc_riser_window.armed,
			g_exc_riser_window.stub_base, g_exc_riser_window.stub_end,
			g_exc_riser_window.reload_start, g_exc_riser_window.reload_end,
			sony_offset);
		if (!private_result.runtime_manifest().matches(production_runtime)) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] FAIL: published runtime readback "
			        "does not match sealed manifest\n");
			return false;
		}
		const bool sealed_is_v0213 = strcmp(rom_identity->family, "v02.13") == 0;
		/* v02.13's direct ExternalInt6 seam is an exact semantic exception,
		 * not a property of every older-looking reload tail.  ExcV0213ExternalRfiPC
		 * is the single owner of that identity+window pair; ask it rather than
		 * restating its constants, so the seam cannot drift between the pure
		 * module its unit test covers and this publication site.  A nonzero answer
		 * means the admitted identity and the plan-derived reload window agree,
		 * which is the precondition for publishing either capability.  This
		 * prevents an identity-only early match from enabling runtime behavior
		 * after a plan or manifest refusal. */
		const uint32 sealed_direct_ext_rfi_pc = ExcV0213ExternalRfiPC(
			sealed_is_v0213 ? 1 : 0, published.exc_riser_reload_end());
		if (sealed_is_v0213 && !sealed_direct_ext_rfi_pc) {
			fprintf(stderr,
			        "[ROM-COMPAT-CUTOVER] REFUSED: v02.13 runtime contract "
			        "reload end %08x owns no direct ExternalInt6 rfi\n",
			        published.exc_riser_reload_end());
			return false;
		}
		const uint32 sealed_capabilities = sealed_direct_ext_rfi_pc
			? (1u << ROM_COMPAT_RUNTIME_MP_POOL_FLAT_PAGE_INVERSE) |
			  (1u << ROM_COMPAT_RUNTIME_DIRECT_EXTERNAL_INT_RFI)
			: 0u;
		/* The early binder proves only exact source identity. Convert that input
		 * into runtime authority here, after the sealed plan, private image, and
		 * runtime readback have all succeeded. No family string, PC, or header
		 * value can independently mint this committed bit. */
		const bool sealed_is_v0227 =
			TrampolineLoaderActiveRomIsExactV0227();
		/* Same early-binder-derived authority for v02.24 (#1151).  The exact
		 * row identity -- not the family string above -- is what turns into a
		 * committed runtime bit, so a ROM that merely reports a similar header
		 * cannot claim v02.24 behaviour. */
		const bool sealed_is_v0224 =
			TrampolineLoaderActiveRomIsExactV0224();
		const bool sealed_is_v0228 = strcmp(rom_identity->family, "v02.28") == 0;
		const RomCompatRuntimeContract sealed_runtime_contract = {
			true, sealed_is_v0213, sealed_is_v0224, sealed_is_v0227, sealed_is_v0228,
			sealed_capabilities, sealed_direct_ext_rfi_pc
		};
		/* The Trampoline later expands a separate, original NanoKernel copy.
		 * Publish its source-derived site recipe only after the private image
		 * and all existing runtime values have committed and read back. */
		g_rom_compat_v2p_offset = sealed_v2p_offset;
		g_rom_compat_v2p_expected[0] = sealed_v2p_expected[0];
		g_rom_compat_v2p_expected[1] = sealed_v2p_expected[1];
		g_rom_compat_v2p_expected[2] = sealed_v2p_expected[2];
		g_rom_compat_emulop_raise_pc = sealed_emulop_raise_pc;
		g_rom_compat_emulop_loop_top_pc = sealed_emulop_loop_top_pc;
		/* One startup-thread assignment is the capability publication point.
		 * Nothing above exposes a partial contract to runtime consumers. */
		g_rom_compat_runtime = sealed_runtime_contract;
		sealed_cutover_applied = true;
		if (profile.retain_scsi_var2)
			fprintf(stderr,
			        "[ROMPATCH-SCSI-VAR2] RETAINED by sealed plan "
			        "checksum=%08x offset=0193c0 bytes=4e56fc5848e71f38\n",
			        rom_checksum);
		fprintf(stderr,
		        "[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan %lu/%lu, writes=%lu, "
		        "runtime publications=9, legacy-mutators=skipped, identity=%08x, "
		        "adb=%08x/%08x, ticks-r24=%08x, exc=%u:%08x-%08x/%08x-%08x, "
		        "sony=%08x\n",
		        (unsigned long)plan.sites().size(), (unsigned long)plan.required_site_count(),
		        (unsigned long)private_result.applied_write_count(), rom_checksum,
		        production_runtime.adb_hle_completion_proc(),
		        production_runtime.adb_native_completion_proc(),
		        production_runtime.guest_ticks_instruction_r24(),
		        production_runtime.exc_riser_armed() ? 1U : 0U,
		        production_runtime.exc_riser_stub_base(),
		        production_runtime.exc_riser_stub_end(),
		        production_runtime.exc_riser_reload_start(),
		        production_runtime.exc_riser_reload_end(),
		        production_runtime.sony_driver_offset());
		/* #2847 option (ii): default-off boot-disk HLE seam, written into the committed
		 * image (68k MainCode + patch band only; see NsIiBootDiskPatchSeam). */
		NsIiBootDiskPatchSeam();
		/* #1187 (REVERTED, see #1187 comment thread): a warning used to fire here on the
		 * premise that skipping patch_68k() means OP_IDLE_TIME never installs on this boot.
		 * That premise was wrong -- the sealed cutover plan (rom_compat_plan.hpp) installs
		 * the same OP_IDLE_TIME service seam via its own site ("patch68k-idle-time"), so
		 * NS_E2E_SHUTDOWN_PAUSE_AT_MODAL works fine here; directly verified live. */
	}

	/*
	 * #391 Slice 8: build the sealed private result BEFORE the legacy
	 * mutators touch ROMBaseHost.  The explicit diagnostic value is the full
	 * ROM container path; decoding it again and comparing all 4 MiB with the
	 * already-loaded source prevents a caller from pairing the live ROM with
	 * a different plan/container.  Normal boots do none of this work.
	 */
	if (parity_requested) {
		if (ROMType != ROMTYPE_NEWWORLD) {
			fprintf(stderr, "[ROM-COMPAT-PARITY] REFUSED: production oracle is NewWorld-only\n");
			return false;
		}
		const char *configured_rom_path = PrefsFindString("rom");
		if (configured_rom_path == NULL ||
		    strcmp(configured_rom_path, parity_container_path) != 0) {
			fprintf(stderr,
			        "[ROM-COMPAT-PARITY] REFUSED: configured ROM path does not "
			        "match the oracle container\n");
			return false;
		}
		std::vector<uint8_t> container;
		if (!rom_compat_read_container(parity_container_path, &container)) {
			fprintf(stderr, "[ROM-COMPAT-PARITY] REFUSED: cannot read complete container %s\n",
			        parity_container_path);
			return false;
		}
		std::vector<uint8_t> decoded(ROM_SIZE, 0);
		if (!decode_rom_image(&container[0], (uint32)container.size(),
		                      &decoded[0], ROM_SIZE, NULL)) {
			fprintf(stderr, "[ROM-COMPAT-PARITY] REFUSED: container does not decode\n");
			return false;
		}
		const RomCompatImageParityResult source_match = rom_compat_compare_images(
			ROMBaseHost, ROM_SIZE, &decoded[0], decoded.size());
		if (!source_match.equal()) {
			fprintf(stderr,
			        "[ROM-COMPAT-PARITY] REFUSED: loaded source/container mismatch "
			        "count=%lu first=0x%06lx loaded=%02x decoded=%02x\n",
			        (unsigned long)source_match.mismatch_count(),
			        (unsigned long)source_match.first_mismatch_offset(),
			        source_match.production_byte(), source_match.expected_byte());
			return false;
		}

		const RomCompatProfile profile = rom_compat_active_production_profile();
		const RomCompatibilityPlan plan = rom_compat_build_stage2_slice6(
			ROMBaseHost, ROM_SIZE, &container[0], container.size(), profile);
		if (!plan.complete()) {
			fprintf(stderr,
			        "[ROM-COMPAT-PARITY] REFUSED: production-profile plan incomplete "
			        "sites=%lu/%lu errors=%lu\n",
			        (unsigned long)plan.sites().size(),
			        (unsigned long)plan.required_site_count(),
			        (unsigned long)plan.errors().size());
			for (size_t i = 0; i < plan.errors().size(); ++i)
				fprintf(stderr, "[ROM-COMPAT-PARITY]   error [%s/%s]: %s\n",
				        plan.errors()[i].site.c_str(),
				        rom_compat_error_name(plan.errors()[i].code),
				        plan.errors()[i].detail.c_str());
			return false;
		}
		const RomCompatPrivateImageResult private_result =
			rom_compat_apply_private_image(
				plan, ROMBaseHost, ROM_SIZE, &container[0], container.size(), profile);
		if (!private_result.committed()) {
			fprintf(stderr,
			        "[ROM-COMPAT-PARITY] REFUSED: private transaction errors=%lu\n",
			        (unsigned long)private_result.errors().size());
			return false;
		}
		parity_expected = private_result.image();
		parity_write_count = private_result.applied_write_count();
		parity_expected_runtime = private_result.runtime_manifest();
		fprintf(stderr,
		        "[ROM-COMPAT-PARITY] ARMED: sealed plan %lu/%lu, private writes=%lu, "
		        "runtime publications=9, source/container/profile exact\n",
		        (unsigned long)plan.sites().size(), (unsigned long)plan.required_site_count(),
		        (unsigned long)parity_write_count);
		/* From this point onward, a production preflight/mutator/comparison
		 * failure is a real FAIL, not a rejected diagnostic prerequisite. */
		g_rom_compat_parity_status = ROM_COMPAT_PARITY_FAILED;
	}

	/* The loaded container is startup-only provenance; release it before guest launch. */
	std::vector<uint8_t>().swap(g_loaded_rom_container);

	if (!sealed_cutover_applied) {
		/* Legacy mutation initializes this output itself. Keep the reset out of
		 * the sealed arm so a pre-publication refusal changes none of its nine
		 * runtime outputs. */
		g_guest_ticks_instruction_r24 = 0;

		// Check that other ROM addresses point to really free regions
		if (!check_rom_patch_space(CHECK_LOAD_PATCH_SPACE, 0x40))
			return false;
		if (!check_rom_patch_space(ZERO_SCRAP_PATCH_SPACE, 0x40))
			return false;
		if (!check_rom_patch_space(PUT_SCRAP_PATCH_SPACE, 0x40))
			return false;
		/* #3741: this window grew from the old 8-byte slot at 0x2fd100 to the
		 * whole 0x2fd000..0x2fd100 page (stub 0xa0 + filler), so a legacy ROM
		 * whose bytes there are not zero/'kckc' filler now refuses to boot
		 * instead of having code written over them. Checked: every decoded
		 * NewWorld image in the local inventory (1.1 .. 10.2.1 and the 9.2.2
		 * universal) passes. NOT checked: a true 4 MB OldWorld (Beige G3 / 9500
		 * class) ROM; none is available locally. A refusal there means this
		 * stub needs another home on that ROM, not that the ROM is bad. */
		if (!check_rom_patch_space(GET_SCRAP_PATCH_SPACE, kScrapImportStubValidation))
			return false;
		if (!check_rom_patch_space(ADDR_MAP_PATCH_SPACE - 10 * 4, 0x100))
			return false;

		// Apply patches
		/* #2847 PK-0: newclassic never enters the NK, so both NK mutators are
		 * skipped (they also rewrite ConfigInfo, which the PseudoKernel must read
		 * unmodified). patch_68k_emul keeps only its EMUL_OP dispatch entries. */
		if (MachineProfileIsNewClassic())
			fprintf(stderr, "[PK] PatchROM: patch_nanokernel_boot + patch_nanokernel SKIPPED "
			        "(NK region never entered); ConfigInfo left as shipped\n");
		if (!MachineProfileIsNewClassic() && !patch_nanokernel_boot()) return false;
		if (!patch_68k_emul()) return false;
		if (!MachineProfileIsNewClassic() && !patch_nanokernel()) return false;
		if (!patch_68k()) {
			// Parcels: patch_68k installs 68k-side EMUL_OP HLE (nvram/via/drivers/time) whose byte-patterns
			// are absent. With the jump68k redirect (Path A), the 68k init WILL be reached — missing HLE
			// shims are the expected next wall. Let PatchROM complete so we can observe where it stalls.
			if (g_rom_904_lenient)
				fprintf(stderr, "[ROMPATCH] parcels: patch_68k incomplete — boot continues "
				        "(missing 68k HLE shims are the expected next wall)\n");
			else
				return false;
		}
	}

	/* Compare at the exact end of the four modeled legacy mutators. */
	if (parity_requested) {
		/* Production copies decoded 0x300000..0x400000 into the extra mirror
		 * megabyte later in PatchROM. Build that deterministic post-copy view
		 * privately here so this oracle measures the complete transaction without
		 * moving the live copy earlier or comparing uninitialized arena bytes. */
		std::vector<uint8_t> production_area(ROM_AREA_SIZE, 0);
		memcpy(&production_area[0], ROMBaseHost, ROM_SIZE);
		memcpy(&production_area[ROM_SIZE], ROMBaseHost + ROM_SIZE - 0x100000, 0x100000);
		const RomCompatImageParityResult parity = rom_compat_compare_images(
			&production_area[0], production_area.size(),
			&parity_expected[0], parity_expected.size());
		if (!parity.equal()) {
			fprintf(stderr,
			        "[ROM-COMPAT-PARITY] FAIL: production/private output differs "
			        "count=%lu first=0x%06lx production=%02x private=%02x "
			        "production-size=%lu private-size=%lu\n",
			        (unsigned long)parity.mismatch_count(),
			        (unsigned long)parity.first_mismatch_offset(),
			        parity.production_byte(), parity.expected_byte(),
			        (unsigned long)parity.production_size(),
			        (unsigned long)parity.expected_size());
			return false;
		}
		const RomCompatRuntimeValues production_runtime(
			adb_hle_completion_proc, adb_native_completion_proc,
			g_guest_ticks_instruction_r24,
			(uint32_t)g_exc_riser_window.armed,
			g_exc_riser_window.stub_base, g_exc_riser_window.stub_end,
			g_exc_riser_window.reload_start, g_exc_riser_window.reload_end,
			sony_offset);
		if (!parity_expected_runtime.matches(production_runtime)) {
			fprintf(stderr,
			        "[ROM-COMPAT-PARITY] FAIL: production/private runtime outputs differ "
			        "adb-hle=%08x/%08x adb-native=%08x/%08x ticks=%08x/%08x armed=%u/%u "
			        "stub=%08x-%08x/%08x-%08x reload=%08x-%08x/%08x-%08x "
			        "sony=%08x/%08x\n",
			        production_runtime.adb_hle_completion_proc(),
			        parity_expected_runtime.adb_hle_completion_proc(),
			        production_runtime.adb_native_completion_proc(),
			        parity_expected_runtime.adb_native_completion_proc(),
			        production_runtime.guest_ticks_instruction_r24(),
			        parity_expected_runtime.guest_ticks_instruction_r24(),
			        production_runtime.exc_riser_armed(),
			        parity_expected_runtime.exc_riser_armed(),
			        production_runtime.exc_riser_stub_base(),
			        production_runtime.exc_riser_stub_end(),
			        parity_expected_runtime.exc_riser_stub_base(),
			        parity_expected_runtime.exc_riser_stub_end(),
			        production_runtime.exc_riser_reload_start(),
			        production_runtime.exc_riser_reload_end(),
			        parity_expected_runtime.exc_riser_reload_start(),
			        parity_expected_runtime.exc_riser_reload_end(),
			        production_runtime.sony_driver_offset(),
			        parity_expected_runtime.sony_driver_offset());
			return false;
		}
	}

#ifdef M68K_BREAK_POINT
	// Install 68k breakpoint
	if (!sealed_cutover_applied) {
		uint16 *wp = (uint16 *)(ROMBaseHost + M68K_BREAK_POINT);
		*wp++ = htons(M68K_EMUL_BREAK);
		*wp = htons(M68K_EMUL_RETURN);
	}
#endif

#ifdef POWERPC_BREAK_POINT
	// Install PowerPC breakpoint
	if (!sealed_cutover_applied) {
		uint32 *lp = (uint32 *)(ROMBaseHost + POWERPC_BREAK_POINT);
		*lp = htonl(0);
	}
#endif

	// PATH B DIAGNOSTIC (NS_NW_SYNTH_ENTRY) — may be removable.
	// Skips the nanokernel and enters the DR Emulator directly. Hits a
	// dead end at the first Mixed-Mode transition (0xFFC0 F-line requires
	// nanokernel). Kept as a diagnostic/research tool; Path A (jump68k
	// redirect via the nanokernel) is the forward path.
	if (!sealed_cutover_applied && MachineEnvFlag("NS_NW_SYNTH_ENTRY") && MachineProfileIsNewWorld()) {
		uint32 *lp = (uint32 *)(ROMBaseHost + 0x310000);
		lp[0] = htonl(0x7C3042A6);  // mfspr r1, SPRG0       (r1 = KDP)
		lp[1] = htonl(0x3BE11000);  // addi r31, r1, 0x1000  (r31 = ECB)
		lp[2] = htonl(0x3FC05036);  // lis r30, 0x5036        (r30 = ROM base mask)
		lp[3] = htonl(0x3FA05048);  // lis r29, 0x5048        (r29 = dispatch table)
		const uint32 target = 0x36e964;
		int32_t offset = target - 0x310010;
		lp[4] = htonl(0x48000000 | (offset & 0x03FFFFFC));  // b ROM+0x36e964
		fprintf(stderr, "[NW-SYNTH] ROM+0x310000: cold-start dispatch "
		        "(r31=ECB, r30=0x50360000, r29=0x50480000, b 0x%x)\n"
		        "  verify: %08x %08x %08x %08x %08x\n",
		        target, ntohl(lp[0]), ntohl(lp[1]), ntohl(lp[2]),
		        ntohl(lp[3]), ntohl(lp[4]));
	}

	// Copy 68k emulator to 2MB boundary (handled atomically by private_result.publish_to when cutover applied)
	if (!sealed_cutover_applied) {
		memcpy(ROMBaseHost + ROM_SIZE, ROMBaseHost + (ROM_SIZE - 0x100000), 0x100000);
	}

	// NewWorld DR Emulator register-fixup trampoline (NS_NW_TRAMPOLINE).
	//
	// The nanokernel's context-switch restores r29/r30/r31 from the ECB
	// with addresses computed for its own BAT/SR layout (0x75xxxxxx), and
	// writes 68k vectors (guest[0]/[4]) using its virtual ROM address
	// (0x97xxxxxx).  Neither exists in SheepShaver's flat model.
	//
	// Trampoline at mirror 0x50429b40 (genuine free space, 222KB zero run
	// at ROM+0x329b40): fixes r29/r30/r31, writes correct 68k vectors,
	// then branches to cold-start.  Table[0] redirected here.
	//
	// Diagnostic mode: always cold-starts (re-inits handler table every
	// context-switch).  Production ongoing-entry support is TODO.
	static auto PatchROM_NW_trampoline = []() {
		if (!MachineProfileIsNewWorld())
			return;

		uint32 *tbl0 = (uint32 *)(ROMBaseHost + 0x46e8c0);
		uint32 old_val = ntohl(*tbl0);
		const uint32 expected = 0x48001040u;  // b +0x1040 (ongoing entry)
		if (old_val != expected) {
			fprintf(stderr, "[NW-TRAMP] table[0] @ ROM+0x46e8c0: unexpected %08x "
			        "(expected %08x) — skipping trampoline\n", old_val, expected);
			return;
		}

		const uint32 tramp_offset = 0x429b40;
		uint32 *tp = (uint32 *)(ROMBaseHost + tramp_offset);
		if (ntohl(tp[0]) != 0 || ntohl(tp[1]) != 0) {
			fprintf(stderr, "[NW-TRAMP] trampoline target ROM+0x%x not zero "
			        "(%08x %08x) — skipping\n",
			        tramp_offset, ntohl(tp[0]), ntohl(tp[1]));
			return;
		}

		// Register fixups (r29/r30/r31 from nanokernel virtual → flat model)
		tp[0]  = htonl(0x3FE068FFu);  // lis  r31, 0x68ff
		tp[1]  = htonl(0x63FFF000u);  // ori  r31, r31, 0xf000  → r31=0x68fff000 (ECB)
		tp[2]  = htonl(0x3FC05046u);  // lis  r30, 0x5046       → r30=0x50460000 (mirror)
		// M6a Wave 1 (M6A-DR-HANDOFF-ANALYSIS.md §0/§4): r29 is the DR dispatcher's
		// opcode-table base — handler = (r29 & 0xFFF80007) | (opcode<<3) at mirror
		// 0x5046e9dc.  The old seed 0x5046e000 was the probe-verified smoking gun:
		// its implied 512KB base 0x50400000 has no table (mirror NK/emulator code),
		// so the first 68k opcode (0x4efa) dispatched into the Thud console help
		// printer (0x504277d0).  Correct base = LA_DispatchTable = ROMBase+0x480000
		// — the dump-verified MIRROR dispatch table (131072/131072 slots populated;
		// its relative branches keep execution inside the 0x46xxxx mirror emulator).
		tp[3]  = htonl(0x3FA05048u);  // lis  r29, 0x5048
		tp[4]  = htonl(0x63BD0000u);  // ori  r29, r29, 0x0000  → r29=0x50480000 (LA_DispatchTable)
		// 68k vector fixups: nanokernel wrote guest[0]/[4] using its own
		// virtual addresses (0x97xxxxxx).  Cold-start at 5046e9b4 reads
		// guest[0]=SSP, guest[4]=PC as flat addresses — must be valid.
		tp[5]  = htonl(0x3B800000u);  // li   r28, 0            (base for stw)
		tp[6]  = htonl(0x3C005000u);  // lis  r0, 0x5000
		// S2b.1 (#101): warm-entry gate retargets the reset PC (0x2a cold / 0xb4 warm).
		// Default OFF => 0x6000002A, byte-identical.
		tp[7]  = htonl(0x60000000u | ns_m18_reset_off());  // ori  r0, r0, reset_off → r0=0x5000002a/0x500000b4
		tp[8]  = htonl(0x901C0004u);  // stw  r0, 4(r28)        guest[4] = 68k reset PC
		tp[9]  = htonl(0x3C000010u);  // lis  r0, 0x0010        → r0=0x00100000 (1MB)
		tp[10] = htonl(0x901C0000u);  // stw  r0, 0(r28)        guest[0] = 68k initial SSP

		// M6a Wave 2 (M6A-WAVE2-SHIM-RECON.md §2 + §3 rows 1-2): guest-side
		// re-assertion of the Wave-2 seeds.  Both are seeded host-side in
		// init_emul_ppc ([NW-TRAMP] glue cluster), but live in regions the NK
		// cold-init wipes — the Wave-1 crash dump PROVES glue-time vector writes
		// don't survive ([0x2C]=0 at the F-line fault, memo §1.3, despite glue's
		// rte-stub loop seeding vectors 2..63).  The trampoline runs at table[0]
		// dispatch — after NK init, before the 68k cold start — so stores here
		// stick.  r0/r28 are existing trampoline scratch; r28 is restored to 0
		// afterwards (cold-start register contract unchanged).
		//
		// (1) 68k exception vectors 0x10 (illegal) / 0x28 (A-line) / 0x2C (F-line)
		//     → dedicated `bra.s *` stop stubs at 0x50429c00/10/20 (written below
		//     in the same zero run), memo §2 "exception-vector quick-win": a
		//     vectored exception parks at a unique probe-able PC instead of
		//     sliding through address 0 (memo §1.3 slide).
		tp[11] = htonl(0x3C005042u);  // lis  r0, 0x5042
		tp[12] = htonl(0x60009C00u);  // ori  r0, r0, 0x9c00    → r0=0x50429c00 (illegal stub)
		tp[13] = htonl(0x901C0010u);  // stw  r0, 0x10(r28)     guest[0x10] = illegal vector
		tp[14] = htonl(0x3C005042u);  // lis  r0, 0x5042
		tp[15] = htonl(0x60009C10u);  // ori  r0, r0, 0x9c10    → r0=0x50429c10 (A-line stub)
		tp[16] = htonl(0x901C0028u);  // stw  r0, 0x28(r28)     guest[0x28] = A-line vector
		tp[17] = htonl(0x3C005042u);  // lis  r0, 0x5042
		tp[18] = htonl(0x60009C20u);  // ori  r0, r0, 0x9c20    → r0=0x50429c20 (F-line stub)
		tp[19] = htonl(0x901C002Cu);  // stw  r0, 0x2c(r28)     guest[0x2C] = F-line vector
		// (2) [KDP+0xfd0] = 'Hnfo' hardware-info record @0x68ff4f00 (memo §2
		//     Option A).  The record BODY lives in the sub-KDP pool (host-seeded
		//     in glue, not wiped); only this KDP-page pointer needs guest-side
		//     re-assertion (cf. the KDP+0x6b4 cap clobber precedent).
		tp[20] = htonl(0x3F8068FFu);  // lis  r28, 0x68ff
		tp[21] = htonl(0x639CEFD0u);  // ori  r28, r28, 0xefd0  → r28=0x68ffefd0 (KDP+0xfd0)
		tp[22] = htonl(0x3C0068FFu);  // lis  r0, 0x68ff
		tp[23] = htonl(0x60004F00u);  // ori  r0, r0, 0x4f00    → r0=0x68ff4f00 ('Hnfo' record)
		tp[24] = htonl(0x901C0000u);  // stw  r0, 0(r28)        [KDP+0xfd0] = record
		// (3) [KDP+0x67c] is left for the NK to initialize.
		// The NK's cold-init writes [KDP+0x67c] = 0x68fff070 (ECB+0x70, the NK's
		// from-emulator interrupt-pending halfword).  OP_IRQ_NW reads this pointer
		// and writes 0 to 0x68fff070 to retire the interrupt post — that IS the
		// correct retirement path.  A prior attempt to overwrite [KDP+0x67c] with a
		// shadow address (0x68ff6084) in these two slots broke the NK's interrupt
		// dispatch: the NK posts level|0x8000 to whatever address is in [KDP+0x67c];
		// with our shadow value the ECB+0x70 pending cell was never set → no 68k
		// delivery → stall (dec_expiries=5 boot).  Fix: always nops here.
		tp[25] = htonl(0x60000000u);  // nop
		tp[26] = htonl(0x60000000u);  // nop
		uint32 idx = 27;
		// M6a Wave 2 recon (MPLibrary reboot-loop diagnosis): the DR emulator's
		// Mixed Mode Magic path (opcode 0xFE01, the $AAFE RoutineDescriptor
		// service) allocates a 0x220-byte 68k-context save record from a pool
		// the NK provisions in the ECB on real hardware:
		//   [ECB+0xE0] record array base (virtual)   [ECB+0xE4] base (physical)
		//   [ECB+0xE8] existence bitmap              [ECB+0xEC] in-use bitmap
		// Allocator at staged 0x5046e304: cntlzw([0xE8] & ~[0xEC]); if no free
		// bit it branches to entry-vector slot +0x3c (0x5046e8fc) — ZERO in the
		// static table — and the zero-fall-through stub re-enters table[0] →
		// this trampoline's cold start → 68k reset → the ~80 ms reboot loop.
		// Probe-verified live: all four words read 0 at the bail.
		//
		// Rung 2 Task T (plan 2026-06-11-m6a-rung2-mixedmode-switch, rev 2 C1):
		// the pool is now the NEWWORLD PROFILE DEFAULT (NS_NW_MM_POOL=0 opts
		// OUT for A/B; =1 is a harmless explicit-on no-op).  Base RELOCATED
		// 0x68ff5000 → 0x68ff5800: the old base was NOT a free gap — it is
		// the 'Hnfo' machine-detect scratch record (sheepshaver_glue.cpp seeds
		// [hnfo_rec+0x08] = irp_base+0x1000 = 0x68ff5000, and the ROM
		// copy-out at ROM+0xAC20 writes scratch +0x10..+0x17 — inside what
		// was MM save record 0).  New base per the sub-KDP occupancy map
		// (M6A-ONGOING-ENTRY-DESIGN.md "Rung 2 contracts" → "Sub-KDP occupancy
		// map"): pool = 0x68ff5800..0x68ff6080 (4 × 0x220), Task-X scratch
		// word reserved at 0x68ff6080, all clear of NKSystemInfo (0x68ff4000
		// +0x120), IRP banks (+0xDF0..0xEBC), Hnfo record (0x68ff4f00), Hnfo
		// scratch (0x68ff5000..0x68ff57ff reserve), the NK free-list
		// (KDP-0x7000 = 0x68ff7000) and the NK-supplied initial MM record
		// (0x68ffb8e0).  V=P flat model → virt and phys bases identical.
		// Guest-side (per-cycle) like the Hnfo re-assert: NK cold-init rebuilds
		// the ECB every cycle, so glue-time seeds would not survive.
		// Pool sizing: 4 records + the slot-15 loud stop (Task-0 Q-A pinned —
		// observed concurrent depth 1; never guess bigger, residue R-1).
		// SCOPE: this is the NS_NW_MM_POOL/Rung-2 pool on the newworld V=P
		// profile.  The live VM-on recipe (heavy-finder-v0227-vmon, NK v02.27)
		// runs NK's OWN 7-record pool at ECB 0x0fdff000, where slot 15 is a
		// MixedMode recursion-depth stop, not pool exhaustion (#2285).  Do not
		// size or debug that pool from this comment.
		bool mm_pool = MachineFrontierGate("NS_NW_MM_POOL");
		// Rung 2 Task Y (acceptance flip, plan rev 2 P6): NS_NW_MM_SWITCH is
		// the newworld profile DEFAULT (was env-opt-in through Tasks V..X).
		// Opt-out with NS_NW_MM_SWITCH=0 (A/B: restores the pre-switch
		// baseline — FE01 retry spin, 0 TVector visits, always-cold table[0]).
		// Paravirtual/OldWorld untouched (this whole lambda early-returns on
		// non-newworld profiles).
		//
		// Rung 2 Task V (plan rev 2 C11): the switch implies the pool —
		// the switch's whole point is that FE01 allocates a save record and the
		// NK switches contexts; switch-without-pool would park the first FE01
		// at the slot-15 exhaust stop by construction.  NS_NW_MM_POOL=0 with
		// the switch on (now the default) is a MISCONFIGURATION: log loudly and
		// re-enable the pool (the switch wins; a pool-only A/B needs
		// NS_NW_MM_SWITCH=0 too).
		const bool mm_switch = MachineFrontierGate("NS_NW_MM_SWITCH");
		if (mm_switch && !mm_pool) {
			fprintf(stderr, "[NW-TRAMP] V: MISCONFIG — NS_NW_MM_POOL=0 with the "
			        "MixedMode switch on (switch implies pool, plan rev 2 C11); "
			        "ignoring the pool opt-out and provisioning the pool. "
			        "For a pool-off A/B set NS_NW_MM_SWITCH=0 as well.\n");
			mm_pool = true;
		}
		if (mm_pool) {
			// (a) Idempotent constant re-asserts — SAFE on every entry
			//     (cold or warm): base pointers + existence bitmap never
			//     change after provisioning.
			tp[idx++] = htonl(0x3F8068FFu);  // lis  r28, 0x68ff
			tp[idx++] = htonl(0x639CF000u);  // ori  r28, r28, 0xf000 → r28=ECB
			tp[idx++] = htonl(0x3C0068FFu);  // lis  r0, 0x68ff
			tp[idx++] = htonl(0x60005800u);  // ori  r0, r0, 0x5800   → 0x68ff5800
			tp[idx++] = htonl(0x901C00E0u);  // stw  r0, 0xE0(r28)    pool base (virt)
			tp[idx++] = htonl(0x901C00E4u);  // stw  r0, 0xE4(r28)    pool base (phys, V=P)
			tp[idx++] = htonl(0x3C00F000u);  // lis  r0, 0xF000       → 4-slot bitmap
			tp[idx++] = htonl(0x901C00E8u);  // stw  r0, 0xE8(r28)    existence bitmap
			// (b) COLD-ARM-ONLY INVARIANT (plan rev 2 C3): the [ECB+0xEC]
			//     in-use-bitmap wipe is DESTRUCTIVE on a warm re-entry — it
			//     frees records that may hold live 68k contexts (Tasks V/W
			//     round trips).  Today table[0] is always-cold (PROBE-O1:
			//     1 cold entry, 0 re-entries per boot), so every-entry ==
			//     cold-only and this placement is exact.  Task X's R2
			//     discriminator MUST wrap exactly these two words inside its
			//     cold arm (the scratch word reserved at 0x68ff6080 is the
			//     discriminator's home); the (a) re-asserts above may stay
			//     on both arms.  Task-W update: under NS_NW_MM_SWITCH the W
			//     discriminator (below) routes warm table[0] entries around
			//     this trampoline entirely, so the wipe IS structurally
			//     cold-only there; switch-off keeps the documented-invariant
			//     status (always-cold regime, every-entry == cold-only).
			tp[idx++] = htonl(0x38000000u);  // li   r0, 0
			tp[idx++] = htonl(0x901C00ECu);  // stw  r0, 0xEC(r28)    in-use bitmap (COLD ARM ONLY)
		}
		// Rung 2 Task V (NS_NW_MM_SWITCH, newworld default-ON since Task Y): the
		// guest-authored KDP flag seed that breaks the FE01 retry spin — Q-C PINNED
		// (M6A-ONGOING-ENTRY-DESIGN.md "Rung 2 contracts" → Q-C).  The spin's
		// pivot is the NK switch-to-context service 0x503143a0 (reached via
		// [KDP+0x5f4] from the slot-1 stub):
		//   (1) `mtcrf 0x3f,r7; bnel cr2,…` classifies the call from the
		//       stub-composed [KDP+0x660] flags word; seeded 0, cr2eq==0 ⇒
		//       every slot-1 call bounces "not from emulator" having done
		//       nothing ⇒ command byte stays 0 ⇒ FE07 EQ ⇒ rte ⇒ retry.
		//       Seed: set bit 0x00200000 (= cr2eq under mtcrf 0x3f; the
		//       stub's rlwimi chain only composes bits 0x80000000/0x20, so
		//       the bit passes straight through into cr2).  OR, not store —
		//       preserve whatever else the NK/stub family derives.
		//   (2) The former [KDP+0x340/+0x344] MRU pair-0 pre-seed is absent.
		//       It forged the NK's cache output and was independently measured
		//       redundant with both cache forges off (POKE-LEDGER #4). The faithful
		//       MMCB DBAT lets the real slow path resolve and populate its own cache.
		// PLACEMENT (survival rationale): the flag is KDP-page state. NK cold-init
		// wipes the KDP page after init_emul_ppc, so a glue-time seed would not
		// survive. The trampoline runs at table[0] dispatch after cold-init.
		// Cold/warm classification (Task-V review): (a)-class — the
		// [KDP+0x660] OR may stay on both Task-X arms (idempotent). Task-W's
		// discriminator routes warm entries around this trampoline today.
		// FE07 needs NO implementation (plan rev 2 P8 satisfied by Q-C):
		// its `bne` falls through when the completion path writes a nonzero
		// command byte — the DR side is complete.
		// MSR: NO new MSR writes (Q-E verdict — the MixedMode excursion's MSR
		// is per-context, carried by the NK switch's ctx SRR1 slot).
		// Budget: +5 words; pool+switch maximal layout = 42 insns ending
		// before ROM+0x429be8, still below the 0x429c00 stop stubs.
		if (mm_switch) {
			tp[idx++] = htonl(0x3F8068FFu);  // lis  r28, 0x68ff
			tp[idx++] = htonl(0x639CE000u);  // ori  r28, r28, 0xe000 → r28=KDP (0x68ffe000)
			tp[idx++] = htonl(0x801C0660u);  // lwz  r0, 0x660(r28)
			tp[idx++] = htonl(0x64000020u);  // oris r0, r0, 0x0020   set "from emulator" bit 0x00200000
			tp[idx++] = htonl(0x901C0660u);  // stw  r0, 0x660(r28)   [KDP+0x660] flags word
		}
		tp[idx] = htonl(0x3B800000u);  // li   r28, 0            (restore trampoline invariant)

		// M6a Wave 1, UserModeMSR transition (memo §5.2; plan rev 2 findings 1+5).
		// The unpatched ROM's jump68k dispatch tail does mtsrr0/mtsrr1/rfi with
		// UserModeMSR = [KDP-0x964] = 0x0000D032 (EE=1, PR=1); the Path-A redirect
		// dropped the mtsrr1, and this trampoline path performed NO MSR transition
		// at all — post-M3a (real stored MSR) the 68k world otherwise runs with the
		// NK's EE=0 MSR and the deferral machinery holds interrupts forever.
		// Site choice (rev 2 finding 5, preferred): trampoline-side GUEST
		// instructions, with the architectural mtmsr riding execute_mtmsr's EE 0→1
		// edge re-raise (M3a Task 3) — a host-side seed would bypass that re-raise.
		// (M6A-ONGOING-ENTRY-DESIGN correction: the original `lwz r0,-0x964(r1)`
		// assumed r1=KDP, but table[0] arrives with the CONTEXT-RESTORED register
		// file — r1=0 at cold boot — and the lwz faulted at guest 0-0x964
		// (Boot B's actual death, ea=0x...fffff69c; delivered_dec was 0: interrupt
		// plumbing was never reached). UserModeMSR is loaded r1-independently via
		// immediates instead.)  The 222KB zero run leaves ample patch-word budget.
		// Env-gated NS_M6A_USER_MSR=1, DEFAULT OFF (rev 2 finding 1): EE=1 during
		// 68k execution routes the first DEC delivery through unverified NK
		// save/restore plumbing; Boot A (off) = clean stall capture, Boot B (on) =
		// rung-2 recon.  When OFF the trampoline is byte-identical to the
		// no-MSR-write layout (37 insns with the default pool, 27 with
		// NS_NW_MM_POOL=0, 42 with pool+switch; branch slot tracks b_idx).
		//
		// Rung 2 Task V resolution (Q-E verdict — QUARANTINE): the MixedMode
		// switch needs no trampoline-side MSR write (per-context MSR via the
		// NK switch), NS_M6A_USER_MSR remains a known-broken diagnostic
		// (zero-page slide, residue R-2), and combining it with the switch
		// historically also overran the 0x429c00 word budget. With
		// NS_NW_MM_SWITCH=1 the user-msr block is therefore DISABLED, loudly.
		bool user_msr = MachineEnvFlag("NS_M6A_USER_MSR");
		if (mm_switch && user_msr) {
			fprintf(stderr, "[NW-TRAMP] V: NS_M6A_USER_MSR=1 ignored under "
			        "NS_NW_MM_SWITCH=1 (Q-E verdict: per-context MSR via the NK "
			        "switch; user-msr stays quarantined known-broken diagnostic)\n");
			user_msr = false;
		}
		uint32 b_idx = idx + 1;
		if (user_msr) {
			tp[b_idx++] = htonl(0x3C000000u);  // lis  r0, 0             r1-independent immediate load
			tp[b_idx++] = htonl(0x6000D032u);  // ori  r0, r0, 0xd032    r0 = UserModeMSR (EE=1, PR=1)
			tp[b_idx++] = htonl(0x7C000124u);  // mtmsr r0               (EE-edge re-raise fires)
		}
		// b → mirror cold-start 0x5046e964 (offset computed from the b's own slot)
		tp[b_idx] = htonl(0x48000000u |
		                  ((0x46e964u - (tramp_offset + b_idx * 4)) & 0x03FFFFFCu));
		// Trampoline budget: 48 words (0x429b40–0x429bff). b_idx is the last slot.
		// Maximal layout (pool+switch+VIA_IFR) uses 42 words (b_idx=41).
		// VIA_IFR uses 0 trampoline words (redirects the existing branch slot only).
		// This fires at PatchROM time — a boot with an over-budget trampoline means
		// some new feature added words without accounting for the fixed section.
		if (b_idx > 47) {
			fprintf(stderr, "[NW-TRAMP] BUDGET OVERRUN: b_idx=%u > 47 (48-word limit). "
			        "Trampoline writes past 0x429bff into patch-space! "
			        "Reduce word count or extend the budget region.\n", (unsigned)b_idx);
		}

		// Rung 2 Task W (NS_NW_MM_SWITCH pair; plan "Task W: FE02 switch-back"):
		// the WARM/ONGOING arm at table[0].  Live falsification (Task-W boots
		// 1-2, addendum "Task W results"): the native MixedMode completion
		// does NOT call the NK switch service 0x503143a0 (zero backward-
		// direction visits; slow/error/save legs zero) — it re-enters the
		// 68k-emulator world by branching THROUGH THE ENTRY-VECTOR TABLE
		// (the forward hit path planted [ctx+0x5c]:=[KDP+0x648] for exactly
		// this), arriving at table[0] with the native glue's register file
		// (r1=native stack 0x103ffa2c, r24=scratch junk).  The always-cold
		// trampoline then rewrote guest[0]/[4] and cold-started the 68k — a
		// reset per excursion (design doc §2.4 failure mode (ii), live: ring
		// `100266f2 → 0 → 1 → 5000002c`, 68k reset PC).  Fix: a cold/warm
		// discriminator in a NEW verified-zero region (the trampoline's
		// the stop remains a separate bounded patch — plan Task-W note),
		// table[0] → 0x50429d00:
		//   COLD (scratch 0x68ff6080 == 0): set scratch := 1, b trampoline —
		//        cold-start exactly once per boot; the [ECB+0xEC] wipe and the
		//        V seeds become STRUCTURALLY cold-only (rev 2 C3).
		//   WARM (scratch != 0): re-assert pool constants [ECB+0xE0/E4/E8] —
		//        the NK ctx save writes through r6=ECB (probed live:
		//        [ECB+0xEC]=saved r12=0x5046e1a0; ctx slot stride 8 puts
		//        saved r11 at +0xE4) and OVERLAYS the pool words on every
		//        switch-out; without the warm re-assert the next FE01
		//        allocation computes the record's PHYS address from saved-r11
		//        junk (0x0002f072, the stub's MSR fiction) and the NK would
		//        save 0x220 bytes into low 68k RAM.  [ECB+0xEC] is NOT touched
		//        (the in-use record is live at warm entry; the word
		//        accumulates overlay junk in bits 1/3 — residue R-10 in the
		//        addendum) — then b 0x5046f900, the DISPLACED original
		//        table[0] target: the slot-0 stub saves caller r7-r13 and
		//        exits via [KDP+0x5f0]=NK 0x50313bf8, which restores the
		//        parked emulator ctx → resume 0x5046e1a0 → the FE01 service
		//        reads the command byte and completes (e1f4: r24:=saved 68k
		//        PC — the post-$AAFE resume).
		// Register contract: warm arm clobbers r0/cr0 (PPC-ABI volatile; the
		// DR/glue protocol treats them so on the forward leg too) and CTR
		// (dead at entry — the caller arrived via bctr, and the architectural
		// slot stubs clobber it immediately with mtctr r1); r28 is stashed in
		// CTR and restored.  Scratch 0x68ff6080 is the occupancy-map address
		// RESERVED for Task X's R2 discriminator — Task W uses it minimally
		// (cold-once test-and-set); Task X refines (re-census, route
		// decision, R4) on top of this provisional arm.
		// PatchROM-time only (rev 2 C4); verify-zero-first on the whole
		// region (rev 2 C6).  Switch-off: table[0] → trampoline direct,
		// byte-identical to the pre-W layout (region not written).
		uint32 tbl0_target = tramp_offset;  // default: always-cold trampoline
		if (mm_switch) {
			const uint32 w_offset = 0x429d00;
			uint32 *wp = (uint32 *)(ROMBaseHost + w_offset);
			// COLD-ARM EXTRA SEED ([KDP+0x658], one-iteration re-pin, Task-W
			// boot 4): the warm route reaches the NK selector service —
			// the completion calls table[0] with r3=0xff (THE COMMAND BYTE
			// rides in r3) and LR=0x500ef258 (its continuation) → 0x50313cc8
			// `beq cr2` → 0x50312af8 `lwz r9, 0x658(r1)` — the switch-back
			// TARGET ctx is **[KDP+0x658]**, live-probed GARBAGE (=1).
			// Writer census (W2 rev 3.1 item 5 correction of the original
			// "no NK writer" claim): ONE cold-init writer exists in the NK
			// image — `stw r12,0x658(r1)` at static 0x310834 (dump-verified,
			// the live-garbage source).  It runs during NK cold-init, i.e.
			// BEFORE table[0] dispatch, so this cold-arm seed wins; there is
			// NO post-init/switch-path writer.  Residue: an NK reset/re-init
			// would re-run 0x310834 and re-garbage the word while the
			// discriminator scratch stays warm (addendum residue R-15).
			// The restore-from-junk resumed at a data address (boot-3
			// SIGSEGV, resume PC 0x68fff740).  Semantics = "the 68k-emulator
			// context block" (the paravirtual CR-injection writes the parked
			// emulator's saved CR at [[KDP+0x658]]+0xdc — sheepshaver_glue
			// :2276, main_unix :2678; ECB ctx slot +0xdc = saved r13/CR,
			// design doc §2.1) → seed [KDP+0x658] = ECB 0x68fff000.
			// KDP-page state ⇒ trampoline-resident timing like the V seeds;
			// the trampoline itself is at its 48-word budget, so the seed
			// lives on THIS cold arm (same once-per-boot, post-NK-init).
			//
			// W2 rev 3.1 item 6 (one-word hardening, red-team endorsed):
			// cold-arm `[KDP-0x14]:=ECB` right after the [KDP+0x658] seed —
			// [KDP-0x14] is the NK's "current context" word (the forward hit
			// path writes [KDP-0x14]:=pair); seeding it to the ECB gives the
			// pre-first-switch window a sane current-ctx instead of NK-init
			// junk.  Register state verified: r28=KDP, r0=ECB live there.
			//
			// W2 rev 3.1 item 2 (THE warm-arm world flip, R-12): the warm
			// arm now performs the [KDP+0x65c] current-world flip —
			// [KDP+0x65c] is the slot-stub SAVE TARGET (`lwz r6,0x65c(r1)`,
			// design doc §1.3) and must hold the OUTGOING world's ctx: ECB
			// while the 68k world runs (forward switch parks the emulator
			// there), MMCB during native excursions (the warm switch-back
			// must park the NATIVE ctx there, not overwrite the parked
			// emulator — Task-W boot 5's self-switch).  The warm arm runs
			// exactly when the native completion re-enters via table[0], so
			// set [KDP+0x65c]:=MMCB (0x68fff400) here, before the slot-0
			// stub saves through it.  The ECB-restoring half of the flip is
			// the slot-1 retargeted region below (forward direction).
			// Region: 30 words, 0x429d00..0x429d74 (end exclusive 0x429d78).
			static const uint32 w_code[] = {
				0x7F8903A6u,  // 0x429d00: mtctr r28          stash caller r28 (CTR dead: arrived via bctr)
				0x3F8068FFu,  // 0x429d04: lis   r28, 0x68ff
				0x639C6080u,  // 0x429d08: ori   r28, r28, 0x6080 → r28 = R2 scratch 0x68ff6080
				0x801C0000u,  // 0x429d0c: lwz   r0, 0(r28)
				0x2C000000u,  // 0x429d10: cmpwi r0, 0         (cr0 only — cr2 is the DR mode field)
				0x40820028u,  // 0x429d14: bne   +0x28 (warm arm 0x429d3c)
				// cold arm — r0/r28/CTR free by the cold-start contract:
				0x38000001u,  // 0x429d18: li    r0, 1
				0x901C0000u,  // 0x429d1c: stw   r0, 0(r28)    scratch := 1 (cold exactly once)
				0x3F8068FFu,  // 0x429d20: lis   r28, 0x68ff
				0x639CE000u,  // 0x429d24: ori   r28, r28, 0xe000 → r28 = KDP
				0x3C0068FFu,  // 0x429d28: lis   r0, 0x68ff
				0x6000F000u,  // 0x429d2c: ori   r0, r0, 0xf000   → r0 = ECB
				0x901C0658u,  // 0x429d30: stw   r0, 0x658(r28) [KDP+0x658] = emulator ctx (NK switch-back target)
				0x901CFFECu,  // 0x429d34: stw   r0, -0x14(r28) [KDP-0x14] = ECB (item-6 hardening: current ctx)
				0x4BFFFE08u,  // 0x429d38: b     0x50429b40    → the cold trampoline
				// warm arm — preserves everything except r0/cr0/CTR:
				0x3F8068FFu,  // 0x429d3c: lis   r28, 0x68ff
				0x639CF000u,  // 0x429d40: ori   r28, r28, 0xf000 → r28 = ECB
				0x3C0068FFu,  // 0x429d44: lis   r0, 0x68ff
				0x60005800u,  // 0x429d48: ori   r0, r0, 0x5800   → 0x68ff5800 (pool base)
				0x901C00E0u,  // 0x429d4c: stw   r0, 0xE0(r28)  pool virt base re-assert
				0x901C00E4u,  // 0x429d50: stw   r0, 0xE4(r28)  pool phys base re-assert (overlay repair)
				0x3C00F000u,  // 0x429d54: lis   r0, 0xF000     → existence bitmap
				0x901C00E8u,  // 0x429d58: stw   r0, 0xE8(r28)  existence bitmap re-assert
				// the world flip (rev 3.1 item 2): [KDP+0x65c] := MMCB
				0x3F8068FFu,  // 0x429d5c: lis   r28, 0x68ff
				0x639CE000u,  // 0x429d60: ori   r28, r28, 0xe000 → r28 = KDP
				0x3C0068FFu,  // 0x429d64: lis   r0, 0x68ff
				0x6000F400u,  // 0x429d68: ori   r0, r0, 0xf400   → r0 = MMCB
				0x901C065Cu,  // 0x429d6c: stw   r0, 0x65c(r28) [KDP+0x65c] = MMCB (native excursion = outgoing world)
				0x7F8902A6u,  // 0x429d70: mfctr r28            restore caller r28
				0x48045B8Cu,  // 0x429d74: b     0x5046f900     ongoing entry = original slot-0 stub
			};
			const size_t w_n = sizeof(w_code) / sizeof(w_code[0]);
			bool w_zero = true;
			for (size_t i = 0; i < w_n; i++)
				if (ntohl(wp[i]) != 0) { w_zero = false; break; }
			if (!w_zero) {
				fprintf(stderr, "[NW-TRAMP] W: discriminator site ROM+0x%x not zero "
				        "— ongoing arm SKIPPED (table[0] stays always-cold)\n",
				        w_offset);
			} else {
				for (size_t i = 0; i < w_n; i++)
					wp[i] = htonl(w_code[i]);
				tbl0_target = w_offset;
				fprintf(stderr, "[NW-TRAMP] W: table[0] → cold/warm discriminator "
				        "0x50429d00 (scratch 0x68ff6080; cold → trampoline once; "
				        "warm → pool re-assert + [KDP+0x65c]:=MMCB flip + "
				        "b 0x5046f900 slot-0 stub)\n");
			}

			// W2 rev 3.1 item 1: the slot-1 (forward-direction) half of the
			// [KDP+0x65c] world-flip discipline (R-12).  Slot 1 is the
			// FE01/MixedMode entry the 68k world consumes (Q-B: the only
			// consumed slot); every traversal means "the 68k-emulator world
			// is the outgoing world", so [KDP+0x65c] must be ECB before the
			// stub body saves through it / before the next forward switch
			// parks the emulator there.  Mechanism (red-team corrected
			// design — NOT an in-place prepend, NOT patch_68k_emul): a
			// RETARGETED 7-word region after the enlarged W region, doing
			// the flip then falling into the ORIGINAL slot-1 stub body at
			// 0x5046fa00 (= 0x46e8c4 + 0x113c, the displaced static branch
			// target).  Clobbers r0/CTR only — the same registers the
			// architectural stub body clobbers in its first words (mtctr r1;
			// lwz r1,XLM_KERNEL_DATA(0)), so the prepend is
			// convention-transparent.  Idempotent on every call (stores the
			// constant ECB).  Switch-off: NEITHER write happens (this whole
			// block is mm_switch-gated) — the table word keeps its static
			// 0x4800113c and the region stays zero, byte-identical baseline.
			// Verify discipline: region verify-zero-first (rev 2 C6); the
			// table word is NONZERO by design, so it gets the sibling
			// verify-EXPECTED check (== 0x4800113c) — loud skip otherwise.
			// Task-X fold (W2 review minor): the slot-1 flip only arms when
			// the W discriminator actually landed (tbl0_target == w_offset).
			// Half-armed would be the ECB half of the flip with NO MMCB half
			// (the warm arm lives in the W region): the first native
			// completion's warm save would then overwrite the parked emulator
			// ctx again (Task-W boot-5 self-switch) — belt-and-braces over
			// half-armed discipline.
			if (tbl0_target != w_offset) {
				fprintf(stderr, "[NW-TRAMP] W2: slot-1 flip SKIPPED — W "
				        "discriminator did not land (table[0] stays always-cold; "
				        "a half-armed flip would re-open the boot-5 self-switch)\n");
			} else {
				const uint32 s1_offset = 0x429d80;            // mirror 0x50429d80
				const uint32 slot1_offset = 0x46e8c0 + 0x04;  // entry-vector slot 1
				const uint32 slot1_expected = 0x4800113Cu;    // b +0x113c → 0x46fa00 (static)
				static const uint32 s1_code[] = {
					0x7C2903A6u,  // 0x429d80: mtctr r1            stash caller r1 (CTR dead: stub body re-clobbers)
					0x80202804u,  // 0x429d84: lwz   r1, 0x2804(0) r1 = [XLM_KERNEL_DATA] = KDP
					0x3C0068FFu,  // 0x429d88: lis   r0, 0x68ff
					0x6000F000u,  // 0x429d8c: ori   r0, r0, 0xf000 → r0 = ECB
					0x9001065Cu,  // 0x429d90: stw   r0, 0x65c(r1) [KDP+0x65c] = ECB (68k world = outgoing world)
					0x7C2902A6u,  // 0x429d94: mfctr r1            restore caller r1
					0x48045C68u,  // 0x429d98: b     0x5046fa00    → the original slot-1 stub body
				};
				const size_t s1_n = sizeof(s1_code) / sizeof(s1_code[0]);
				uint32 *s1p = (uint32 *)(ROMBaseHost + s1_offset);
				uint32 *slot1 = (uint32 *)(ROMBaseHost + slot1_offset);
				bool s1_zero = true;
				for (size_t i = 0; i < s1_n; i++)
					if (ntohl(s1p[i]) != 0) { s1_zero = false; break; }
				if (!s1_zero) {
					fprintf(stderr, "[NW-TRAMP] W2: slot-1 flip region ROM+0x%x not "
					        "zero — flip SKIPPED (slot 1 keeps its static stub)\n",
					        s1_offset);
				} else if (ntohl(*slot1) != slot1_expected) {
					fprintf(stderr, "[NW-TRAMP] W2: entry-vector slot 1 ROM+0x%x reads "
					        "%08x (expected %08x) — flip SKIPPED\n",
					        slot1_offset, ntohl(*slot1), slot1_expected);
				} else {
					for (size_t i = 0; i < s1_n; i++)
						s1p[i] = htonl(s1_code[i]);
					*slot1 = htonl(0x48000000u |
					               ((s1_offset - slot1_offset) & 0x03FFFFFCu));
					fprintf(stderr, "[NW-TRAMP] W2: slot 1 → flip region 0x50429d80 "
					        "([KDP+0x65c]:=ECB, then b 0x5046fa00 original stub)\n");
				}
			}
		}
		*tbl0 = htonl(0x48000000u | ((tbl0_target - 0x46e8c0u) & 0x03FFFFFCu));
		                             // table[0] → discriminator (switch-on) / trampoline

		// M6a Wave 2 item #2 (M6A-WAVE2-SHIM-RECON.md §2 quick-win): the 68k
		// "diagnosable stop" stubs the vectors above point at — one `bra.s *`
		// (0x60FE) self-loop per vector, 0x10 apart in the same mirror zero run,
		// safely past the trampoline code (ends ≤ ROM+0x429bf8 (pool+switch
		// maximal layout; pool+msr was 0x429be0 — msr and switch are mutually
		// exclusive, see the Task-V quarantine above)):
		//   0x50429c00  illegal-instruction stop (vector offset 0x10)
		//   0x50429c10  A-line stop              (vector offset 0x28)
		//   0x50429c20  F-line stop              (vector offset 0x2C)
		// A vectored 68k exception parks the world at one of these unique PCs,
		// probe-able via NS_PROBE_PC, instead of the memo §1.3 PC=0 slide.
		const uint32 stub_offset = 0x429c00;
		uint16 *sp = (uint16 *)(ROMBaseHost + stub_offset);
		sp[0x00 / 2] = htons(0x60FE);  // bra.s *  (illegal stop)
		sp[0x10 / 2] = htons(0x60FE);  // bra.s *  (A-line stop)
		sp[0x20 / 2] = htons(0x60FE);  // bra.s *  (F-line stop)

		// Rung 2 Task T (plan rev 2 P2): entry-vector slot 15 (+0x3c) is the
		// DR allocator's no-free-record bail target (0x5046e304: cntlzw of
		// [ECB+0xE8] & ~[ECB+0xEC]; exhaustion → b slot 15).  Statically it is
		// POWERPC_ILLEGAL == 0x00000000 (emul_op.h:26; patch_68k_emul writes
		// branches at slots 0-3,5 and zeros elsewhere), so exhaustion used to
		// fall through zeros into table[0] → cold start → the ~80 ms reboot
		// loop.  Plant a LOUD STOP instead: slot 15 → a unique parked-PC PPC
		// `b *` self-loop at mirror 0x50429cf0 (the Q-B advance-enumeration
		// address, above the 0x429c30 budget line; the Task-U slots will use
		// 0x429c40..0x429cd0).  Any pool exhaustion now parks at a probe-able
		// PC (NS_PROBE_PC=0x50429cf0) — this is also the pool-sizing tripwire
		// (residue R-1: re-measured at Task Y via this stop never firing).
		// With NS_NW_MM_POOL=0 (A/B opt-out) the FIRST FE01 parks here —
		// a loud park replaces the old reboot-loop signature by design.
		// Both writes are verify-zero-first (rev 2 C6 — the bra.s stubs above
		// predate that rule; do not copy them).  PatchROM-time only (rev 2 C4).
		const uint32 exhaust_stub_offset = 0x429cf0;          // mirror 0x50429cf0
		const uint32 slot15_offset = 0x46e8c0 + 0x3c;         // entry-vector slot 15
		uint32 *exhaust_stub = (uint32 *)(ROMBaseHost + exhaust_stub_offset);
		uint32 *slot15 = (uint32 *)(ROMBaseHost + slot15_offset);
		if (ntohl(*exhaust_stub) != 0) {
			fprintf(stderr, "[NW-TRAMP] slot-15 exhaust stub site ROM+0x%x not zero "
			        "(%08x) — skipping loud stop\n",
			        exhaust_stub_offset, ntohl(*exhaust_stub));
		} else if (ntohl(*slot15) != 0) {
			fprintf(stderr, "[NW-TRAMP] entry-vector slot 15 ROM+0x%x not zero "
			        "(%08x, expected POWERPC_ILLEGAL=0) — skipping loud stop\n",
			        slot15_offset, ntohl(*slot15));
		} else {
			*exhaust_stub = htonl(0x48000000u);  // b *  (parked self-loop)
			*slot15 = htonl(0x48000000u |
			                ((exhaust_stub_offset - slot15_offset) & 0x03FFFFFCu));
			fprintf(stderr, "[NW-TRAMP] T: slot 15 (+0x3c, allocator exhaustion) → "
			        "loud stop 0x50429cf0 (b *)\n");
		}

		// Rung 2 Task U (plan rev 2; Q-B pinned consumed-slot map,
		// M6A-ONGOING-ENTRY-DESIGN.md "Rung 2 contracts" → Q-B): under the
		// live FE01 path ONLY slot 1 is consumed (10M visits; slots 2/3/5
		// zero visits; slot 0 = the one cold start) and slot 1 ALREADY has
		// its real static branch from patch_68k_emul — so Task U plants NO
		// new real handlers.  The remaining ZERO slots (4 — the
		// deliberately-dead interrupt vector — and 6-14, all
		// POWERPC_ILLEGAL == 0x00000000) were zero-slides: any future
		// fall-through would slide through zeros into table[0] → cold start
		// → the reboot-loop signature.  Plant one UNIQUE parked-PC PPC
		// `b *` self-loop per dead slot, at exactly the Q-B
		// advance-enumeration addresses (the Task-U gate is live
		// parked-PCs ⊆ this set — expected EMPTY in the current regime):
		//   slot  4 → 0x50429c40    slot 10 → 0x50429c90
		//   slot  6 → 0x50429c50    slot 11 → 0x50429ca0
		//   slot  7 → 0x50429c60    slot 12 → 0x50429cb0
		//   slot  8 → 0x50429c70    slot 13 → 0x50429cc0
		//   slot  9 → 0x50429c80    slot 14 → 0x50429cd0
		// (slot 15 → 0x50429cf0 is Task T's exhaust stop above.)
		// Same idiom as slot 15: verify-zero-first on BOTH the table slot
		// and the stub site (rev 2 C6), PatchROM-time only (rev 2 C4),
		// after the mirror memcpy.  Slots 0-3,5 keep their static branches
		// (unconsumed ≠ parked).
		{
			static const struct { uint8 slot; uint32 stub; } u_slots[] = {
				{  4, 0x429c40u }, {  6, 0x429c50u }, {  7, 0x429c60u },
				{  8, 0x429c70u }, {  9, 0x429c80u }, { 10, 0x429c90u },
				{ 11, 0x429ca0u }, { 12, 0x429cb0u }, { 13, 0x429cc0u },
				{ 14, 0x429cd0u },
			};
			uint32 u_mask = 0;
			for (size_t i = 0; i < sizeof(u_slots) / sizeof(u_slots[0]); i++) {
				const uint32 slot_offset = 0x46e8c0u + u_slots[i].slot * 4u;
				const uint32 u_stub_offset = u_slots[i].stub;
				uint32 *slot_p = (uint32 *)(ROMBaseHost + slot_offset);
				uint32 *stub_p = (uint32 *)(ROMBaseHost + u_stub_offset);
				if (ntohl(*stub_p) != 0) {
					fprintf(stderr, "[NW-TRAMP] U: slot-%u stub site ROM+0x%x "
					        "not zero (%08x) — skipping loud stop\n",
					        u_slots[i].slot, u_stub_offset, ntohl(*stub_p));
					continue;
				}
				if (ntohl(*slot_p) != 0) {
					fprintf(stderr, "[NW-TRAMP] U: entry-vector slot %u ROM+0x%x "
					        "not zero (%08x, expected POWERPC_ILLEGAL=0) — "
					        "skipping loud stop\n",
					        u_slots[i].slot, slot_offset, ntohl(*slot_p));
					continue;
				}
				*stub_p = htonl(0x48000000u);  // b *  (parked self-loop)
				*slot_p = htonl(0x48000000u |
				                ((u_stub_offset - slot_offset) & 0x03FFFFFCu));
				u_mask |= 1u << u_slots[i].slot;
			}
			fprintf(stderr, "[NW-TRAMP] U: dead entry-vector slots {4,6-14} → "
			        "unique loud stops 0x50429c40..0x50429cd0 "
			        "(written mask=0x%04x, expected 0x7fd0)\n", u_mask);
		}

		// FE1F-service-surface Task A (plan rev 3, RATIFIED 2026-06-11) — the
		// rung-2 "dead slots get loud stops" policy is RETIRED: the slots were
		// never dead.  The raw ROM's `twi 31,r31,N` placeholders (0x0fff000N at
		// file 0x36e8c0+4N, raw md5 7b1378be…; slot 14 duplicates 0x0d — the
		// ROM's own quirk, restored verbatim) ARE the design: executing a slot
		// raises a program interrupt (vector 0x700) and the NK's published
		// handler ([KDP+0x37c]=0x50314700 [PROBE✓]) decodes the slot id and
		// dispatches through the exit-pointer array [KDP+0x5f0+4·slot] — the
		// same NK selector-service gateway regime the sc surface traverses.
		// Slot 15 (Task T's allocator-exhaustion stop) IS also a raw
		// placeholder (0x0fff000f at file 0x36e8fc, re-verified this session)
		// → restored too; the exhaustion diagnostics move to telemetry on the
		// 0x700 delivery path (SheepExcProgramShim's slot-15 loud line +
		// delivered-program counter, sheepshaver_glue.cpp).
		//
		// Restore is NEWWORLD DEFAULT since Task C (acceptance battery green
		// pre/post-flip); explicit-"0"-only opt-out NS_NW_FE1F_SURFACE=0 (the
		// NS_NW_SC_SURFACE polarity precedent — the same gate, same polarity,
		// arms the 0x700 delivery surface in init_emul_ppc).  Opted out, the
		// Task-T/U stops above stay and the 0x5000f248 park baseline is
		// byte-identical.  Verify-EXPECTED discipline: each slot's current
		// word must be exactly the stop branch Task T/U wrote above (same
		// branch arithmetic), else skip loudly.
		if (MachineFrontierGate("NS_NW_FE1F_SURFACE")) {
			static const struct { uint8 slot; uint32 stub; uint32 raw; } r_slots[] = {
				{  4, 0x429c40u, 0x0fff0004u }, {  6, 0x429c50u, 0x0fff0006u },
				{  7, 0x429c60u, 0x0fff0007u }, {  8, 0x429c70u, 0x0fff0008u },
				{  9, 0x429c80u, 0x0fff0009u }, { 10, 0x429c90u, 0x0fff000au },
				{ 11, 0x429ca0u, 0x0fff000bu }, { 12, 0x429cb0u, 0x0fff000cu },
				{ 13, 0x429cc0u, 0x0fff000du }, { 14, 0x429cd0u, 0x0fff000du },
				{ 15, 0x429cf0u, 0x0fff000fu },  // Task T's exhaust stop, see note
			};
			uint32 r_mask = 0;
			for (size_t i = 0; i < sizeof(r_slots) / sizeof(r_slots[0]); i++) {
				const uint32 slot_offset = 0x46e8c0u + r_slots[i].slot * 4u;
				const uint32 expected = 0x48000000u |
					((r_slots[i].stub - slot_offset) & 0x03FFFFFCu);
				uint32 *slot_p = (uint32 *)(ROMBaseHost + slot_offset);
				if (ntohl(*slot_p) != expected) {
					fprintf(stderr, "[NW-FE1F] restore: slot %u ROM+0x%x holds "
					        "%08x, expected the Task-%s stop %08x — skipping\n",
					        r_slots[i].slot, slot_offset, ntohl(*slot_p),
					        r_slots[i].slot == 15 ? "T" : "U", expected);
					continue;
				}
				*slot_p = htonl(r_slots[i].raw);
				r_mask |= 1u << r_slots[i].slot;
			}
			fprintf(stderr, "[NW-FE1F] raw twi placeholders RESTORED over the "
			        "parked stops, slots {4,6-15} (mask=0x%04x, expected 0xffd0; "
			        "slot 14 = raw 0x0fff000d quirk verbatim) — twi → 0x700 → "
			        "[KDP+0x37c]=0x50314700\n", r_mask);
		}

		// 68k PC-desync fix — DR r0≡0 invariant re-assert (plan
		// 2026-06-11-68k-pc-desync Task A; root cause BINDING-pinned in
		// DSAT-WALL-RECON.md "Task 0 — the re-dispatch mechanism pinned",
		// commit c8429b23).  The DR maintains a standing invariant r0 == 0 in
		// the 68k-emulator world: its flag-writeback idiom is `addco. rX,rX,r0`
		// (mirror 0x50460c64), and this very stub composes constants from it
		// (`oris r6,r0,0x1300` @0x5046e2bc, `ori r6,r0,0xe05c` @0x5046e360,
		// `stw r0,0x210(r5)` @0x5046e34c — all verified [PATCH] this task).
		// Our M6A FE1F twi-callout PROGRAM delivery saves the in-flight r0
		// (= the NK service selector, e.g. 0x36 — the DR's own marshalling ABI,
		// `mr r0,r8` @0x5046db48) into the emulator ctx r0 slot (+0x104); the
		// NK save-and-switch (0x50312b0c) deliberately does NOT save r0 (the
		// invariant is its contract), so every later world switch-IN reloads
		// the stale selector into r0 and the first poisoned addco.-class
		// writeback mis-dispatches the 68k stream (the e388 selector shim's
		// jmp landed at 0xe412 = 0xe3dc + 0x36 → line-1111 → SysError 10 →
		// the DSAT wall).  On real hardware the slot-8 callout is a
		// parcels-patched direct call — no exception, no poisoned save.
		//
		// Fix shape (Task-0 BINDING; rev-2 F1 bctr-PRESERVING — no EE/MSR/rfi
		// semantics change, NK exit paths untouched): re-assert the invariant
		// with Apple's own `li r0,0` idiom (the 0x5046db7c callout-return
		// precedent) at the slot-exit re-entry point 0x5046e1a0 — the resume
		// PC every slot-1 world switch-out parks for the emulator ctx (LR of
		// the `bnel cr2,slot1` at 0x5046e19c).  Site survey (this task,
		// [PATCH]): the only link-calls into the entry-vector table are
		// e19c→slot1 (resume e1a0, THE consumed path), c9e4→slot2 (resume
		// c9e8) and c4f0→slot4 (resume c4f4) — the latter two are unconsumed
		// (Q-B census, zero visits) and are NOT patched; no other static
		// branch targets e1a0/e1a4.  r0 is provably dead across e19c→e1a0
		// (the NK switch reloads it from ctx regardless, so the raw code
		// cannot depend on it), making the zero safe on the bnel-not-taken
		// fall-through too.
		//
		// Mechanism: displace the word at 0x5046e1a0 (`lwz r1,0x10c(r3)`,
		// verify-EXPECTED-first) to a 3-word stub in the staged zero run
		// (0x429da0, above the 0x429d9c free line, verify-zero-first):
		// li r0,0; the displaced lwz; b 0x5046e1a4.  Staged copy ONLY (the
		// primary 0x5036e1a0 image is not executed by the DR regime).
		// NEWWORLD DEFAULT since the desync plan's Task C (acceptance battery
		// green pre/post-flip) — explicit-"0"-only opt-out
		// NS_NW_DR_R0_INVARIANT=0 (the NS_NW_SC_SURFACE/NS_NW_FE1F_SURFACE
		// polarity precedent: getenv+strcmp, NOT MachineEnvFlag).  Opted out,
		// neither region is written — byte-identical DSAT baseline
		// ([$C70]:=0x5000e448 #3391708, [$AF0]:=0x000A #3391720±1, SIGSEGV
		// ea=0x40000fffff42 @0x504661a0).  Paravirtual reach: NONE (inside
		// this MachineProfileIsNewWorld()-early-returning lambda AND the env
		// gate; legacy patch bodies untouched).
		if (!MachineFrontierGate("NS_NW_DR_R0_INVARIANT")) {
			fprintf(stderr, "[NW-DR-R0] r0-invariant fix OFF (NS_NW_DR_R0_INVARIANT=0 "
			        "opt-out) — the DSAT 68k PC-desync baseline is reproduced\n");
		} else {
			const uint32 site_offset = 0x46e1a0;       // mirror 0x5046e1a0 (slot-exit re-entry)
			const uint32 site_expected = 0x8023010Cu;  // lwz r1, 0x10c(r3)
			const uint32 r0_stub_offset = 0x429da0;    // staged zero run (free ≥ 0x429d9c)
			uint32 *site_p = (uint32 *)(ROMBaseHost + site_offset);
			uint32 *r0sp = (uint32 *)(ROMBaseHost + r0_stub_offset);
			if (ntohl(*site_p) != site_expected) {
				fprintf(stderr, "[NW-DR-R0] site ROM+0x%x reads %08x (expected %08x = "
				        "lwz r1,0x10c(r3)) — r0-invariant fix SKIPPED\n",
				        site_offset, ntohl(*site_p), site_expected);
			} else if (ntohl(r0sp[0]) != 0 || ntohl(r0sp[1]) != 0 || ntohl(r0sp[2]) != 0) {
				fprintf(stderr, "[NW-DR-R0] stub site ROM+0x%x not zero (%08x %08x %08x) "
				        "— r0-invariant fix SKIPPED\n",
				        r0_stub_offset, ntohl(r0sp[0]), ntohl(r0sp[1]), ntohl(r0sp[2]));
			} else {
				const uint32 stub_w0 = 0x38000000u;    // li  r0, 0  (the invariant re-assert)
				const uint32 stub_w1 = site_expected;  // lwz r1, 0x10c(r3)  (displaced word)
				const uint32 stub_w2 = 0x48000000u |
					(((site_offset + 4) - (r0_stub_offset + 8)) & 0x03FFFFFCu);
				                                       // b 0x5046e1a4 (rejoin past the site)
				const uint32 site_new = 0x48000000u |
					((r0_stub_offset - site_offset) & 0x03FFFFFCu);  // b 0x50429da0
				fprintf(stderr, "[NW-DR-R0] ARMED (newworld default; opt-out "
				        "NS_NW_DR_R0_INVARIANT=0): DR r0==0 "
				        "invariant re-assert at switch-in resume 0x5046e1a0\n");
				fprintf(stderr, "[NW-DR-R0] rewrite stub ROM+0x%x: 00000000x3 -> "
				        "%08x %08x %08x (li r0,0; lwz r1,0x10c(r3); b 0x5046e1a4)\n",
				        r0_stub_offset, stub_w0, stub_w1, stub_w2);
				fprintf(stderr, "[NW-DR-R0] rewrite site ROM+0x%x: %08x -> %08x "
				        "(b 0x50429da0)\n", site_offset, ntohl(*site_p), site_new);
				r0sp[0] = htonl(stub_w0);
				r0sp[1] = htonl(stub_w1);
				r0sp[2] = htonl(stub_w2);
				*site_p = htonl(site_new);
			}
		}

		fprintf(stderr, "[NW-TRAMP] register-fixup trampoline at ROM+0x%x "
		        "(%u insns), table[0] → trampoline → cold-start\n",
		        tramp_offset, (unsigned)(b_idx + 1));
		fprintf(stderr, "[NW-TRAMP] fixup: r31=0x68fff000 r30=0x50460000 "
		        "r29=0x50480000 guest[4]=0x5000002a guest[0]=0x00100000 "
		        "user-msr=%s mm-pool=%s mm-switch=%s\n",
		        user_msr ? "ON (NS_M6A_USER_MSR)" : "off",
		        mm_pool ? "ON (default; ECB+0xE0/E4=0x68ff5800 E8=0xF0000000)"
		                : "OFF (NS_NW_MM_POOL=0 opt-out)",
		        mm_switch ? "ON (default; [KDP+0x660]|=0x00200000; "
		                    "MRU populated by NK resolve)"
		                  : "OFF (NS_NW_MM_SWITCH=0 opt-out)");
		{
			fprintf(stderr, "[NW-TRAMP] W2 vector stop stubs (bra.s *): "
			        "illegal[0x10]=0x50429c00 aline[0x28]=0x50429c10 "
			        "fline[0x2c]=0x50429c20; [KDP+0xfd0]=0x68ff4f00 ('Hnfo') "
			        "re-asserted guest-side; [KDP+0x67c] left for NK cold-init (NK sets=0x68fff070)\n");
		}
	};
	// NS_M18 S2b T5 — loader-gate the forge (★rev-2 P-3 pinned interface).
	//
	// PREDICATE = TrampolineLoaderGateEnabled() (the GATE), *not* TrampolineLoaderRan().
	// Call-order trace: PatchROM() (and this PatchROM_NW_trampoline() call) runs at
	// ROM-patch time inside InitAll() (main.cpp:161), which is BEFORE init_emul_ppc()
	// (kpx_cpu/sheepshaver_glue.cpp:2878) where TrampolineLoaderRun() is invoked
	// (glue:2917). So at THIS point TrampolineLoaderRan() is *always* false — using it
	// here would never bypass the forge even with the gate on. The gate decision
	// (NS_M18_TRAMPOLINE ∧ MachineProfileIsNewWorld() ∧ exact admitted ROM identity) IS known at
	// patch time (the ROM is already decoded; the checksum word is readable), and a
	// gate-ON boot guarantees the real loader will run in init_emul_ppc() and OWN the
	// entry-vector synthesis the forge fakes here. So the gate is the patch-time-correct
	// equivalent of "the loader ran".
	//
	// ★ S3-T4 REBASE POINT (P-3 ADDITIVE-CLAUSE, MANDATORY shape): this is the
	// `if (!PREDICATE) { ...forge... }` pinned interface. S3-impl T4 RETIRES the forge by
	// extending the guard to a ONE-LINE ADDITIVE clause —
	//     if (!TrampolineLoaderGateEnabled() && !NkSupervisorEnabled()) { ...forge... }
	// — NOT a rewrite. Do NOT retire/delete the forge here (Stop-rule #1: S2b GATES, S3
	// RETIRES). Default-OFF: TrampolineLoaderGateEnabled()==false ⇒ the forge runs
	// byte-identically to today.
	//
	// ★ S3-impl T4 RETIREMENT (P-3 additive clause, applied): the second
	// `&& !NkSupervisorEnabled()` clause skips the forge ALSO when the NK supervisor
	// gate is on, so the real NanoKernel owns entry-vector synthesis when IT runs the
	// real install. Either gate ON ⇒ forge skipped. Default-OFF (both gates off) ⇒
	// the predicate is true ⇒ the forge runs byte-identically to today.
	if (!sealed_cutover_applied && !TrampolineLoaderGateEnabled() && !NkSupervisorEnabled()) {
		PatchROM_NW_trampoline();
	} else {
		fprintf(stderr, "[S2B-FORGE-BYPASS] NS_M18_TRAMPOLINE gate=%d / "
		        "NS_M18_NK_SUPERVISOR gate=%d (admitted ROM, NewWorld) — skipping "
		        "PatchROM_NW_trampoline; the real Trampoline / NanoKernel owns "
		        "entry-vector synthesis\n",
		        (int)TrampolineLoaderGateEnabled(), (int)NkSupervisorEnabled());
	}

	// NS_DUMP_ROM: dump decompressed ROM image for offline disassembly.
	// Lives here (PatchROM) not in patch_68k() so it fires even when patch_68k fails on parcels.
	//
	// LIMITATION: writes ROM_SIZE (4MB) bytes — the file content only.  The extra 1MB
	// patch/mirror area (ROM_AREA_SIZE - ROM_SIZE = 0x100000, offsets 0x400000–0x4fffff)
	// is NOT included.  Addresses like the trampoline (ROM+0x429b40) and the DR emulator
	// mirror (ROM+0x46e964) live in that region and will not appear in the dump file.
	// To disassemble those, read from the live process (ROMBaseHost + offset) in lldb after
	// the emulator has started and PatchROM has run.
#if NS_ENABLE_DIAGNOSTICS
	{
		const char *dump_path = getenv("NS_DUMP_ROM");
		if (dump_path && *dump_path) {
			FILE *f = fopen(dump_path, "wb");
			if (f) {
				// NS_DUMP_ROM_FULL=1: dump the whole ROM_AREA (incl. the patch/mirror
				// 0x400000-0x4fffff where the DR-emulator + slot-dispatch live) for
				// offline disasm. Default (unset): ROM_SIZE only (historical behavior).
				const bool full = getenv("NS_DUMP_ROM_FULL") && getenv("NS_DUMP_ROM_FULL")[0] != '0';
				const size_t n = full ? (size_t)ROM_AREA_SIZE : (size_t)ROM_SIZE;
				fwrite(ROMBaseHost, 1, n, f);
				fclose(f);
				fprintf(stderr, "[ROM-DUMP] wrote %u bytes (%s) to %s\n",
				        (unsigned)n, full ? "ROM_AREA_SIZE, incl mirror 0x400000-0x4fffff"
				                          : "ROM_SIZE 4MB, mirror NOT included", dump_path);
			} else {
				fprintf(stderr, "[ROM-DUMP] failed to open %s for writing: %s\n", dump_path, strerror(errno));
			}
		}
	}
#endif

	/* Delay the positive verdict until all of PatchROM() has succeeded.  The
	 * byte comparison itself remains at the exact modeled-mutator boundary;
	 * a later, unmodeled compatibility failure must never leave a PASS marker. */
	if (parity_requested) {
		g_rom_compat_parity_status = ROM_COMPAT_PARITY_MATCHED;
		fprintf(stderr,
		        "[ROM-COMPAT-PARITY] PASS: production/private byte+runtime parity "
		        "bytes=%u mismatches=0 writes=%lu publications=9\n",
		        (unsigned)ROM_AREA_SIZE, (unsigned long)parity_write_count);
	}

	return true;
}


/*
 *  Nanokernel boot routine patches
 */

static bool patch_nanokernel_boot(void)
{
	uint32 *lp;
	uint32 base, loc;

	// ROM boot structure patches
	lp = (uint32 *)(ROMBaseHost + 0x30d000);
	lp[0x9c >> 2] = htonl(KernelDataAddr);			// LA_InfoRecord
	lp[0xa0 >> 2] = htonl(KernelDataAddr);			// LA_KernelData
	lp[0xa4 >> 2] = htonl(KernelDataAddr + 0x1000);	// LA_EmulatorData
	lp[0xa8 >> 2] = htonl(ROMBase + 0x480000);		// LA_DispatchTable
	lp[0xac >> 2] = htonl(ROMBase + 0x460000);		// LA_EmulatorCode
	lp[0x360 >> 2] = htonl(0);						// Physical RAM base (? on NewWorld ROM, this contains -1)
	lp[0xfd8 >> 2] = htonl(ROMBase + ns_m18_reset_off());	// 68k reset vector (S2b.1: 0x2a cold / 0xb4 warm)

	// Skip SR/BAT/SDR init
	loc = 0x310000;
	if (ROMType == ROMTYPE_GAZELLE || ROMType == ROMTYPE_GOSSAMER || ROMType == ROMTYPE_NEWWORLD) {
		lp = (uint32 *)(ROMBaseHost + loc);
		*lp++ = htonl(POWERPC_NOP);
		*lp = htonl(0x38000000);
	}
	static const uint8 sr_init_dat[] = {0x35, 0x4a, 0xff, 0xfc, 0x7d, 0x86, 0x50, 0x2e};
	if ((base = find_rom_data(0x3101b0, 0x3105b0, sr_init_dat, sizeof(sr_init_dat))) == 0) return false;
	D(bug("sr_init %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + loc + 8);
	*lp = htonl(0x48000000 | ((base - loc - 8) & 0x3fffffc));	// b		ROMBase+0x3101b0
	lp = (uint32 *)(ROMBaseHost + base);
	*lp++ = htonl(0x80200000 + XLM_KERNEL_DATA);		// lwz	r1,(pointer to Kernel Data)
	if (MachineProfileIsNewWorld()) {
		// NW parcels: seed r13/r14/r15 with REAL kernel memory layout so Init.s computes
		// valid KernelMemoryBase/End. Without this, r13=0xDEAD0000 propagates to KDP+0x638
		// and the free-list priming loop walks garbage addresses forever.
		//
		// Layout (matches Init.s expectations — HTAB at top, KDP below):
		//   [kmem_base..kmem_base+pgdesc_size) — page descriptor free list (grows upward)
		//   [sub_kdp_base..shmem_base)         — sub-KDP pool (32KB)
		//   [shmem_base..kdp+0x2000)           — KDP/shmem (8KB+)
		//   [htab_base..htab_end)              — HTAB (64KB, at KDP+0x2000)
		//
		// Init.s flow: HTAB_base = r13+r15-r14, KDP = (HTAB&~0xFFFF)-0x2000
		const uint32 kdp = KernelDataAddr;
		const uint32 sub_kdp_size = 0x8000;
		const uint32 shmem_base = kdp & ~0x3FFF;
		const uint32 sub_kdp_base = shmem_base - sub_kdp_size;
		const uint32 htab_size = 0x10000;
		const uint32 htab_base = kdp + 0x2000;
		const uint32 ram_size_bytes = RAMSize;
		const uint32 page_count = ram_size_bytes / 4096;
		const uint32 pgdesc_size = (page_count * 4 + 0xFFF) & ~0xFFF;
		const uint32 kmem_base = (sub_kdp_base - pgdesc_size) & ~0xFFFF;
		const uint32 kmem_end  = htab_base + htab_size;
		const uint32 kmem_total = kmem_end - kmem_base;
		// r13 = KernelMemoryBase
		*lp++ = htonl(0x3da00000 | (kmem_base >> 16));        // lis r13,kmem_base_hi
		// r14 = HTAB size (Init.s: HTAB_base = r13+r15-r14; also SDR1 HTABMASK)
		*lp++ = htonl(0x3dc00000 | (htab_size >> 16));        // lis r14,htab_size_hi
		// r15 = total kernel memory size (Init.s: KernelMemoryEnd = r13+r15)
		*lp = htonl(0x3de00000 | (kmem_total >> 16));         // lis r15,kmem_total_hi
	} else {
		*lp++ = htonl(0x3da0dead);		// lis	r13,0xdead	(start of kernel memory)
		*lp++ = htonl(0x3dc00010);		// lis	r14,0x0010	(size of page table)
		*lp = htonl(0x3de00010);		// lis	r15,0x0010	(size of kernel memory)
	}

	// Don't read PVR
	static const uint8 pvr_read_dat[] = {0x7d, 0x9f, 0x42, 0xa6};
	if ((base = find_rom_data(0x3103b0, 0x3108b0, pvr_read_dat, sizeof(pvr_read_dat))) == 0) return false;
	D(bug("pvr_read %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);
	*lp = htonl(0x81800000 + XLM_PVR);	// lwz	r12,(theoretical PVR)

	// Set CPU specific data (even if ROM doesn't have support for that CPU).
	//
	// PARCELS layout (2001+ G4-aware ROMs, e.g. 9.0.1/9.2.x): the inline CPU-detect was
	// restructured, so lp[6] is no longer `cmpwi r12,1` (it's a BAT/SPR-clear init). On those ROMs
	// this per-CPU-data injection is UNNECESSARY: mfpvr already returns our faked PVR (default
	// 0x000c0000 = 7400; ppc-execute.cpp SPR_PVR), and the ROM's OWN CPU-detect chain (e.g. 0x310a1c
	// on 9.0.1: cmpwi r12,1/3/4/.../0xc/0xd -> common handler) has a native 7400 (0xc) entry that
	// selects the right per-CPU data itself. So SKIP the injection and derive `loc` (the per-CPU
	// handler, used by the SPRG3/MQ/MSR/DEC neutralizations below) from the ROM's own detect chain.
	// Gated on g_rom_904_lenient (set only for the 9.0.4 cksum or NS_ROM_LENIENT), and lp[6] only
	// ever differs on parcels — so the 1.1 LZSS path (lp[6] == 0x2c0c0001) is byte-identical.
	if (ntohl(lp[6]) != 0x2c0c0001) {
		if (!g_rom_904_lenient) return false;
		static const uint8 cpudet_dat[] = {0x2c, 0x0c, 0x00, 0x01};	// cmpwi r12,1 (chain head)
		uint32 cd;
		if ((cd = find_rom_data(0x310000, 0x320000, cpudet_dat, sizeof(cpudet_dat))) == 0) return false;
		uint32 beqw = ntohl(*(uint32 *)(ROMBaseHost + cd + 8));		// chain: cmpwi; addi; beq
		loc = (uint32)((cd + 8) + (int32)(int16)(beqw & 0xfffc));	// follow beq -> common handler
		fprintf(stderr, "[ROMPATCH] parcels: per-CPU-data injection SKIPPED (ROM self-handles faked "
		        "PVR=%08x); CPU-detect @%06x, handler loc=%06x\n", PVR, cd, loc);
	} else {
	uint32 ofs = ntohl(lp[7]) & 0xffff;
	D(bug("ofs %08lx\n", ofs));
	lp[8] = htonl((ntohl(lp[8]) & 0xffff) | 0x48000000);	// beq -> b
	loc = (ntohl(lp[8]) & 0xffff) + (uintptr)(lp+8) - (uintptr)ROMBaseHost;
	D(bug("loc %08lx\n", loc));
	lp = (uint32 *)(ROMBaseHost + ofs + 0x310000);
	switch (PVR >> 16) {
		case 1:		// 601
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x8000);		// Data cache size
			lp[2] = htonl(0x8000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00010040);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00400020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00200020);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00080008);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x01000002);	// TLB total size/TLB assoc
			break;
		case 3:		// 603
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x2000);		// Data cache size
			lp[2] = htonl(0x2000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00000020);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00200020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00200020);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00020002);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x00400002);	// TLB total size/TLB assoc
			break;
		case 4:		// 604
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x4000);		// Data cache size
			lp[2] = htonl(0x4000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00000020);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00200020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00200020);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00040004);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x00800002);	// TLB total size/TLB assoc
			break;
//		case 5:		// 740?
		case 6:		// 603e
		case 7:		// 603ev
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x4000);		// Data cache size
			lp[2] = htonl(0x4000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00000020);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00200020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00200020);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00040004);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x00400002);	// TLB total size/TLB assoc
			break;
		case 8:		// 750, 750FX
		case 0x7000:
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x8000);		// Data cache size
			lp[2] = htonl(0x8000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00000020);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00200020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00200020);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00080008);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x00800002);	// TLB total size/TLB assoc
			break;
		case 9:		// 604e
		case 10:	// 604ev5
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x8000);		// Data cache size
			lp[2] = htonl(0x8000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00000020);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00200020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00200020);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00040004);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x00800002);	// TLB total size/TLB assoc
			break;
//		case 11:	// X704?
		case 12:	// 7400, 7410, 7450, 7455, 7457
		case 0x800c:
		case 0x8000:
		case 0x8001:
		case 0x8002:
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x8000);		// Data cache size
			lp[2] = htonl(0x8000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00000020);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00200020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00200020);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00080008);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x00800002);	// TLB total size/TLB assoc
			break;
		case 13:	// ???
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x8000);		// Data cache size
			lp[2] = htonl(0x8000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00000020);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00200020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00200020);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00080008);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x01000004);	// TLB total size/TLB assoc
			break;
//		case 50:	// 821
//		case 80:	// 860
		case 96:	// ???
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x8000);		// Data cache size
			lp[2] = htonl(0x8000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00010020);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00200020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00200020);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00080008);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x00800004);	// TLB total size/TLB assoc
			break;
		case 0x39:	// 970
			lp[0] = htonl(0x1000);		// Page size
			lp[1] = htonl(0x8000);		// Data cache size
			lp[2] = htonl(0x10000);		// Inst cache size
			lp[3] = htonl(0x00200020);	// Coherency block size/Reservation granule size
			lp[4] = htonl(0x00010020);	// Unified caches/Inst cache line size
			lp[5] = htonl(0x00200020);	// Data cache line size/Data cache block size touch
			lp[6] = htonl(0x00800080);	// Inst cache block size/Data cache block size
			lp[7] = htonl(0x00020002);	// Inst cache assoc/Data cache assoc
			lp[8] = htonl(0x02000004);	// TLB total size/TLB assoc
			break;
		default:
			printf("WARNING: Unknown CPU type\n");
			break;
	}
	}

	// Don't set SPRG3, don't test MQ
	static const uint8 sprg3_mq_dat[] = {0x7d, 0x13, 0x43, 0xa6, 0x3d, 0x00, 0x00, 0x04, 0x7d, 0x00, 0x03, 0xa6, 0x39, 0x00, 0x00, 0x00, 0x7d, 0x00, 0x02, 0xa6};
	if ((base = find_rom_data(loc + 0x20, loc + 0x60, sprg3_mq_dat, sizeof(sprg3_mq_dat))) == 0) return false;
	D(bug("sprg3/mq %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);
	lp[0] = htonl(POWERPC_NOP);
	lp[2] = htonl(POWERPC_NOP);
	lp[4] = htonl(POWERPC_NOP);

	// Don't read MSR
	static const uint8 msr_dat[] = {0x7d, 0xc0, 0x00, 0xa6};
	if ((base = find_rom_data(loc + 0x40, loc + 0x80, msr_dat, sizeof(msr_dat))) == 0) return false;
	D(bug("msr %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);
	*lp = htonl(0x39c00000);		// li	r14,0

	// Don't write to DEC
	lp = (uint32 *)(ROMBaseHost + loc + 0x70);
	*lp++ = htonl(POWERPC_NOP);
	loc = (ntohl(lp[0]) & 0xffff) + (uintptr)lp - (uintptr)ROMBaseHost;
	D(bug("loc %08lx\n", loc));

	// Don't set SPRG3
	static const uint8 sprg3_dat[] = {0x39, 0x21, 0x03, 0x60, 0x7d, 0x33, 0x43, 0xa6, 0x39, 0x01, 0x04, 0x20};
	if ((base = find_rom_data(0x310000, 0x314000, sprg3_dat, sizeof(sprg3_dat))) == 0) return false;
	D(bug("sprg3 %08lx\n", base + 4));
	lp = (uint32 *)(ROMBaseHost + base + 4);
	*lp = htonl(POWERPC_NOP);

	// Don't read PVR
	static const uint8 pvr_read2_dat[] = {0x7e, 0xff, 0x42, 0xa6, 0x56, 0xf7, 0x84, 0x3e};
	if ((base = find_rom_data(0x310000, 0x320000, pvr_read2_dat, sizeof(pvr_read2_dat))) == 0) return false;
	D(bug("pvr_read2 %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);
	*lp = htonl(0x82e00000 + XLM_PVR);		// lwz	r23,(theoretical PVR)
	if ((base = find_rom_data(base + 4, 0x320000, pvr_read2_dat, sizeof(pvr_read2_dat))) != 0) {
		D(bug("pvr_read2 %08lx\n", base));
		lp = (uint32 *)(ROMBaseHost + base);
		*lp = htonl(0x82e00000 + XLM_PVR);	// lwz	r23,(theoretical PVR)
	}
	static const uint8 pvr_read3_dat[] = {0x7e, 0x5f, 0x42, 0xa6, 0x56, 0x52, 0x84, 0x3e};
	if ((base = find_rom_data(0x310000, 0x320000, pvr_read3_dat, sizeof(pvr_read3_dat))) != 0) {
		D(bug("pvr_read3 %08lx\n", base));
		lp = (uint32 *)(ROMBaseHost + base);
		*lp = htonl(0x82400000 + XLM_PVR);	// lwz	r18,(theoretical PVR)
	}
	static const uint8 pvr_read4_dat[] = {0x7d, 0x3f, 0x42, 0xa6, 0x55, 0x29, 0x84, 0x3e};
	if ((base = find_rom_data(0x310000, 0x320000, pvr_read4_dat, sizeof(pvr_read4_dat))) != 0) {
		D(bug("pvr_read4 %08lx\n", base));
		lp = (uint32 *)(ROMBaseHost + base);
		*lp = htonl(0x81200000 + XLM_PVR);	// lzw  r9,(theoritical PVR)
	}

	// Don't read SDR1 — replace mfspr with a sentinel.
	// PARCELS: skip — the trampoline pre-maps a real HTAB and initialises SDR1, so the
	// nanokernel's own mfspr SDR1 + zeroing loop should execute against real memory.
	static const uint8 sdr1_read_dat[] = {0x7d, 0x19, 0x02, 0xa6, 0x55, 0x16, 0x81, 0xde};
	if ((base = find_rom_data(0x310000, 0x320000, sdr1_read_dat, sizeof(sdr1_read_dat))) == 0) return false;
	if (g_rom_904_lenient) {
		fprintf(stderr, "[ROMPATCH] parcels: sdr1_read SKIP — real mfspr SDR1 will execute\n");
	} else {
		D(bug("sdr1_read %08lx\n", base));
		lp = (uint32 *)(ROMBaseHost + base);
		*lp++ = htonl(0x3d00dead);		// lis	r8,0xdead		(pointer to page table)
		*lp++ = htonl(0x3ec0001f);		// lis	r22,0x001f	(size of page table)
		*lp = htonl(POWERPC_NOP);
	}

	// Don't clear page table, don't invalidate TLB
	// PARCELS: skip — let the real zeroing loop write to the mapped HTAB.
	static const uint8 pgtb_clear_dat[] = {0x36, 0xd6, 0xff, 0xfc, 0x7e, 0xe8, 0xb1, 0x2e, 0x41, 0x81, 0xff, 0xf8};
	if ((base = find_rom_data(0x310000, 0x320000, pgtb_clear_dat, sizeof(pgtb_clear_dat))) == 0) return false;
	if (g_rom_904_lenient) {
		fprintf(stderr, "[ROMPATCH] parcels: pgtb_clear SKIP — real zeroing loop will execute\n");
	} else {
		D(bug("pgtb_clear %08lx\n", base + 4));
		lp = (uint32 *)(ROMBaseHost + base + 4);
		*lp = htonl(POWERPC_NOP);
		D(bug("tblie %08lx\n", base + 12));
		lp = (uint32 *)(ROMBaseHost + base + 12);
		*lp = htonl(POWERPC_NOP);
	}

	// Don't create RAM descriptor table — NOPs `stwu r31,4(r29)` at ~0x503121D4 (decompressed).
	// This instruction is the page-descriptor store in the free-list priming loop.
	// OldWorld: NOP is correct (flat addressing, no MMU page tables needed).
	// NewWorld (NS_NW_TRAMPOLINE): must NOT be NOPped — the nanokernel's Reset.s bank scan
	// needs this stwu to populate the page descriptor array. Without it, r22=0xFFFFFFFC
	// (no pages found) and the mapping loop runs ~524K iterations doing nothing useful.
	// Byte pattern: {stwu r31,4(r29), addi r31,r31,0x1000, b -0x24}
	static const uint8 desc_create_dat[] = {0x97, 0xfd, 0x00, 0x04, 0x3b, 0xff, 0x10, 0x00, 0x4b, 0xff, 0xff, 0xdc};
	if ((base = find_rom_data(0x310000, 0x320000, desc_create_dat, sizeof(desc_create_dat))) == 0) return false;
	if (g_rom_904_lenient) {
		fprintf(stderr, "[ROMPATCH] parcels: desc_create SKIP — real stwu will build page descriptor free list\n");
	} else {
		D(bug("desc_create %08lx\n", base))
		lp = (uint32 *)(ROMBaseHost + base);
		*lp = htonl(POWERPC_NOP);
	}

	// SPIKE: SegMap/PMDT stub — populate KDP SegMap pointers + PMDT data right before
	// CreateAreasFromPageMap runs, bypassing the unknown KDP+0x80 corruption during
	// page-init. PPC stub at ROM+0x30d600 writes minimal valid data and calls through.
	// Hypothesis test: if boot advances past CreateAreasFromPageMap, the SegMap data
	// theory is confirmed and a full implementation (IRP/KDP/EDP/ROM entries) follows.
	if (g_rom_904_lenient && MachineProfileIsNewWorld()) {
		const uint32 stub_rom_offset = 0x30d600;
		uint32 *stub = (uint32 *)(ROMBaseHost + stub_rom_offset);
		int n = 0;

		stub[n++] = htonl(0x7C0802A6);  // mflr r0
		stub[n++] = htonl(0x90010910);  // stw r0, 0x910(r1)  — save LR in KDP scratch

		// PMDT[0] at KDP+0x920: RAM 256MB {page=0, count=0xFFFF, flags=0x2 (RW)}
		stub[n++] = htonl(0x3D000000);  // lis r8, 0
		stub[n++] = htonl(0x6108FFFF);  // ori r8, r8, 0xFFFF  → r8 = 0x0000FFFF
		stub[n++] = htonl(0x91010920);  // stw r8, 0x920(r1)   — PMDT[0].page_count
		stub[n++] = htonl(0x39200002);  // li r9, 2
		stub[n++] = htonl(0x91210924);  // stw r9, 0x924(r1)   — PMDT[0].flags (type=0 normal)

		// PMDT[1] at KDP+0x928: sentinel {page=0, count=0xFFFF, flags=0x200}
		stub[n++] = htonl(0x91010928);  // stw r8, 0x928(r1)   — PMDT[1].page_count
		stub[n++] = htonl(0x39200200);  // li r9, 0x200
		stub[n++] = htonl(0x9121092C);  // stw r9, 0x92C(r1)   — PMDT[1].flags (sentinel type)

		// Empty sentinel at KDP+0x930 (for segments 1-15)
		stub[n++] = htonl(0x91010930);  // stw r8, 0x930(r1)
		stub[n++] = htonl(0x91210934);  // stw r9, 0x934(r1)

		// SegMap[0] = &PMDT[0] = KDP+0x920
		stub[n++] = htonl(0x39010920);  // addi r8, r1, 0x920
		stub[n++] = htonl(0x91010080);  // stw r8, 0x80(r1)

		// SegMap[1..15] = &empty_sentinel = KDP+0x930
		stub[n++] = htonl(0x39210930);  // addi r9, r1, 0x930
		stub[n++] = htonl(0x91210088);  // stw r9, 0x88(r1)
		stub[n++] = htonl(0x91210090);  // stw r9, 0x90(r1)
		stub[n++] = htonl(0x91210098);  // stw r9, 0x98(r1)
		stub[n++] = htonl(0x912100A0);  // stw r9, 0xA0(r1)
		stub[n++] = htonl(0x912100A8);  // stw r9, 0xA8(r1)
		stub[n++] = htonl(0x912100B0);  // stw r9, 0xB0(r1)
		stub[n++] = htonl(0x912100B8);  // stw r9, 0xB8(r1)
		stub[n++] = htonl(0x912100C0);  // stw r9, 0xC0(r1)
		stub[n++] = htonl(0x912100C8);  // stw r9, 0xC8(r1)
		stub[n++] = htonl(0x912100D0);  // stw r9, 0xD0(r1)
		stub[n++] = htonl(0x912100D8);  // stw r9, 0xD8(r1)
		stub[n++] = htonl(0x912100E0);  // stw r9, 0xE0(r1)
		stub[n++] = htonl(0x912100E8);  // stw r9, 0xE8(r1)
		stub[n++] = htonl(0x912100F0);  // stw r9, 0xF0(r1)
		stub[n++] = htonl(0x912100F8);  // stw r9, 0xF8(r1)

		// bl CreateAreasFromPageMap (0x5031f3b8)
		// stub bl is at 0x30d600 + n*4 = 0x30d678, disp = 0x31f3b8 - 0x30d678 = 0x11D40
		stub[n++] = htonl(0x48011D41);  // bl 0x5031f3b8

		stub[n++] = htonl(0x80010910);  // lwz r0, 0x910(r1)  — restore LR
		stub[n++] = htonl(0x7C0803A6);  // mtlr r0
		stub[n++] = htonl(0x4E800020);  // blr

		fprintf(stderr, "[ROMPATCH] SPIKE: SegMap/PMDT stub at ROM+%06x (%d insns)\n",
		        stub_rom_offset, n);

		// Redirect both bl CreateAreasFromPageMap call sites to our stub.
		// Site 1 (non-cr5 cold boot path): 0x3124e4, bytes 4800ced5
		static const uint8 bl_cafpm_1[] = {0x48, 0x00, 0xce, 0xd5};
		if ((base = find_rom_data_in_window(0x3124c0, 0x312500, bl_cafpm_1, sizeof(bl_cafpm_1))) != 0) {
			lp = (uint32 *)(ROMBaseHost + base);
			*lp = htonl(0x4BFFB11D);  // bl 0x5030d600 (disp = 0x30d600 - 0x3124e4 = -0x4EE4)
			fprintf(stderr, "[ROMPATCH] SPIKE: redirected bl at %06x → stub\n", base);
		}
		// Site 2 (cr5 path): 0x312568, bytes 4800ce51
		static const uint8 bl_cafpm_2[] = {0x48, 0x00, 0xce, 0x51};
		if ((base = find_rom_data_in_window(0x312540, 0x312580, bl_cafpm_2, sizeof(bl_cafpm_2))) != 0) {
			lp = (uint32 *)(ROMBaseHost + base);
			*lp = htonl(0x4BFFB099);  // bl 0x5030d600 (disp = 0x30d600 - 0x312568 = -0x4F68)
			fprintf(stderr, "[ROMPATCH] SPIKE: redirected bl at %06x → stub\n", base);
		}

		// Page-descriptor build-loop cap (KDP+0x6b4).
		//
		// The page-descriptor build loop at ROM 0x503123f4-0x312420 walks a
		// stride-8 SegMap pointer array at KDP+0x78 and stores a PMDT descriptor
		// through each pointer. Its trip count is set by a clamp at 0x503123a8:
		//
		//   r22 = r29 - r21                 ; natural span (kernel mem range)
		//   cap = [KDP+0x6b4] << 2          ; 0x3123ac lwz r8,0x6b4(r1); 0x3123b0 slwi
		//   if (r22 >= cap) r22 = cap - 4   ; 0x3123c4 blt / 0x3c8 addi r22,r8,-4
		//   r22 >>= 2                       ; loop ~ (r22 >> 16) trips
		//
		// KDP+0x6b4 is left 0 by our (skipped/faked) cold-init, so cap=0 → the
		// clamp forces r22 = -4 = 0xFFFFFFFC → ~16382 trips. The SegMap array is
		// seeded with valid pointers only for its first entries; beyond them lie
		// zeros and 0xFFFFFFFF poison (observed at KDP+0x340). The walk runs off
		// the end and stores through r8=0xFFFFFFFF at 0x5031240c → SIGSEGV.
		// Pre-M0 Path A "passed" this only because the paravirtual profile's
		// `ignoresegv` silently skipped the faulting stores; the NewWorld profile
		// aborts loudly (DEPRECATED-SCAFFOLDING-INVENTORY.md). Seeding KDP+0x6b4 at
		// init_emul_ppc time fails (cold-init zeroes the KDP afterward), so we force
		// the cap into the cap-read instruction itself: replace `lwz r8,0x6b4(r1)`
		// (0x3123ac) with `lis r8, ceil(page_count/0x10000)`, i.e. the physical page
		// count rounded up to 64K-page granularity (== page_count exactly for RAM
		// that is a 256MB multiple). The clamp then bounds the loop to a couple of
		// trips, well within the valid SegMap region, and the post-loop
		// KDP+0x6a8/0x6ac accounting lets `ble 0x3124e4` proceed to the SegMap/PMDT
		// stub + CreateAreasFromPageMap.
		// Anchor: subf r22,r21,r29 / lwz r8,0x6b4(r1) / slwi r8,r8,2 (unique).
		{
			static const uint8 pdcap_dat[] = {
				0x7e, 0xd5, 0xe8, 0x50,   // subf  r22, r21, r29
				0x81, 0x01, 0x06, 0xb4,   // lwz   r8, 0x6b4(r1)   <- patch this word
				0x55, 0x08, 0x10, 0x3a }; // slwi  r8, r8, 2
			if ((base = find_rom_data(0x312000, 0x313000, pdcap_dat, sizeof(pdcap_dat))) != 0) {
				const uint32 page_count = RAMSize / 4096;
				const uint32 cap_hi = (page_count + 0xFFFF) >> 16;  // 64K-page units, rounded up
				lp = (uint32 *)(ROMBaseHost + base + 4);            // the lwz r8,0x6b4(r1)
				*lp = htonl(0x3D000000 | (cap_hi & 0xFFFF));        // lis r8, cap_hi
				fprintf(stderr, "[ROMPATCH] parcels: page-descriptor loop cap forced — "
				        "lwz r8,0x6b4(r1)@%06x → lis r8,%u (cap=%u pages for %u MB RAM); "
				        "un-masks the 0x503123fc ceiling\n",
				        base + 4, cap_hi, cap_hi << 16, (unsigned)(RAMSize >> 20));
			} else {
				fprintf(stderr, "[ROMPATCH] parcels: page-descriptor loop cap anchor NOT FOUND "
				        "(0x503123fc ceiling will fault)\n");
			}
		}
	}

	// Don't load SRs and BATs.
	// PARCELS: the SR/BAT-load routine was restructured (its 1.1 signature `7c0004ac 839d0000
	// 938105e8` is absent even whole-image). But the ops it performs — `mtsrin` (segment-register
	// load) + `mt{i,d}bat{l,u}` (BAT setup) — are DROPPED no-ops on the aarch64 JIT (ppc-jit.cpp
	// supervisor stub), and its only real-RAM effect is saving the (ignored) BAT values into
	// KernelData (0x300-0x324). Under flat virtual=physical addressing there are no live SRs/BATs to
	// corrupt, so letting the routine RUN is harmless — we SKIP the neutralization on parcels instead
	// of re-RE'ing the routine+caller (the 1.1 `sr_load_caller` byte-pattern false-matches a
	// page-table loop on parcels, so it can't be trusted here anyway). ⚠ PATCH-ADVANCING BUT
	// RUNTIME-UNVALIDATED: confirm at boot that the nanokernel doesn't depend on the KernelData BAT
	// fields. Gated on g_rom_904_lenient; the 1.1 LZSS path runs the else branch byte-identically.
	static const uint8 sr_load[] = {0x7c, 0x00, 0x04, 0xac, 0x83, 0x9d, 0x00, 0x00, 0x93, 0x81, 0x05, 0xe8};
	if ((loc = find_rom_data(0x310000, 0x320000, sr_load, sizeof(sr_load))) == 0) {
		if (!g_rom_904_lenient) return false;
		fprintf(stderr, "[ROMPATCH] parcels: sr_load (SR/BAT-load) absent — SKIP neutralization "
		        "(SR/BAT are JIT no-ops; RUNTIME-UNVALIDATED)\n");
	} else {
		static const uint8 sr_load_caller[] = {0x3e, 0xd6, 0xff, 0xff, 0x41, 0x81, 0xff, 0xdc, 0xb2, 0xc8, 0x00, 0x02};
		if ((base = find_rom_data(0x310000, 0x320000, sr_load_caller, sizeof(sr_load_caller))) == 0) return false;
		if ((base = find_rom_powerpc_branch(base + 12, 0x320000, loc)) == 0) return false;
		D(bug("sr_load %08lx, called from %08lx\n", loc, base));
		lp = (uint32 *)(ROMBaseHost + base);
		*lp = htonl(POWERPC_NOP);
	}

	// Don't mess with SRs
	static const uint8 sr_load2_dat[] = {0x83, 0xa1, 0x05, 0xe8, 0x57, 0x7c, 0x3e, 0x78, 0x7f, 0xbd, 0xe0, 0x2e};
	if ((base = find_rom_data(0x310000, 0x320000, sr_load2_dat, sizeof(sr_load2_dat))) == 0) return false;
	D(bug("sr_load2 %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);
	*lp = htonl(POWERPC_BLR);

	// Don't check performance monitor
	static const uint8 pm_check_dat[] = {0x7e, 0x58, 0xeb, 0xa6, 0x7e, 0x53, 0x90, 0xf8, 0x7e, 0x78, 0xea, 0xa6};
	if ((base = find_rom_data(0x310000, 0x320000, pm_check_dat, sizeof(pm_check_dat))) == 0) return false;
	D(bug("pm_check %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);
	
	static const int spr_check_list[] = {
		952 /* mmcr0 */, 953 /* pmc1 */, 954 /* pmc2 */, 955 /* sia */,
		956 /* mmcr1 */, 957 /* pmc3 */, 958 /* pmc4 */, 959 /* sda */
	};

	for (int i = 0; i < sizeof(spr_check_list)/sizeof(spr_check_list[0]); i++) {
		int spr = spr_check_list[i];
		uint32 mtspr = 0x7e4003a6 | ((spr & 0x1f) << 16) | ((spr & 0x3e0) << 6);
		uint32 mfspr = 0x7e6002a6 | ((spr & 0x1f) << 16) | ((spr & 0x3e0) << 6);
		for (int ofs = 0; ofs < 64; ofs++) {
			if (ntohl(lp[ofs]) == mtspr) {
				if (ntohl(lp[ofs + 2]) != mfspr)
					return false;
				D(bug("  SPR%d %08lx\n", spr, base + 4*ofs));
				lp[ofs] = htonl(POWERPC_NOP);
				lp[ofs + 2] = htonl(POWERPC_NOP);
			}
		}
	}

	// Jump to 68k emulator.
	// 1.1: mtsprg2;mtsrr0;mtsrr1 pattern → find caller → redirect to SheepShaver's emulator.
	// Parcels: that pattern is absent. Instead, find the rfi block at 0x3126cc (lwz r4,0x648(r1);
	// lwz r8,0x5a4(r1); lwz r9,-0x964(r1); addi r8,r8,0x26e8; mtsrr0; mtsrr1; rfi) and replace
	// just the 3-instruction tail (mtsrr0;mtsrr1;rfi → mtctr r8;bctr;nop). Keeps the ROM's own
	// register setup; only swaps out the privilege transition for a direct branch.
	static const uint8 jump68k_dat[] = {0x7d, 0x92, 0x43, 0xa6, 0x7d, 0x5a, 0x03, 0xa6, 0x7d, 0x7b, 0x03, 0xa6};
	if ((loc = find_rom_data(0x310000, 0x320000, jump68k_dat, sizeof(jump68k_dat))) == 0) {
		if (g_rom_904_lenient) {
			// Parcels I/O poll patches (needed for both redirect and diagnostic paths):
			// the nanokernel polls VIA/CUDA status registers that don't exist in emulation.
			// M6a Wave 2 (ROM-PATCH-AUDIT: io_poll_beq RETIRE@M6a-Wave2):
			// M6A-DR-HANDOFF-ANALYSIS.md §5.3 — on the newworld fidelity profile the M1
			// SCC model answers Tx-ready polls honestly; NOPping the beq prevents polls
			// from ever reaching the device model, contradicting the machine layer's
			// premise.  Paravirtual profile keeps the NOP patches unchanged.
			// Search always runs (verifies targets); byte-patching gated on !newworld.
			{
				static const uint32 io_poll_beq_offsets[] = {
					0x326504, 0x3266f4, 0x326864, 0x326968, 0x326b60
				};
				int found = 0, patched = 0;
				for (unsigned i = 0; i < sizeof(io_poll_beq_offsets)/sizeof(io_poll_beq_offsets[0]); i++) {
					uint32 *p = (uint32 *)(ROMBaseHost + io_poll_beq_offsets[i]);
					if (ntohl(*p) == 0x4182fff4) {  // beq $-0xC
						found++;
						if (!MachineProfileIsNewWorld()) {
							*p = htonl(0x60000000); // nop
							patched++;
						}
					}
				}
				if (MachineProfileIsNewWorld())
					fprintf(stderr, "[M6a] io_poll_beq ROM patches retired (newworld profile): "
					        "M1 SCC answers polls honestly — %d/5 beq targets confirmed\n", found);
				else
					fprintf(stderr, "[ROMPATCH] parcels: patched %d/5 I/O poll loops (VIA/CUDA ready-wait)\n", patched);
			}

			// Path A: find the parcels rfi block and redirect via mtctr/bctr
			static const uint8 parcels_rfi_dat[] = {
				0x80, 0x81, 0x06, 0x48,  // lwz r4, 0x648(r1)  — dispatch table
				0x81, 0x01, 0x05, 0xa4,  // lwz r8, 0x5a4(r1)  — emul code base
				0x81, 0x21, 0xf6, 0x9c   // lwz r9, -0x964(r1) — UserModeMSR
			};
			uint32 rfi_loc;
			if ((rfi_loc = find_rom_data(0x310000, 0x320000, parcels_rfi_dat, sizeof(parcels_rfi_dat))) != 0) {
				D(bug("parcels jump68k rfi block at %08lx\n", rfi_loc));
				lp = (uint32 *)(ROMBaseHost + rfi_loc + 16);  // skip 4 kept instructions
				*lp++ = htonl(0x7d0903a6);  // mtctr r8  (was mtsrr0 r8)
				*lp++ = htonl(POWERPC_BCTR); // bctr      (was mtsrr1 r9)
				*lp   = htonl(POWERPC_NOP);  // nop       (was rfi)
				fprintf(stderr, "[ROMPATCH] parcels: jump68k REDIRECTED at %08x — "
				        "mtsrr0;mtsrr1;rfi → mtctr;bctr;nop (Path A)\n", rfi_loc);
				return true;
			}

			// Fallback: diagnostic skip (NS_ROM_SKIP_JUMP68K)
			if (getenv("NS_ROM_SKIP_JUMP68K")) {
				fprintf(stderr, "[ROMPATCH] parcels: jump68k NOT patched (DIAGNOSTIC) — boot will wedge "
				        "at the PPC->68k handoff; watching via [ALARM]/[HB]\n");
				return true;
			}
		}
		return false;
	}
	static const uint8 jump68k_caller_dat[] = {0x85, 0x13, 0x00, 0x08, 0x56, 0xbf, 0x50, 0x3e, 0x63, 0xff, 0x0c, 0x00};
	if ((base = find_rom_data(0x310000, 0x320000, jump68k_caller_dat, sizeof(jump68k_caller_dat))) == 0) return false;
	if ((base = find_rom_powerpc_branch(base + 12, 0x320000, loc)) == 0) return false;
	D(bug("jump68k %08lx, called from %08lx\n", loc, base));
	lp = (uint32 *)(ROMBaseHost + base);
	*lp++ = htonl(0x80610634);		// lwz	r3,0x0634(r1)	(pointer to Emulator Data)
	*lp++ = htonl(0x8081119c);		// lwz	r4,0x119c(r1)	(pointer to opcode table)
	*lp++ = htonl(0x80011184);		// lwz	r0,0x1184(r1)	(pointer to emulator init routine)
	*lp++ = htonl(0x7c0903a6);		// mtctr	r0
	*lp = htonl(POWERPC_BCTR);
	return true;
}


/*
 *  68k emulator patches
 */

static bool patch_68k_emul(void)
{
	// Lenient mode (g_rom_904_lenient): pattern misses skip-with-warning instead of aborting.
	uint32 *lp;
	uint32 base, loc;

	// Overwrite twi instructions
	/* #2847 PK-0: newclassic KEEPS the emulator's `twi 31,r31,N` KCall table:
	 * those traps are exactly the seam the host PseudoKernel serves (TBE's
	 * shape). Stock SheepShaver redirects them into its patched NanoKernel. */
	const bool pk_keep_emulator = MachineProfileIsNewClassic();
	static const uint8 twi_dat[] = {0x0f, 0xff, 0x00, 0x00, 0x0f, 0xff, 0x00, 0x01, 0x0f, 0xff, 0x00, 0x02};
	base = pk_keep_emulator ? 0 : find_rom_data(0x36e600, 0x36ea00, twi_dat, sizeof(twi_dat));
	if (pk_keep_emulator)
		fprintf(stderr, "[PK] PatchROM: emulator KCall trap table at 0x36e8c0 KEPT (twi 31,r31,N)\n");
	else if (base == 0 && !g_rom_904_lenient)
		return false;
	if (base) {
	D(bug("twi %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);
	*lp++ = htonl(0x48000000 + 0x36f900 - base);		// b 0x36f900 (Emulator start)
	*lp++ = htonl(0x48000000 + 0x36fa00 - base - 4);	// b 0x36fa00 (Mixed mode)
	*lp++ = htonl(0x48000000 + 0x36fb00 - base - 8);	// b 0x36fb00 (Reset/FC1E opcode)
	*lp++ = htonl(0x48000000 + 0x36fc00 - base - 12);	// FE0A opcode
	*lp++ = htonl(POWERPC_ILLEGAL);						// Interrupt
	*lp++ = htonl(0x48000000 + 0x36fd00 - base - 20);	// FE0F opcode
	*lp++ = htonl(POWERPC_ILLEGAL);
	*lp++ = htonl(POWERPC_ILLEGAL);
	*lp++ = htonl(POWERPC_ILLEGAL);
	*lp++ = htonl(POWERPC_ILLEGAL);
	*lp++ = htonl(POWERPC_ILLEGAL);
	*lp++ = htonl(POWERPC_ILLEGAL);
	*lp++ = htonl(POWERPC_ILLEGAL);
	*lp++ = htonl(POWERPC_ILLEGAL);
	*lp++ = htonl(POWERPC_ILLEGAL);
	*lp = htonl(POWERPC_ILLEGAL);
	} else if (!pk_keep_emulator) fprintf(stderr, "[ROMPATCH] SKIP twi (absent in parcels)\n");

#if EMULATED_PPC
	// Install EMUL_RETURN, EXEC_RETURN, EXEC_NATIVE and EMUL_OP opcodes
	lp = (uint32 *)(ROMBaseHost + 0x380000 + (M68K_EMUL_RETURN << 3));
	*lp++ = htonl(POWERPC_EMUL_OP);
	*lp++ = htonl(0x4bf66e80);							// b	0x366084
	*lp++ = htonl(POWERPC_EMUL_OP | 1);
	*lp++ = htonl(0x4bf66e78);							// b	0x366084
	*lp++ = htonl(POWERPC_EMUL_OP | 2);
	*lp++ = htonl(0x4bf66e70);							// b	0x366084
	for (int i=0; i<OP_MAX; i++) {
		*lp++ = htonl(POWERPC_EMUL_OP | (i + 3));
		*lp++ = htonl(0x4bf66e68 - i*8);				// b	0x366084
	}
#else
	// Install EMUL_RETURN, EXEC_RETURN and EMUL_OP opcodes
	lp = (uint32 *)(ROMBaseHost + 0x380000 + (M68K_EMUL_RETURN << 3));
	*lp++ = htonl(0x80000000 + XLM_EMUL_RETURN_PROC);	// lwz	r0,XLM_EMUL_RETURN_PROC
	*lp++ = htonl(0x4bf705fc);							// b	0x36f800
	*lp++ = htonl(0x80000000 + XLM_EXEC_RETURN_PROC);	// lwz	r0,XLM_EXEC_RETURN_PROC
	*lp++ = htonl(0x4bf705f4);							// b	0x36f800
	*lp++ = htonl(0x00dead00);							// Let SheepShaver crash, since
	*lp++ = htonl(0x00beef00);							// no native opcode is available
	for (int i=0; i<OP_MAX; i++) {
		*lp++ = htonl(0x38a00000 + i);				// li	r5,OP_*
		*lp++ = htonl(0x4bf705ec - i*8);			// b	0x36f808
	}

	// Extra routines for EMUL_RETURN/EXEC_RETURN/EMUL_OP
	lp = (uint32 *)(ROMBaseHost + 0x36f800);
	*lp++ = htonl(0x7c0803a6);						// mtlr	r0
	*lp++ = htonl(0x4e800020);						// blr

	*lp++ = htonl(0x80000000 + XLM_EMUL_OP_PROC);	// lwz	r0,XLM_EMUL_OP_PROC
	*lp++ = htonl(0x7c0803a6);						// mtlr	r0
	*lp = htonl(0x4e800020);						// blr
#endif

	/* #2847 PK-0: the 0x36f900..0x36fd00 routines below exist only to be the
	 * targets of the twi redirect skipped above; newclassic leaves those
	 * emulator bytes as shipped. */
	if (!pk_keep_emulator) {
	// Extra routine for 68k emulator start
	lp = (uint32 *)(ROMBaseHost + 0x36f900);
	*lp++ = htonl(0x7c2903a6);					// mtctr	r1
	*lp++ = htonl(0x80200000 + XLM_IRQ_NEST);	// lwz		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x38210001);					// addi		r1,r1,1
	*lp++ = htonl(0x90200000 + XLM_IRQ_NEST);	// stw		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x80200000 + XLM_KERNEL_DATA);// lwz		r1,XLM_KERNEL_DATA
	*lp++ = htonl(0x90c10018);					// stw		r6,0x18(r1)
	*lp++ = htonl(0x7cc902a6);					// mfctr	r6
	*lp++ = htonl(0x90c10004);					// stw		r6,$0004(r1)
	*lp++ = htonl(0x80c1065c);					// lwz		r6,$065c(r1)
	*lp++ = htonl(0x90e6013c);					// stw		r7,$013c(r6)
	*lp++ = htonl(0x91060144);					// stw		r8,$0144(r6)
	*lp++ = htonl(0x9126014c);					// stw		r9,$014c(r6)
	*lp++ = htonl(0x91460154);					// stw		r10,$0154(r6)
	*lp++ = htonl(0x9166015c);					// stw		r11,$015c(r6)
	*lp++ = htonl(0x91860164);					// stw		r12,$0164(r6)
	*lp++ = htonl(0x91a6016c);					// stw		r13,$016c(r6)
	*lp++ = htonl(0x7da00026);					// mfcr		r13
	*lp++ = htonl(0x80e10660);					// lwz		r7,$0660(r1)
	*lp++ = htonl(0x7d8802a6);					// mflr		r12
	*lp++ = htonl(0x50e74001);					// rlwimi.	r7,r7,8,$80000000
	*lp++ = htonl(0x814105f0);					// lwz		r10,0x05f0(r1)
	*lp++ = htonl(0x7d4803a6);					// mtlr		r10
	*lp++ = htonl(0x7d8a6378);					// mr		r10,r12
	*lp++ = htonl(0x3d600002);					// lis		r11,0x0002
	*lp++ = htonl(0x616bf072);					// ori		r11,r11,0xf072 (MSR)
	*lp++ = htonl(0x50e7deb4);					// rlwimi	r7,r7,27,$00000020
	*lp = htonl(0x4e800020);					// blr

	// Extra routine for Mixed Mode
	lp = (uint32 *)(ROMBaseHost + 0x36fa00);
	*lp++ = htonl(0x7c2903a6);					// mtctr	r1
	*lp++ = htonl(0x80200000 + XLM_IRQ_NEST);	// lwz		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x38210001);					// addi		r1,r1,1
	*lp++ = htonl(0x90200000 + XLM_IRQ_NEST);	// stw		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x80200000 + XLM_KERNEL_DATA);// lwz		r1,XLM_KERNEL_DATA
	*lp++ = htonl(0x90c10018);					// stw		r6,0x18(r1)
	*lp++ = htonl(0x7cc902a6);					// mfctr	r6
	*lp++ = htonl(0x90c10004);					// stw		r6,$0004(r1)
	*lp++ = htonl(0x80c1065c);					// lwz		r6,$065c(r1)
	*lp++ = htonl(0x90e6013c);					// stw		r7,$013c(r6)
	*lp++ = htonl(0x91060144);					// stw		r8,$0144(r6)
	*lp++ = htonl(0x9126014c);					// stw		r9,$014c(r6)
	*lp++ = htonl(0x91460154);					// stw		r10,$0154(r6)
	*lp++ = htonl(0x9166015c);					// stw		r11,$015c(r6)
	*lp++ = htonl(0x91860164);					// stw		r12,$0164(r6)
	*lp++ = htonl(0x91a6016c);					// stw		r13,$016c(r6)
	*lp++ = htonl(0x7da00026);					// mfcr		r13
	*lp++ = htonl(0x80e10660);					// lwz		r7,$0660(r1)
	*lp++ = htonl(0x7d8802a6);					// mflr		r12
	*lp++ = htonl(0x50e74001);					// rlwimi.	r7,r7,8,$80000000
	*lp++ = htonl(0x814105f4);					// lwz		r10,0x05f4(r1)
	*lp++ = htonl(0x7d4803a6);					// mtlr		r10
	*lp++ = htonl(0x7d8a6378);					// mr		r10,r12
	*lp++ = htonl(0x3d600002);					// lis		r11,0x0002
	*lp++ = htonl(0x616bf072);					// ori		r11,r11,0xf072 (MSR)
	*lp++ = htonl(0x50e7deb4);					// rlwimi	r7,r7,27,$00000020
	*lp = htonl(0x4e800020);					// blr

	// Extra routine for Reset/FC1E opcode
	lp = (uint32 *)(ROMBaseHost + 0x36fb00);
	*lp++ = htonl(0x7c2903a6);					// mtctr	r1
	*lp++ = htonl(0x80200000 + XLM_IRQ_NEST);	// lwz		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x38210001);					// addi		r1,r1,1
	*lp++ = htonl(0x90200000 + XLM_IRQ_NEST);	// stw		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x80200000 + XLM_KERNEL_DATA);// lwz		r1,XLM_KERNEL_DATA
	*lp++ = htonl(0x90c10018);					// stw		r6,0x18(r1)
	*lp++ = htonl(0x7cc902a6);					// mfctr	r6
	*lp++ = htonl(0x90c10004);					// stw		r6,$0004(r1)
	*lp++ = htonl(0x80c1065c);					// lwz		r6,$065c(r1)
	*lp++ = htonl(0x90e6013c);					// stw		r7,$013c(r6)
	*lp++ = htonl(0x91060144);					// stw		r8,$0144(r6)
	*lp++ = htonl(0x9126014c);					// stw		r9,$014c(r6)
	*lp++ = htonl(0x91460154);					// stw		r10,$0154(r6)
	*lp++ = htonl(0x9166015c);					// stw		r11,$015c(r6)
	*lp++ = htonl(0x91860164);					// stw		r12,$0164(r6)
	*lp++ = htonl(0x91a6016c);					// stw		r13,$016c(r6)
	*lp++ = htonl(0x7da00026);					// mfcr		r13
	*lp++ = htonl(0x80e10660);					// lwz		r7,$0660(r1)
	*lp++ = htonl(0x7d8802a6);					// mflr		r12
	*lp++ = htonl(0x50e74001);					// rlwimi.	r7,r7,8,$80000000
	*lp++ = htonl(0x814105f8);					// lwz		r10,0x05f8(r1)
	*lp++ = htonl(0x7d4803a6);					// mtlr		r10
	*lp++ = htonl(0x7d8a6378);					// mr		r10,r12
	*lp++ = htonl(0x3d600002);					// lis		r11,0x0002
	*lp++ = htonl(0x616bf072);					// ori		r11,r11,0xf072 (MSR)
	*lp++ = htonl(0x50e7deb4);					// rlwimi	r7,r7,27,$00000020
	*lp = htonl(0x4e800020);					// blr

	// Extra routine for FE0A opcode (QuickDraw 3D needs this)
	lp = (uint32 *)(ROMBaseHost + 0x36fc00);
	*lp++ = htonl(0x7c2903a6);					// mtctr	r1
	*lp++ = htonl(0x80200000 + XLM_IRQ_NEST);	// lwz		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x38210001);					// addi		r1,r1,1
	*lp++ = htonl(0x90200000 + XLM_IRQ_NEST);	// stw		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x80200000 + XLM_KERNEL_DATA);// lwz		r1,XLM_KERNEL_DATA
	*lp++ = htonl(0x90c10018);					// stw		r6,0x18(r1)
	*lp++ = htonl(0x7cc902a6);					// mfctr	r6
	*lp++ = htonl(0x90c10004);					// stw		r6,$0004(r1)
	*lp++ = htonl(0x80c1065c);					// lwz		r6,$065c(r1)
	*lp++ = htonl(0x90e6013c);					// stw		r7,$013c(r6)
	*lp++ = htonl(0x91060144);					// stw		r8,$0144(r6)
	*lp++ = htonl(0x9126014c);					// stw		r9,$014c(r6)
	*lp++ = htonl(0x91460154);					// stw		r10,$0154(r6)
	*lp++ = htonl(0x9166015c);					// stw		r11,$015c(r6)
	*lp++ = htonl(0x91860164);					// stw		r12,$0164(r6)
	*lp++ = htonl(0x91a6016c);					// stw		r13,$016c(r6)
	*lp++ = htonl(0x7da00026);					// mfcr		r13
	*lp++ = htonl(0x80e10660);					// lwz		r7,$0660(r1)
	*lp++ = htonl(0x7d8802a6);					// mflr		r12
	*lp++ = htonl(0x50e74001);					// rlwimi.	r7,r7,8,$80000000
	*lp++ = htonl(0x814105fc);					// lwz		r10,0x05fc(r1)
	*lp++ = htonl(0x7d4803a6);					// mtlr		r10
	*lp++ = htonl(0x7d8a6378);					// mr		r10,r12
	*lp++ = htonl(0x3d600002);					// lis		r11,0x0002
	*lp++ = htonl(0x616bf072);					// ori		r11,r11,0xf072 (MSR)
	*lp++ = htonl(0x50e7deb4);					// rlwimi	r7,r7,27,$00000020
	*lp = htonl(0x4e800020);					// blr

	// Extra routine for FE0F opcode (power management)
	lp = (uint32 *)(ROMBaseHost + 0x36fd00);
	*lp++ = htonl(0x7c2903a6);					// mtctr	r1
	*lp++ = htonl(0x80200000 + XLM_IRQ_NEST);	// lwz		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x38210001);					// addi		r1,r1,1
	*lp++ = htonl(0x90200000 + XLM_IRQ_NEST);	// stw		r1,XLM_IRQ_NEST
	*lp++ = htonl(0x80200000 + XLM_KERNEL_DATA);// lwz		r1,XLM_KERNEL_DATA
	*lp++ = htonl(0x90c10018);					// stw		r6,0x18(r1)
	*lp++ = htonl(0x7cc902a6);					// mfctr	r6
	*lp++ = htonl(0x90c10004);					// stw		r6,$0004(r1)
	*lp++ = htonl(0x80c1065c);					// lwz		r6,$065c(r1)
	*lp++ = htonl(0x90e6013c);					// stw		r7,$013c(r6)
	*lp++ = htonl(0x91060144);					// stw		r8,$0144(r6)
	*lp++ = htonl(0x9126014c);					// stw		r9,$014c(r6)
	*lp++ = htonl(0x91460154);					// stw		r10,$0154(r6)
	*lp++ = htonl(0x9166015c);					// stw		r11,$015c(r6)
	*lp++ = htonl(0x91860164);					// stw		r12,$0164(r6)
	*lp++ = htonl(0x91a6016c);					// stw		r13,$016c(r6)
	*lp++ = htonl(0x7da00026);					// mfcr		r13
	*lp++ = htonl(0x80e10660);					// lwz		r7,$0660(r1)
	*lp++ = htonl(0x7d8802a6);					// mflr		r12
	*lp++ = htonl(0x50e74001);					// rlwimi.	r7,r7,8,$80000000
	*lp++ = htonl(0x81410604);					// lwz		r10,0x0604(r1)
	*lp++ = htonl(0x7d4803a6);					// mtlr		r10
	*lp++ = htonl(0x7d8a6378);					// mr		r10,r12
	*lp++ = htonl(0x3d600002);					// lis		r11,0x0002
	*lp++ = htonl(0x616bf072);					// ori		r11,r11,0xf072 (MSR)
	*lp++ = htonl(0x50e7deb4);					// rlwimi	r7,r7,27,$00000020
	*lp = htonl(0x4e800020);					// blr

	}	// !pk_keep_emulator

	// Patch DR emulator to jump to right address when an interrupt occurs
	{
	bool dr_found_flag = false;
	lp = (uint32 *)(ROMBaseHost + 0x370000);
	while (lp < (uint32 *)(ROMBaseHost + 0x380000)) {
		if (ntohl(*lp) == 0x4ca80020) {		// bclr		5,8
			dr_found_flag = true;
			break;
		}
		lp++;
	}
	if (!dr_found_flag) {
		if (!g_rom_904_lenient) {
			D(bug("DR emulator patch location not found\n"));
			return false;
		}
		fprintf(stderr, "[ROMPATCH] SKIP dr_emulator (bclr 5,8 absent in parcels)\n");
	} else {
	lp++;
	loc = (uintptr)lp - (uintptr)ROMBaseHost;
	if ((base = rom_powerpc_branch_target(loc)) == 0) base = loc;
	static const uint8 dr_ret_dat[] = {0x80, 0xbf, 0x08, 0x14, 0x53, 0x19, 0x4d, 0xac, 0x7c, 0xa8, 0x03, 0xa6};
	base = find_rom_data(base, 0x380000, dr_ret_dat, sizeof(dr_ret_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("dr_ret %08lx\n", base));
	if (base != loc) {
		// OldWorld ROMs contain an absolute branch
		D(bug(" patching absolute branch at %08x\n", loc));
		*lp = htonl(0x48000000 + 0xf000 - (loc & 0xffff));				// b	DR_CACHE_BASE+0x1f000
		lp = (uint32 *)(ROMBaseHost + 0x37f000);
		*lp++ = htonl(0x3c000000 + ((ROMBase + base) >> 16));			// lis	r0,xxx
		*lp++ = htonl(0x60000000 + ((ROMBase + base) & 0xffff));		// ori	r0,r0,xxx
		*lp++ = htonl(0x7c0803a6);										// mtlr	r0
		*lp = htonl(POWERPC_BLR);										// blr
	}
	} else fprintf(stderr, "[ROMPATCH] SKIP dr_ret (absent in parcels)\n");
	}
	}
	return true;
}


/*
 *  Nanokernel patches
 */

static bool patch_nanokernel(void)
{
	// Lenient mode (g_rom_904_lenient): pattern misses skip-with-warning instead of aborting.
	uint32 *lp;
	uint32 base, loc;


	// Patch Mixed Mode trap
	static const uint8 virt2phys_dat[] = {0x7d, 0x1b, 0x43, 0x78, 0x3b, 0xa1, 0x03, 0x20};
	base = find_rom_data(0x313000, 0x314000, virt2phys_dat, sizeof(virt2phys_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("virt2phys %08lx\n", base + 8));
	lp = (uint32 *)(ROMBaseHost + base + 8);	// Don't translate virtual->physical
	lp[0] = htonl(0x7f7fdb78);					// mr		r31,r27
	lp[2] = htonl(POWERPC_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP virt2phys (absent in parcels)\n");

	// ppc_excp_tbl: sets XLM_RUN_MODE=MODE_NATIVE when entering PPC exception table.
	// Absent in 9.0.1+ ROMs — MODE_NATIVE is permanently dead for NewWorld.
	static const uint8 ppc_excp_tbl_dat[] = {0x39, 0x01, 0x04, 0x20, 0x7d, 0x13, 0x43, 0xa6};
	base = find_rom_data(0x313000, 0x314000, ppc_excp_tbl_dat, sizeof(ppc_excp_tbl_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("ppc_excp_tbl %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);		// Don't activate PPC exception table
	*lp++ = htonl(0x39000000 + MODE_NATIVE);	// li	r8,MODE_NATIVE
	*lp = htonl(0x91000000 + XLM_RUN_MODE);		// stw	r8,XLM_RUN_MODE
	} else fprintf(stderr, "[ROMPATCH] SKIP ppc_excp_tbl (absent in parcels)\n");

	static const uint8 save_fpu_dat[] = {0x7d, 0x00, 0x00, 0xa6, 0x61, 0x08, 0x20, 0x00, 0x7d, 0x00, 0x01, 0x24};
	base = find_rom_data(0x310000, 0x314000, save_fpu_dat, sizeof(save_fpu_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("save_fpu %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);		// Don't modify MSR to turn on FPU
	if (ntohl(lp[4]) != 0x556b04e2) return false;
	loc = base;
#if 1
	// FIXME: is that really intended?
	*lp++ = htonl(POWERPC_NOP);
	lp++;
	*lp++ = htonl(POWERPC_NOP);
	lp++;
	*lp = htonl(POWERPC_NOP);
#else
	lp[0] = htonl(POWERPC_NOP);
	lp[1] = htonl(POWERPC_NOP);
	lp[2] = htonl(POWERPC_NOP);
	lp[3] = htonl(POWERPC_NOP);
#endif

	static const uint8 save_fpu_caller_dat[] = {0x93, 0xa6, 0x01, 0xec, 0x93, 0xc6, 0x01, 0xf4, 0x93, 0xe6, 0x01, 0xfc, 0x40};
	if ((base = find_rom_data(0x310000, 0x314000, save_fpu_caller_dat, sizeof(save_fpu_caller_dat))) == 0) return false;
	D(bug("save_fpu_caller %08lx\n", base + 12));
	if (rom_powerpc_branch_target(base + 12) != loc) return false;
	lp = (uint32 *)(ROMBaseHost + base + 12);	// Always save FPU state
	*lp = htonl(0x48000000 | (ntohl(*lp) & 0xffff));	// bl	0x00312e88
	} else fprintf(stderr, "[ROMPATCH] SKIP save_fpu/save_fpu_caller (absent in parcels)\n");

	static const uint8 mdec_dat[] = {0x7f, 0xf6, 0x02, 0xa6, 0x2c, 0x08, 0x00, 0x00, 0x93, 0xe1, 0x06, 0x68, 0x7d, 0x16, 0x03, 0xa6};
	base = find_rom_data(0x310000, 0x314000, mdec_dat, sizeof(mdec_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	if (MachineProfileIsNewWorld()) {
		// M2 (ROM-PATCH-AUDIT: mdec_dat RETIRE@M2): the virtual clock honors
		// mtspr/mfspr DEC, so the nanokernel's decrementer programming must run
		// and reach the clock - the patch would make the M2 clock dead code.
		// Paravirtual keeps the patch. NOTE: this pattern exists only in
		// 1.1/OldWorld NKs (ROM ~0x312c24); 9.0.x parcels ROMs never match
		// (base==0 -> the SKIP note below) - the gate is live only for
		// 1.1-ROM newworld configs.
		fprintf(stderr, "[M2] mdec nanokernel patch retired (newworld profile): guest mtdec/mfdec reach the virtual clock\n");
	} else {
	D(bug("mdec %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);		// Don't modify DEC
	lp[0] = htonl(0x3be00000);					// li	r31,0
#if 1
	lp[3] = htonl(POWERPC_NOP);
	lp[4] = htonl(POWERPC_NOP);
#else
	lp[3] = htonl(0x39000040);					// li	r8,0x40
	lp[4] = htonl(0x990600e4);					// stb	r8,0xe4(r6)
#endif
	}
	} else fprintf(stderr, "[ROMPATCH] SKIP mdec (decrementer neutralize — absent in 9.0.x parcels ROMs; pattern is OldWorld/1.1-NK)\n");

	static const uint8 restore_fpu_caller_dat[] = {0x81, 0x06, 0x00, 0xf4, 0x81, 0x46, 0x00, 0xfc, 0x7d, 0x09, 0x03, 0xa6, 0x40};
	base = find_rom_data(0x310000, 0x314000, restore_fpu_caller_dat, sizeof(restore_fpu_caller_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("restore_fpu_caller %08lx\n", base + 12));
	lp = (uint32 *)(ROMBaseHost + base + 12);	// Always restore FPU state
	*lp = htonl(0x48000000 | (ntohl(*lp) & 0xffff));	// bl	0x00312ddc
	} else fprintf(stderr, "[ROMPATCH] SKIP restore_fpu_caller (absent in parcels)\n");

	// m68k_excp_tbl: sets XLM_RUN_MODE=MODE_68K when entering 68k exception table.
	// Absent in 9.0.1+ ROMs — paired with ppc_excp_tbl (both dead for NewWorld).
	static const uint8 m68k_excp_tbl_dat[] = {0x81, 0x21, 0x06, 0x58, 0x39, 0x01, 0x03, 0x60, 0x7d, 0x13, 0x43, 0xa6};
	base = find_rom_data(0x310000, 0x314000, m68k_excp_tbl_dat, sizeof(m68k_excp_tbl_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("m68k_excp %08lx\n", base + 4));
	lp = (uint32 *)(ROMBaseHost + base + 4);	// Don't activate 68k exception table
	*lp++ = htonl(0x39000000 + MODE_68K);		// li	r8,MODE_68K
	*lp = htonl(0x91000000 + XLM_RUN_MODE);		// stw	r8,XLM_RUN_MODE
	} else fprintf(stderr, "[ROMPATCH] SKIP m68k_excp_tbl (absent in parcels)\n");

	// Patch 68k emulator trap routine
	static const uint8 restore_fpu_caller2_dat[] = {0x81, 0x86, 0x00, 0x8c, 0x80, 0x66, 0x00, 0x94, 0x80, 0x86, 0x00, 0x9c, 0x40};
	base = find_rom_data(0x310000, 0x314000, restore_fpu_caller2_dat, sizeof(restore_fpu_caller2_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("restore_fpu_caller2 %08lx\n", base + 12));
	loc = rom_powerpc_branch_target(base + 12);
	lp = (uint32 *)(ROMBaseHost + base + 12);	// Always restore FPU state
	*lp = htonl(0x48000000 | (ntohl(*lp) & 0xffff));	// bl	0x00312dd4

	static const uint8 restore_fpu_dat[] = {0x55, 0x68, 0x04, 0xa5, 0x4c, 0x82, 0x00, 0x20, 0x81, 0x06, 0x00, 0xe4};
	if ((base = find_rom_data(0x310000, 0x314000, restore_fpu_dat, sizeof(restore_fpu_dat))) == 0) return false;
	D(bug("restore_fpu %08lx\n", base));
	if (base != loc) return false;
	lp = (uint32 *)(ROMBaseHost + base + 4);	// Don't modify MSR to turn on FPU
	*lp++ = htonl(POWERPC_NOP);
	lp += 2;
	*lp++ = htonl(POWERPC_NOP);
	lp++;
	*lp++ = htonl(POWERPC_NOP);
	*lp++ = htonl(POWERPC_NOP);
	*lp = htonl(POWERPC_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP restore_fpu_caller2/restore_fpu (absent in parcels)\n");

	// Disable suspend (FE0F opcode)
	// TODO: really suspend SheepShaver?
	static const uint8 suspend_dat[] = {0x7c, 0x88, 0x68, 0x39, 0x41, 0x9d};
	base = find_rom_data(0x315000, 0x316000, suspend_dat, sizeof(suspend_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("suspend %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base + 4);
	*lp = htonl((ntohl(*lp) & 0xffff) | 0x48000000);	// bgt -> b
	} else fprintf(stderr, "[ROMPATCH] SKIP suspend (absent in 9.0.4)\n");

	// Patch trap return routine
	static const uint8 trap_return_dat[] = {0x80, 0xc1, 0x00, 0x18, 0x80, 0x21, 0x00, 0x04, 0x4c, 0x00, 0x00, 0x64};
	base = find_rom_data(0x312000, 0x320000, trap_return_dat, sizeof(trap_return_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("trap_return %08lx\n", base + 8));
	lp = (uint32 *)(ROMBaseHost + base + 8);	// Replace rfi
	*lp = htonl(POWERPC_BCTR);

	// Derive the same branch-skipped filler reservation used by the sealed plan.
	// A fixed 0x318000 clobbered ordinary fallthrough code in NanoKernel v02.21;
	// sharing the resolver keeps the legacy parity oracle from reintroducing that
	// unsafe allocation or disagreeing with the production plan.
	const RomCompatEeRiserSpace riser_space = rom_compat_resolve_ee_riser_space(
		ROMBaseHost, ROM_SIZE, 0x310000, 0x320000, 0x1c);
	uint32 riser_stub_off = 0;
	const bool derived_riser = riser_space.input_valid && riser_space.found &&
		!riser_space.ambiguous;
	const uint32 decoded_checksum = ntohl(*(uint32 *)ROMBaseHost);
	const bool legacy_paravirtual_family = ROMType != ROMTYPE_NEWWORLD ||
		decoded_checksum == 0xfd86d120;
	const bool legacy_paravirtual_riser = !derived_riser &&
		CurrentMachineProfile() == MACHINE_PARAVIRTUAL &&
		rom_compat_resolve_legacy_paravirtual_riser_space(
			ROMBaseHost, ROM_SIZE, legacy_paravirtual_family, 0x1c,
			&riser_stub_off);
	if (!derived_riser && !legacy_paravirtual_riser) {
		fprintf(stderr, "[ROMPATCH] REFUSE trap_return: no unique branch-skipped EE riser reservation\n");
		return false;
	}
	if (derived_riser)
		riser_stub_off = riser_space.offset;
	else
		fprintf(stderr,
		        "[ROMPATCH] legacy paravirtual compatibility: using verified zero-tail "
		        "trap_return space at 0x%06x\n", riser_stub_off);
	while (ntohl(*lp) != 0x7d5a03a6) lp--;
	*lp++ = htonl(0x7d4903a6);					// mtctr	r10
	*lp++ = htonl(0x7daff120);					// mtcr	r13
	*lp = htonl(0x48000000 + ((riser_stub_off - ((uintptr)lp - (uintptr)ROMBaseHost)) & 0x03fffffc));	// b		derived riser
	uint32 npc = (uintptr)(lp + 1) - (uintptr)ROMBaseHost;

	lp = (uint32 *)(ROMBaseHost + riser_stub_off);
	*lp++ = htonl(0x81400000 + XLM_IRQ_NEST);	// lwz	r10,XLM_IRQ_NEST
	*lp++ = htonl(0x394affff);					// subi	r10,r10,1
	*lp++ = htonl(0x91400000 + XLM_IRQ_NEST);	// stw	r10,XLM_IRQ_NEST
	if (MachineFrontierGate("NS_NW_EE_RISER")) {
		// W2-4 step 1: the EE riser — NEWWORLD DEFAULT since the M7 Task C
		// cluster flip (with NS_NW_DEC_PUBLISHED + NS_NW_HOST_IRQ; this is
		// the flip W2-4 reserved as its final acceptance). Opt-out with
		// NS_NW_EE_RISER=0 (explicit-"0"-only, the NS_NW_SC_SURFACE polarity
		// — NOT MachineEnvFlag, which reads unset as off).
		// EE-only MSR compose consuming r11, the SRR1
		// image the raw tail would have latched via mtspr SRR1,r11 (EE-CHAIN-RECON
		// "W2-4 entry decision" D-1, [PROBE check] r11=0xd032 survives to this stub).
		// MSR := (MSR & ~0x8000) | (r11 & 0x8000) — per coordinator sign-off item 3
		// (EE-only first; full-image mtmsr r11 is the follow-up shape). r10 is dead
		// here (value already in CTR via the patched mtctr r10; nest use above is
		// its last read) and the reload region at npc reloads r10-r13 from ctx(r6)
		// [PATCH evidence: 0x3244fc lwz r10,0x154(r6) / 0x324500 lwz r11,0x15c(r6)].
		// mtmsr is interpreter-executed, block-ending, and carries the EE 0->1
		// edge re-raise (ppc-execute.cpp execute_mtmsr) — delivery rides the exact
		// machinery W2-0/W2-1 proved; no new delivery mechanism.
		// The seven-word budget is emitted only into the resolver's unique-largest
		// NOP run whose preceding branch skips exactly to its end and which has no
		// direct branch targets. This is a reservation, not sacrificed live code.
		*lp++ = htonl(0x7d4000a6);				// mfmsr	r10
		*lp++ = htonl(0x516a0420);				// rlwimi	r10,r11,0,16,16 (insert MSR[EE]=0x8000 from r11)
		*lp++ = htonl(0x7d400124);				// mtmsr	r10
		g_exc_riser_window.armed = 1;			// M8 Task A: riser-armed, recorded at the gate's ONE eval site
		fprintf(stderr, "[ROMPATCH] trap_return EE riser ARMED (newworld default; opt-out NS_NW_EE_RISER=0): stub 0x%06x = 7 words, EE-only compose from r11\n",
		        riser_stub_off);
	}
	*lp = htonl(0x48000000 + ((npc - ((uintptr)lp - (uintptr)ROMBaseHost)) & 0x03fffffc));	// b		reload region (npc)
	// M8 slot-4 consumption Task A: export the riser/tail windows for the
	// deferred-EE-edge rfi-atomicity emulation (single source per the
	// coordinator ACK: derived from the values emitted RIGHT HERE — the stub
	// extent [riser_stub_off, end-of-emission), the reload region [npc,
	// base+12) whose exclusive end is one word PAST the bctr that replaced
	// the rfi at base+8). Guest addresses. Primary copy only — the staged
	// +0x100000 NK copy has zero visits (EE-CHAIN-RECON.md D-1), no staged
	// window; revisit only if a staged-tail visit is ever observed.
	g_exc_riser_window.stub_base    = ROMBase + riser_stub_off;
	g_exc_riser_window.stub_end     = ROMBase + (uint32)((uintptr)(lp + 1) - (uintptr)ROMBaseHost);
	g_exc_riser_window.reload_start = ROMBase + npc;
	g_exc_riser_window.reload_end   = ROMBase + base + 12;
	// Log only when the consumer is enabled — gated-off boots keep a
	// byte-identical behavior-line set vs the Task-0 entry baseline.
	if (g_exc_riser_window.armed && ExcIrqConsumeEnabled())
		fprintf(stderr, "[ROMPATCH] riser windows (deferred-EE-edge source of truth): stub %08x-%08x reload %08x-%08x\n",
		        g_exc_riser_window.stub_base, g_exc_riser_window.stub_end,
		        g_exc_riser_window.reload_start, g_exc_riser_window.reload_end);
	} else fprintf(stderr, "[ROMPATCH] SKIP trap_return (absent in parcels)\n");

	// M8 Task B (Q-C3, slot-4 consumption plan): the from-emulator interrupt-post
	// leg's image-selection defect. The NK post body (9.0.1 NK, [RAW-ROM]==[PATCH]
	// verified in this window, rom901.bin md5 d1a267a9 == rom901_inventory.bin):
	//   0x325518  rlwinm. r8,r7,0,10,10     ; from-emulator test (bit 0x00200000)
	//   0x32551c  beq     0x32562c          ; NOT from emulator -> deferred leg
	//   0x325520  sth     r28,0(r23)        ; post halfword (level|0x8000) -> [[KDP+0x67c]]
	//   0x325524  or      r13,r13,r31       ; CR arm -> VOLATILE working r13 ONLY  <- defect
	//   0x325528  bgt     cr7,0x325530
	//   0x32552c  and     r13,r13,r29       ; level-0 and-clear leg
	// Any ctx-reloading exit path (scheduler restore lwz r13,0xdc(r6) @0x324658/
	// 0x3246f8) DISCARDS the working-r13 arm — Task-0 Q-C3: shape B's lost arm, and
	// post-Task-A the blocking defect (clean deliveries land outside the DR, the arm
	// never reaches a live DR context). The NK's OWN deferred leg (the donor,
	// 0x325668-0x32568c) survives such exits: it stages the deferred pair
	// ([KDP-0x440] CR mask | [KDP-0x43c] halfword) AND sets task-flag bit 0x10
	// (+0x64 of [KDP-0x8f0]), which the scheduler-restore drain 0x324720-0x324750
	// consumes (re-posts the halfword, re-ORs the mask into the freshly reloaded
	// r13, resets the 0xffff sentinel). Fix (ordering, donor-faithful — Task-0's
	// pinned mechanism, coordinator-ACKed Task B scope): detour the from-emulator
	// leg's `or r13,r13,r31` through a patch-space stub that ALSO stages the
	// deferred pair + task flag, mirroring the donor word-for-word (register
	// discipline incl. the r31 task-ptr reuse is the donor's own; r8 is dead at
	// the return point — reloaded at 0x325534 before any read; cr0 is dead after
	// the beq at 0x32551c consumed it). Direct post + working-r13 OR stay (the
	// fast non-reloading exits still need them); on a reloading exit the drain
	// re-applies the SAME halfword value (idempotent) + the mask. Known design
	// note: on a fast exit the staged pair stays pending until the flagged task's
	// next scheduler switch-in, whose drain re-posts an already-retired doorbell
	// once (spurious-but-benign duplicate poll; the VIA chain dismisses an empty
	// poll). GUEST-side writes only — the fake-poke fence is untouched (no host
	// writes to per-event state; this changes what the GUEST's own post leg does).
	if (MachineProfileIsNewWorld() && ExcIrqConsumeEnabled()) {
		static const uint8 irq_v0213_producer[] = {
			0x8a,0x7a,0x00,0x18, 0x82,0x21,0xf8,0xd4,
			0x82,0x01,0x06,0x74, 0x81,0x01,0x06,0x78,
			0x7e,0x10,0x40,0x38, 0x7e,0x31,0x83,0x78,
			0x92,0x21,0xf8,0xd4, 0x2c,0x13,0x00,0x00};
		static const uint8 irq_v0213_capture[] = {
			0x7c,0xef,0xf1,0x20, 0x39,0x00,0x00,0x00,
			0x7f,0x7b,0xe0,0x78, 0x83,0xa1,0xf8,0xd4,
			0x93,0x7e,0x00,0x64, 0x91,0x01,0xf8,0xd4,
			0x41,0x88,0x00,0x54};
		static const uint8 irq_v0213_reapply[] = {
			0x83,0x41,0x06,0x74, 0x83,0xc1,0x06,0x78,
			0x7f,0x5a,0xf0,0x38, 0x82,0x26,0x00,0xcc,
			0x62,0x31,0x01,0x00, 0x92,0x26,0x00,0xcc,
			0x2c,0x1d,0x00,0x00, 0x7d,0xad,0xeb,0x78,
			0x40,0x82,0x00,0x14, 0x7f,0x5d,0x68,0x39,
			0x40,0x82,0x00,0x0c, 0x83,0xa1,0x06,0x78,
			0x7d,0xad,0xe8,0x38};
		const bool irq_v0213 = ntohl(*(uint32 *)(ROMBaseHost + 0x310004)) == 0x02130009;
		if (irq_v0213) {
			uint32 producer = 0, capture = 0, reapply = 0;
			if (!find_unique_rom_data(irq_v0213_producer, sizeof(irq_v0213_producer), &producer) ||
			    !find_unique_rom_data(irq_v0213_capture, sizeof(irq_v0213_capture), &capture) ||
			    !find_unique_rom_data(irq_v0213_reapply, sizeof(irq_v0213_reapply), &reapply) ||
			    reapply != capture + 0x6c) {
				fprintf(stderr, "[ROMPATCH] irq_post_stage REFUSED: v02.13 native deferred-mask producer/restore schema missing, ambiguous, or relationally drifted\n");
				return false;
			}
			fprintf(stderr,
			        "[ROMPATCH] irq_post_stage VERIFIED-NATIVE (v02.13): producer store @%08x -> [KDP-0x72c], restore capture @%08x and post-reload reapply @%08x; no detour write required\n",
			        producer + 24, capture + 12, reapply + 28);
		} else {
		// verify-EXPECTED-first (tmtask precedent): the exact 6-word leg, incl.
		// both branch displacements — any layout drift = loud skip, no patch.
		static const uint8 irq_post_leg_dat[] = {
			0x54, 0xe8, 0x02, 0x95,		// rlwinm. r8,r7,0,10,10
			0x41, 0x82, 0x01, 0x10,		// beq     +0x110 (deferred leg)
			0xb3, 0x97, 0x00, 0x00,		// sth     r28,0(r23)
			0x7d, 0xad, 0xfb, 0x78,		// or      r13,r13,r31
			0x41, 0x9d, 0x00, 0x08,		// bgt     cr7,+8
			0x7d, 0xad, 0xe8, 0x38};	// and     r13,r13,r29
		base = find_rom_data(0x320000, 0x328000, irq_post_leg_dat, sizeof(irq_post_leg_dat));
		if (base == 0) {
			fprintf(stderr, "[ROMPATCH] irq_post_stage GUARDED-SKIP (from-emulator post leg pattern absent — NK layout moved; Q-C3 arm loss stands on this ROM)\n");
		} else if (!check_rom_patch_space(IRQ_POST_PATCH_SPACE, 0x40)) {
			fprintf(stderr, "[ROMPATCH] irq_post_stage GUARDED-SKIP (patch space 0x%x not free — layout moved)\n", IRQ_POST_PATCH_SPACE);
		} else {
			D(bug("irq_post_stage %08lx\n", base + 12));
			// The stub: displaced original + deferred-pair staging + task flag
			// (donor 0x325668-0x32568c word-for-word, retargeted scratch r8).
			lp = (uint32 *)(ROMBaseHost + IRQ_POST_PATCH_SPACE);
			*lp++ = htonl(0x7dadfb78);		// or    r13,r13,r31      (displaced original)
			*lp++ = htonl(0x8101fbc0);		// lwz   r8,-0x440(r1)    ([KDP-0x440] deferred CR mask)
			*lp++ = htonl(0x7d08fb78);		// or    r8,r8,r31
			*lp++ = htonl(0x9101fbc0);		// stw   r8,-0x440(r1)
			*lp++ = htonl(0xb381fbc4);		// sth   r28,-0x43c(r1)   ([KDP-0x43c] deferred halfword)
			*lp++ = htonl(0x83e1f710);		// lwz   r31,-0x8f0(r1)   (current task ptr — donor's own idiom @0x325678)
			*lp++ = htonl(0x2c1f0000);		// cmpwi r31,0            (defensive: no task yet -> skip flag; cr0 dead here)
			*lp++ = htonl(0x41820010);		// beq   +0x10            (-> the branch back)
			*lp++ = htonl(0x811f0064);		// lwz   r8,0x64(r31)
			*lp++ = htonl(0x61080010);		// ori   r8,r8,0x10       (task-flag bit 0x10 = the drain's enable, 0x3246a4)
			*lp++ = htonl(0x911f0064);		// stw   r8,0x64(r31)
			*lp = htonl(0x48000000 + (((base + 16) - ((uintptr)lp - (uintptr)ROMBaseHost)) & 0x03fffffc));	// b  back (bgt cr7 @base+16)
			// The detour: replace the or at base+12 LAST (stub is complete first)
			lp = (uint32 *)(ROMBaseHost + base + 12);
			*lp = htonl(0x48000000 + ((IRQ_POST_PATCH_SPACE - (base + 12)) & 0x03fffffc));	// b  stub
			fprintf(stderr, "[ROMPATCH] irq_post_stage ARMED (Q-C3): from-emulator post leg @%08x detours via 0x%x — stages deferred pair [KDP-0x440]/[KDP-0x43c] + task-flag 0x10 (donor 0x325668-0x32568c)\n",
			        (uint32)(base + 12), IRQ_POST_PATCH_SPACE);
		}
		}
	}

	// Patch FEOA opcode, selector 0x0A (virtual->physical page index)
	static const uint8 fe0a_0a_dat[] = {0x55, 0x23, 0xa3, 0x3e, 0x4b};
	base = find_rom_data(0x314000, 0x318000, fe0a_0a_dat, sizeof(fe0a_0a_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	loc = rom_powerpc_branch_target(base - 8);
	static const uint8 fe0a_dat[] = {0x7e, 0x04, 0x48, 0x40, 0x81, 0xe1, 0x06, 0xb0, 0x54, 0x88, 0x10, 0x3a, 0x40, 0x90};
	if (find_rom_data(loc, 0x318000, fe0a_dat, sizeof(fe0a_dat)) != loc) return false;
	D(bug("fe0a_0a %08lx\n", base - 8));
	lp = (uint32 *)(ROMBaseHost + base - 8);
	*lp++ = htonl(0x7c832378);					// mr	r3,r4
	*lp++ = htonl(POWERPC_NOP);
	*lp = htonl(POWERPC_NOP);

	// Disable FE0A opcode, selector 0x11 (init page tables?)
	static const uint8 fe0a_11_dat[] = {0x56, 0x07, 0x06, 0x74, 0x2c, 0x07, 0x00, 0x60, 0x40};
	if ((base = find_rom_data(0x314000, 0x318000, fe0a_11_dat, sizeof(fe0a_11_dat))) == 0) return false;
	loc = rom_powerpc_branch_target(base - 4);
	if (find_rom_data(0x314000, 0x318000, fe0a_dat, sizeof(fe0a_dat)) != loc) return false;
	D(bug("fe0a_11 %08lx\n", base - 4));
	lp = (uint32 *)(ROMBaseHost + base - 4);
	*lp++ = htonl(POWERPC_NOP);
	*lp++ = htonl(POWERPC_NOP);
	*lp++ = htonl(POWERPC_NOP);
	*lp = htonl(ntohl(*lp) | 0x02800000);		// bf => ba
	} else fprintf(stderr, "[ROMPATCH] SKIP fe0a_0a/fe0a_11 (absent in parcels)\n");

	// Patch FE0A opcode to fake a page table entry so that V=P for RAM and ROM
	static const uint8 pg_lookup_dat[] = {0x7e, 0x0f, 0x40, 0x6e, 0x81, 0xc1, 0x06, 0xa4, 0x7e, 0x00, 0x71, 0x20};
	base = find_rom_data(0x310000, 0x320000, pg_lookup_dat, sizeof(pg_lookup_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("fe0a_pgtb_lookup %08lx\n", base - 12));
	lp = (uint32 *)(ROMBaseHost + base - 12);
	if (ntohl(lp[0]) != 0x81e106b0)				// lwz	r15,$06b0(r1)
		return false;
	lp[0] = htonl(0x54906026);					// slwi	r16,r4,12
	lp[3] = htonl(0x62100121);					// ori	r16,r16,0x121
	} else fprintf(stderr, "[ROMPATCH] SKIP fe0a_pgtb_lookup (absent in parcels)\n");

	// Patch FE0A opcode to not write to kernel memory
	static const uint8 krnl_write_dat[] = {0x38, 0xe0, 0x00, 0x01, 0x7e, 0x10, 0x38, 0x78, 0x92, 0x0f, 0x00, 0x00};
	base = find_rom_data(0x310000, 0x320000, krnl_write_dat, sizeof(krnl_write_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("fe0a_krnl_write %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);
	lp[2] = htonl(POWERPC_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP fe0a_krnl_write (absent in parcels)\n");

/*
	// Disable FE0A/FE06 opcodes
	lp = (uint32 *)(ROMBase + 0x3144ac);
	*lp++ = htonl(POWERPC_NOP);
	*lp += 8;
*/
	return true;
}


/*
 *  68k boot routine patches
 */

static bool patch_68k(void)
{
	// Lenient mode (g_rom_904_lenient): pattern misses skip-with-warning instead of aborting.
	uint32 *lp;
	uint16 *wp;
	uint8 *bp;
	uint32 base, loc;
	/* #2847 PK-1 (maintainer decision 2026-11-05): newclassic uses the AUTHENTIC
	 * 0x3035 / gestalt-400 identity the retail v02.28 ROM expects, the same
	 * record HEAVY restores, never the legacy fake PowerMac 9500. Plain terms:
	 * the 9500 identity is what sent the reset code to VIA1 at 0xf3016000 in
	 * PK-0; a different fake machine is not the direction. Only the identity
	 * fields follow this flag; every other legacy 68k patch below keys on the
	 * profile exactly as before. */
	const bool heavy_newworld_identity = ROMType == ROMTYPE_NEWWORLD
		&& (MachineHeavy68kEnabled() || MachineProfileIsNewClassic());
	if (ROMType == ROMTYPE_NEWWORLD && MachineProfileIsNewClassic())
		fprintf(stderr, "[PK-IDENTITY] newclassic machine identity = authentic UniversalInfo "
		        "0x3035 / gestaltMachineType 400 (maintainer decision; legacy fake-9500 NOT applied)\n");

	// Remove 68k RESET instruction
	static const uint8 reset_dat[] = {0x4e, 0x70};
	base = find_rom_data(0xc8, 0x120, reset_dat, sizeof(reset_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("reset %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp = htons(M68K_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP reset (absent in parcels)\n");

	// Fake reading PowerMac ID (via Universal)
	static const uint8 powermac_id_dat[] = {0x45, 0xf9, 0x5f, 0xff, 0xff, 0xfc, 0x20, 0x12, 0x72, 0x00};
	base = find_rom_data(0xe000, 0x15000, powermac_id_dat, sizeof(powermac_id_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("powermac_id %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(0x203c);			// move.l	#id,d0
	*wp++ = htons(0);
		// Keep this dead-in-parcels shim coherent if a compatible NewWorld ROM contains it:
		// HEAVY uses the authentic 0x3035 key; non-HEAVY preserves legacy bytes.
		// #340 inventory correction: this pattern is absent in the HEAVY parcels ROM, so the
		// shim logs SKIP and is not a guest-observable HEAVY identity field.
		if (heavy_newworld_identity)
			*wp++ = htons(0x3035);		// authentic NewWorld machine key
		else
			*wp++ = htons(0x3020);		// (PowerMac 9500 ID)
	*wp++ = htons(0xb040);			// cmp.w	d0,d0
	*wp = htons(0x4ed6);			// jmp	(a6)
	} else fprintf(stderr, "[ROMPATCH] SKIP powermac_id (absent in parcels)\n");

	// Patch UniversalInfo
	//
	// HEAVY restores the ROM's native PowerMac3,1 machine-description record (UniversalInfo:
	// BoxFlag, machine key, gestaltMachineType, ExtValid feature seeds, and +0x1c
	// merge-enable flags). Non-HEAVY preserves the legacy overwrite byte-for-byte. The record is located by the
	// signature 0x3fff0400 at +0x14; the record base is (found offset - 0x14). In the 9.0.1
	// ROM there is exactly ONE such record, at guest 0x5000e184, plus a small key->gestalt
	// table at 0xe160.
	//
	// HARDWARE-ID LISTING + EXTRACTION: the authentic per-machine values, the field layout,
	// and how to recover them (dump ROMBaseHost BEFORE patch_68k() at line ~718 -- a normal
	// post-patch dump shows these FAKE values), plus how to cross-check against the live
	// HardwareInit-built ProductInfo (Hnfo+0x08), QEMU mac99, and real-hardware Open Firmware,
	// are documented in docs/newworld-boot/EXTRACTING-MACHINE-DESCRIPTION.md and the #281
	// Task-0 (docs/archive/2026-07/planning/newsheep/2026-07-13-281-machine-description-producer-task0.md).
	//
	// NOTE (#281): the fake-9500 overwrite clears +0x1c bit 30, which the authentic record
	// has SET -- bit 30 enables the HardwareInit ProductInfo merge. Clearing it strands
	// ExtValid1 at the static 0x00000861 (keyboard/ADB callback bit clear) -> 0x500047ae park
	// on the NewWorld/HEAVY boot. The faithful producer (#281) restores the authentic
	// 0x3035/gestalt-400 identity and lets the merge run. Do NOT "fix" this by poking QEMU's
	// ExtValid1 word (0x0784886f) -- that is a different machine; the feature bits are derived.
	if (ROMType == ROMTYPE_NEWWORLD) {
		static const uint8 univ_info_dat[] = {0x3f, 0xff, 0x04, 0x00};
		base = find_rom_data(0x14000, 0x18000, univ_info_dat, sizeof(univ_info_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("universal_info %08lx\n", base));
		lp = (uint32 *)(ROMBaseHost + base - 0x14);
		lp[0x00 >> 2] = htonl(ADDR_MAP_PATCH_SPACE - (base - 0x14));	// AddrMap link (mechanism, all paths)
			if (heavy_newworld_identity) {
			// #281/#340: HEAVY unconditionally restores the AUTHENTIC
			// pre-patch UniversalInfo (identity 0x3035 / gestaltMachineType 400),
			// measured from a decompressed un-patched 9.0.1 ROM (record @ guest
			// 0x5000e184). The decisive field is +0x1c bit 30 (merge-enable):
			// authentic SET lets the ROM's HardwareInit ProductInfo merge run;
			// the legacy non-HEAVY path below CLEARS it, stranding ExtValid1 at the static
			// value with the pre-USB ADB callback bit clear -> resume-to-0 ->
			// dsChkErr=5 park at 0x500047ae. +0x28 stays the AUTHENTIC static
				// 0x00040061 -- the callback capability bits are DERIVED by HardwareInit
				// (#281 part 2), never poked from QEMU's 0x0784886f word (forge-guard).
				// #340 retired all eight fields through isolated A/Bs before consolidating
				// this gate-free HEAVY path. Non-HEAVY remains byte-compatible below.
			lp[0x10 >> 2] = htonl(0x48007f1a);	// authentic BoxFlag
			lp[0x14 >> 2] = htonl(0x3fff0400);	// authentic signature (v0)
			lp[0x18 >> 2] = htonl(0x00000000);	// authentic
			lp[0x1c >> 2] = htonl(0x40000000);	// authentic merge flags (bit 30 SET)
			lp[0x24 >> 2] = htonl(0xc001bf00);	// authentic ExtValid0
			lp[0x28 >> 2] = htonl(0x00040061);	// authentic ExtValid1 (static)
			lp[0x58 >> 2] = htonl(0x30350000);	// authentic machine key 0x3035
			lp[0x60 >> 2] = htonl(0x00000190);	// authentic gestaltMachineType = 400
			fprintf(stderr, "[NW-UNIVINFO] authentic 0x3035/gestalt-400; +0x1c bit30 SET (HardwareInit merge enabled)\n");
			} else {
			{
				if (MachineEnvFlag("NS_NW_MODEL")) {
					lp[0x10 >> 2] = htonl(0xcc009611);	// BoxFlag byte = 0x96 → $0CB2:$0CB3 = 0x0196 = 406
					lp[0x60 >> 2] = htonl(0x00000196);	// gestaltMachineType = 406
					fprintf(stderr, "[NW-MODEL] UniversalInfo BoxFlag=0x96 + gestaltMachineType=406\n");
			} else {
				lp[0x10 >> 2] = htonl(0xcc003d11);	// PowerMac 9500 UniversalInfo
				lp[0x60 >> 2] = htonl(0x0000003d);
				}
			}
			lp[0x14 >> 2] = htonl(0x3fff0401);
			lp[0x18 >> 2] = htonl(0x0300001c);
		/* #287 BISECT (NS_M18_NW_MERGE_ONLY, default-OFF): set ONLY +0x1c bit 30 --
		 * the HardwareInit ProductInfo merge-enable -- and keep every other fake-9500
		 * field exactly as-is.
		 *
		 * HISTORICAL WHY: the former bulk identity selector flipped EIGHT fields at once (BoxFlag, signature,
		 * +0x18, merge flags, ExtValid0/1, machine key, gestalt) plus the powermac_id.
		 * MEASURED: that regresses the boot from program_max=8 to 0 -- the authentic
		 * IDENTITY breaks dependents of ours that key on the fake 9500 (0x3020 / 0x3d).
		 * But identity is not what we need: the only field that gates the merge is
		 * +0x1c bit 30. This separates the two so we can ask the one question that
		 * matters -- does enabling the merge, ALONE, help or hurt?
		 *
		 * The fake value 0x000108c4 has bit 30 (0x40000000) CLEAR. OR it in and change
		 * nothing else.
		 *
		 * OUTCOMES:
		 *   merge on + boot survives -> we get the real producer without the identity
		 *     churn; this becomes the faithful path and #287 proceeds on it.
		 *   merge on + boot still regresses -> the merge itself is STARVED (it now runs
		 *     and finds nothing), which means #288's provisioning must land BEFORE any
		 *     identity work -- i.e. our stage order is backwards.
		 * Either answer is decisive and costs one boot.
		 *
		 * POKE-LEDGER: DIAGNOSTIC/BISECT, default-OFF. Not a fix -- it is one bit of an
		 * existing patch of ours, flipped to isolate a variable. */
			if (MachineEnvFlag("NS_M18_NW_MERGE_ONLY")) {
				lp[0x1c >> 2] = htonl(0x000108c4 | 0x40000000);
			fprintf(stderr, "[NW-MERGE-ONLY] +0x1c = 0x400108c4 (bit30 SET: HardwareInit "
			        "merge ENABLED; all other fake-9500 fields UNCHANGED) [#287 bisect]\n");
		} else {
			lp[0x1c >> 2] = htonl(0x000108c4);
		}
			lp[0x24 >> 2] = htonl(0xc301bf26);
		/* Diagnostic A/B for ProductInfo.ExtValid1, copied naturally to
		 * UnivROMFlags1 ($2408).
		 * The legacy value describes the PowerMac-9500-compatible machine above.
		 * A working mac99/Core99 boot instead selects an OF-built ProductInfo with
		 * ExtValid1=0x0784886f; bit 58 drives the ROM's pre-USB ADB callback install.
		 * Keep this broad discriminator default-OFF. The faithful producer is the
		 * HardwareInit-built ProductInfo published via NKHWInfo.UI table base; this
		 * override only proves the downstream flag/callback chain. */
		/* NS_M18_UI_USB_FEATURE (default-OFF; #101/#194 null-UPP rung).
		 * Set ExtValid1 bit 58 = USB-PRESENT (0x04000000) on the fake-9500 base
		 * 0x00000861, KEEPING the fake-9500 identity (machine key/gestalt at
		 * lp[0x58]=0x30200000 UNCHANGED) so nothing that keys on 0x3020/0x3d
		 * regresses (program_max stays 8; the former bulk selector's identity flip
		 * regresses to program_max=0 -- decoupled here).
		 *
		 * FAITHFULNESS (DERIVED, not copied): bit 58 is TRUE for OUR machine
		 * definition -- our OF-CI publishes a `usb` node (openfirmware_ci.cpp;
		 * MacOS.elf HandleSpecialNode case 19 sets 0x04000000 = bit 58) and we
		 * model the OHCI (NS_M18_DEV_USB, dev_usb_ohci.cpp). USB-PRESENT is real
		 * for us; the borrowed pre-USB fake-9500 record having it CLEAR is the
		 * artifact this corrects. We do NOT copy mac99's 0x0784886f (a different
		 * machine's whole feature word -- forge-guard, see comment above), and we
		 * do NOT poke $2408 or ExpandMem+0x294. StartBoot publishes this ExtValid1
		 * to $2408; the ROM keyboard initializer (0x5002b6c2 btst.b #2,$2408 ->
		 * 0x5002b6ca) then installs the USBShimKeyboard callback at
		 * ExpandMem+0x294, clearing the dsChkErr=5 null-UPP park 0x500047b0.
		 * Measured chain: agent-memory s305_null_vector_poke_audit; installer
		 * disasm 2026-07-13-101-parcel-attach-recon-residue.md:250-256.
		 *
		 * Ladder aid (diagnostic): a hex value >1 in the env overrides ExtValid1
		 * (e.g. the merge-derived superset 0x04048861) to A/B the MINIMAL value
		 * that installs the callback -- still identity-preserving (lp[0x58]
		 * untouched). "1" uses the bit-58-only default. */
			if (MachineEnvFlag("NS_M18_UI_USB_FEATURE")) {
			uint32 ev1 = 0x00000861u | 0x04000000u;   /* fake-9500 base + bit 58 */
			const char *uv = getenv("NS_M18_UI_USB_FEATURE");
			if (uv && *uv) { unsigned long v = strtoul(uv, NULL, 0); if (v > 1) ev1 = (uint32)v; }
			lp[0x28 >> 2] = htonl(ev1);
			fprintf(stderr, "[NW-UI-USB] ExtValid1=0x%08x (bit58 USB-PRESENT set; fake-9500 identity kept)\n", ev1);
		} else if (MachineEnvFlag("NS_M18_UI_CORE99_FLAGS")) {
			lp[0x28 >> 2] = htonl(0x0784886f);
			fprintf(stderr, "[NW-UI] Core99 ProductInfo.ExtValid1=0x0784886f\n");
		} else {
			lp[0x28 >> 2] = htonl(0x00000861);
		}
			lp[0x58 >> 2] = htonl(0x30200000);
		}
		} else fprintf(stderr, "[ROMPATCH] SKIP universal_info (absent in parcels)\n");
	} else if (ROMType == ROMTYPE_ZANZIBAR) {
		base = 0x12b70;
		lp = (uint32 *)(ROMBaseHost + base - 0x14);
		lp[0x00 >> 2] = htonl(ADDR_MAP_PATCH_SPACE - (base - 0x14));
		lp[0x10 >> 2] = htonl(0xcc003d11);		// Make it like the PowerMac 9500 UniversalInfo
		lp[0x14 >> 2] = htonl(0x3fff0401);
		lp[0x18 >> 2] = htonl(0x0300001c);
		lp[0x1c >> 2] = htonl(0x000108c4);
		lp[0x24 >> 2] = htonl(0xc301bf26);
		lp[0x28 >> 2] = htonl(0x00000861);
		lp[0x58 >> 2] = htonl(0x30200000);
		lp[0x60 >> 2] = htonl(0x0000003d);
	} else if (ROMType == ROMTYPE_GOSSAMER) {
		base = 0x12d20;
		lp = (uint32 *)(ROMBaseHost + base - 0x14);
		lp[0x00 >> 2] = htonl(ADDR_MAP_PATCH_SPACE - (base - 0x14));
		lp[0x10 >> 2] = htonl(0xcc003d11);		// Make it like the PowerMac 9500 UniversalInfo
		lp[0x14 >> 2] = htonl(0x3fff0401);
		lp[0x18 >> 2] = htonl(0x0300001c);
		lp[0x1c >> 2] = htonl(0x000108c4);
		lp[0x24 >> 2] = htonl(0xc301bf26);
		lp[0x28 >> 2] = htonl(0x00000861);
		lp[0x58 >> 2] = htonl(0x30410000);
		// NS_NW_MODEL: present gestaltMachineType 406 (0x196) — the universal NewWorld
		// machine type — so Mac OS 9.2's startup disk check accepts this ROM.
		// Default: 0x3d (PowerMac 9500 era). 406 = all NewWorld Macs (B&W G3+).
		lp[0x60 >> 2] = htonl(0x0000003d);
	}

	// Construct AddrMap for NewWorld ROM
	if (ROMType == ROMTYPE_NEWWORLD || ROMType == ROMTYPE_ZANZIBAR || ROMType == ROMTYPE_GOSSAMER) {
		lp = (uint32 *)(ROMBaseHost + ADDR_MAP_PATCH_SPACE);
		memset(lp - 10, 0, 0x128);
		lp[-10] = htonl(0x0300001c);
		lp[-9] = htonl(0x000108c4);
		lp[-4] = htonl(0x00300000);
		lp[-2] = htonl(0x11010000);
		lp[-1] = htonl(0xf8000000);
		lp[0] = htonl(0xffc00000);
		lp[2] = htonl(0xf3016000);
		lp[3] = htonl(0xf3012000);
		lp[4] = htonl(0xf3012000);
		lp[24] = htonl(0xf3018000);
		lp[25] = htonl(0xf3010000);
		lp[34] = htonl(0xf3011000);
		lp[38] = htonl(0xf3015000);
		lp[39] = htonl(0xf3014000);
		lp[43] = htonl(0xf3000000);
		lp[48] = htonl(0xf8000000);
	}

	// Don't initialize VIA (via Universal)
	// M6a Wave 2 #4 (ROM-PATCH-AUDIT via_init cluster, was RETIRE@M3): retired
	// early on the fidelity profile. The audit's SPIKE-S3 note anticipated exactly
	// this trigger — "if the boot-time VIA init matters, the via_init cluster moves
	// to RETIRE@M1" — and the 68k boot's ~135k reads/s VIA poll spin demonstrates
	// it now matters: the spin may depend on init-programmed VIA state these skip
	// patches prevent from ever being written. The recon (M6A-WAVE2-SHIM-RECON.md
	// queue #4) verified the init's register offsets all land inside the via6522
	// model region (base 0xf3016000, +0x2000). Paravirtual keeps the skips.
	// Same idiom as scc_init: searches still run (find/skip telemetry stays
	// consistent), only the patching is gated.
	if (MachineProfileIsNewWorld()) {
		fprintf(stderr, "[M6a] via_init/via_init2/via_init3 ROM patches retired (newworld profile): "
		        "guest boot-time VIA init will run against the via6522 model\n");
	}
	static const uint8 via_init_dat[] = {0x08, 0x00, 0x00, 0x02, 0x67, 0x00, 0x00, 0x2c, 0x24, 0x68, 0x00, 0x08};
	base = find_rom_data(0xe000, 0x15000, via_init_dat, sizeof(via_init_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (MachineProfileIsNewWorld()) {
	// retired ([M6a] line above)
	} else if (base) {
	D(bug("via_init %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base + 4);
	*wp = htons(0x6000);			// bra
	} else fprintf(stderr, "[ROMPATCH] SKIP via_init (absent in parcels)\n");

	static const uint8 via_init2_dat[] = {0x24, 0x68, 0x00, 0x08, 0x00, 0x12, 0x00, 0x30, 0x4e, 0x71};
	base = find_rom_data(0xa000, 0x10000, via_init2_dat, sizeof(via_init2_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (MachineProfileIsNewWorld()) {
	// retired ([M6a] line above)
	} else if (base) {
	D(bug("via_init2 %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp = htons(0x4ed6);			// jmp	(a6)
	} else fprintf(stderr, "[ROMPATCH] SKIP via_init2 (absent in parcels)\n");

	static const uint8 via_init3_dat[] = {0x22, 0x68, 0x00, 0x08, 0x28, 0x3c, 0x20, 0x00, 0x01, 0x00};
	base = find_rom_data(0xa000, 0x10000, via_init3_dat, sizeof(via_init3_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (MachineProfileIsNewWorld()) {
	// retired ([M6a] line above)
	} else if (base) {
	D(bug("via_init3 %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp = htons(0x4ed6);			// jmp	(a6)
	} else fprintf(stderr, "[ROMPATCH] SKIP via_init3 (absent in parcels)\n");

	// Don't RunDiags, get BootGlobs pointer directly
	if (ROMType == ROMTYPE_NEWWORLD) {
		static const uint8 run_diags_dat[] = {0x60, 0xff, 0x00, 0x0c};
		base = find_rom_data(0x110, 0x128, run_diags_dat, sizeof(run_diags_dat));
		bool run_diags_parcels_alt = false;
		if (base == 0 && g_rom_904_lenient) {
			const std::vector<uint32_t> early =
				rom_compat_find_early_run_diags_calls(ROMBaseHost, 0xb0, 0x130);
			if (early.size() == 1) {
				// Replace the second complete BRA.L, never marker-8 inside the first.
				base = early[0] + 10;
				fprintf(stderr, "[ROMPATCH] parcels: run_diags via early two-BRA.L schema at %08lx\n",
				        (unsigned long)base);
			} else {
				// Later parcels: the moveq/move.l pair follows BRA.L + movea.l.
				static const uint8 run_diags_alt[] = {0x74, 0x00, 0x2f, 0x0e};
				base = find_rom_data(0xd0, 0xf0, run_diags_alt, sizeof(run_diags_alt));
				if (base) {
					base -= 8;
					run_diags_parcels_alt = true;
					fprintf(stderr, "[ROMPATCH] parcels: run_diags via later adjacent-clobber pattern, BRA.L at %08lx\n", (unsigned long)base);
				}
			}
		}
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("run_diags %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base);
		*wp++ = htons(0x4df9);			// lea	xxx,a6
		{
			// #324 H-mem carve (NS_M18_NK_MEM_CARVE — DEFAULT-ON for NewWorld since #338; opt-out "=0"): lower the BootGlobs
			// base by the NK top-of-RAM reserve so the 68k sizer's MemTop (= a4+0x1c)
			// drops below the live NK pool. MUST stay in lockstep with main.cpp
			// BootGlobsAddr and the glue NKSystemInfo carve; all three read the one
			// reserve from NewWorldNkReserveBytes() (#1665). See recon §9 / #324.
			const NewWorldMemoryBounds memory_bounds = NewWorldMemoryBoundsFor(
				RAMBase, RAMSize, MachineFrontierGate("NS_M18_NK_MEM_CARVE"));
			const uint32 nk_bg = memory_bounds.usable_top - 0x1c;
			*wp++ = htons(nk_bg >> 16);
			*wp = htons(nk_bg & 0xffff);
		}
		// [M6a Wave-2 #3] Parcels boot-code layout (M6A-WAVE2-SHIM-RECON.md queue row 3,
		// confirmed by static RE of /tmp/rom901.bin @0xd2-0x104): the BRA.L we just replaced
		// is followed at base+6 by `movea.l (a7),a6` (0x2C57) — RunDiags' contract there is
		// "BootGlobs at (a7)", so with RunDiags skipped it reloads a6 from zeroed low RAM
		// ([0x2600] = 0), clobbering the lea above. The 0 then flows: pushed at 0xe0,
		// re-read at 0xfa (`movea.l 0xc(a7),a6`), and the BootGlobs movem at 0xfe
		// (`movem.l d0-d1/d3-d4,-0x5a(a6)`) wild-writes ea=0xffffffa6 (the post-Hnfo crash,
		// pc=0x50468910). NOP the clobber so the lea's BootGlobs pointer survives.
		if (run_diags_parcels_alt) {
			wp = (uint16 *)(ROMBaseHost + base + 6);
			if (ntohs(*wp) == 0x2c57) {		// movea.l (a7),a6
				*wp = htons(M68K_NOP);
				fprintf(stderr, "[ROMPATCH] parcels: run_diags a6-clobber (movea.l (a7),a6) NOPed at %08lx\n", (unsigned long)(base + 6));
			} else
				fprintf(stderr, "[ROMPATCH] WARNING: run_diags alt layout mismatch at %08lx (expected 0x2c57, got %04x) — a6 clobber NOT patched\n", (unsigned long)(base + 6), ntohs(*wp));
		}
		} else fprintf(stderr, "[ROMPATCH] SKIP run_diags (absent in 9.0.4; sets 68k stack — boot likely needs this)\n");
	} else {
		static const uint8 run_diags_dat[] = {0x74, 0x00, 0x2f, 0x0e};
		base = find_rom_data(0xd0, 0xf0, run_diags_dat, sizeof(run_diags_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("run_diags %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base - 6);
		*wp++ = htons(0x4df9);			// lea	xxx,a6
		{
			// #324 H-mem carve (NS_M18_NK_MEM_CARVE — DEFAULT-ON for NewWorld since #338; opt-out "=0"): lower the BootGlobs
			// base by the NK top-of-RAM reserve so the 68k sizer's MemTop (= a4+0x1c)
			// drops below the live NK pool. MUST stay in lockstep with main.cpp
			// BootGlobsAddr and the glue NKSystemInfo carve; all three read the one
			// reserve from NewWorldNkReserveBytes() (#1665). See recon §9 / #324.
			const NewWorldMemoryBounds memory_bounds = NewWorldMemoryBoundsFor(
				RAMBase, RAMSize, MachineFrontierGate("NS_M18_NK_MEM_CARVE"));
			const uint32 nk_bg = memory_bounds.usable_top - 0x1c;
			*wp++ = htons(nk_bg >> 16);
			*wp = htons(nk_bg & 0xffff);
		}
		} else fprintf(stderr, "[ROMPATCH] SKIP run_diags (absent in parcels)\n");
	}

	// Replace NVRAM routines
	static const uint8 nvram1_dat[] = {0x48, 0xe7, 0x01, 0x0e, 0x24, 0x68, 0x00, 0x08, 0x08, 0x83, 0x00, 0x1f};
	base = find_rom_data(0x7000, 0xc000, nvram1_dat, sizeof(nvram1_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base && ROMType == ROMTYPE_NEWWORLD) {
	// FALSE-POSITIVE GUARD (verified 2026-06-19, two-method: QEMU-authoritative isolation
	// diff + clincher boot). The 12-byte nvram1 movem prologue is NOT unique on the 9.0.1
	// parcels ROM: it also begins the SANE software-FP method at 0x500075d0 (== the FP
	// dispatch vtable_base+0x2c / ftentox). On parcels that method is the FIRST/only match
	// in [0x7000,0xc000] (no real NVRAM routine with this prologue exists in this ROM), so
	// the patch would overwrite ftentox's head with EMUL_OP_XPRAM1 (0xfe44)+RTS = fe444e75.
	// The arena 68LC040 emulator then decodes 0xfe44 as a real ftentox -> F-line trap to
	// 68k vec 11 -> halt at StartInit's FP-presence-detect (the long "step-6" wall). Skip
	// nvram1 on NewWorld; OldWorld is unaffected (its real NVRAM routine still matches, and
	// its SANE method lives at a different offset outside this prologue collision).
	D(bug("nvram1 skipped on newworld (false-positive on SANE FP method @%08lx)\n", (unsigned long)base));
	} else if (base) {
	D(bug("nvram1 %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(M68K_EMUL_OP_XPRAM1);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP nvram1 (absent in parcels)\n");

	if (ROMType == ROMTYPE_NEWWORLD) {
		static const uint8 nvram2_dat[] = {0x48, 0xe7, 0x1c, 0xe0, 0x4f, 0xef, 0xff, 0xb4};
		base = find_rom_data(0xa000, 0xd000, nvram2_dat, sizeof(nvram2_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("nvram2 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base);
		*wp++ = htons(M68K_EMUL_OP_XPRAM2);
		*wp = htons(0x4ed3);			// jmp	(a3)
		} else fprintf(stderr, "[ROMPATCH] SKIP nvram2 (absent in parcels)\n");

		static const uint8 nvram3_dat[] = {0x48, 0xe7, 0xdc, 0xe0, 0x4f, 0xef, 0xff, 0xb4};
		base = find_rom_data(0xa000, 0xd000, nvram3_dat, sizeof(nvram3_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("nvram3 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base);
		*wp++ = htons(M68K_EMUL_OP_XPRAM3);
		*wp = htons(0x4ed3);			// jmp	(a3)
		} else fprintf(stderr, "[ROMPATCH] SKIP nvram3 (absent in parcels)\n");

		static const uint8 nvram4_dat[] = {0x4e, 0x56, 0xff, 0xa8, 0x48, 0xe7, 0x1f, 0x38, 0x16, 0x2e, 0x00, 0x13};
		base = find_rom_data(0xa000, 0xd000, nvram4_dat, sizeof(nvram4_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("nvram4 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base + 16);
		*wp++ = htons(0x1a2e);			// move.b	($000f,a6),d5
		*wp++ = htons(0x000f);
		*wp++ = htons(M68K_EMUL_OP_NVRAM3);
		*wp++ = htons(0x4cee);			// movem.l	($ff88,a6),d3-d7/a2-a4
		*wp++ = htons(0x1cf8);
		*wp++ = htons(0xff88);
		*wp++ = htons(0x4e5e);			// unlk	a6
		*wp = htons(M68K_RTS);
		} else fprintf(stderr, "[ROMPATCH] SKIP nvram4 (absent in parcels)\n");

		static const uint8 nvram5_dat[] = {0x0c, 0x80, 0x03, 0x00, 0x00, 0x00, 0x66, 0x0a, 0x70, 0x00, 0x21, 0xf8, 0x02, 0x0c, 0x01, 0xe4};
		base = find_rom_data(0xa000, 0xd000, nvram5_dat, sizeof(nvram5_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("nvram5 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base + 6);
		*wp = htons(M68K_NOP);
		} else fprintf(stderr, "[ROMPATCH] SKIP nvram5 (absent in parcels)\n");

		static const uint8 nvram6_dat[] = {0x2f, 0x0a, 0x24, 0x48, 0x4f, 0xef, 0xff, 0xa0, 0x20, 0x0f};
		base = find_rom_data(0x9000, 0xb000, nvram6_dat, sizeof(nvram6_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("nvram6 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base);
		*wp++ = htons(0x7000);			// moveq	#0,d0
		*wp++ = htons(0x2080);			// move.l	d0,(a0)
		*wp++ = htons(0x4228);			// clr.b	4(a0)
		*wp++ = htons(0x0004);
		*wp = htons(M68K_RTS);
		} else fprintf(stderr, "[ROMPATCH] SKIP nvram6 (absent in parcels)\n");

		static const uint8 nvram7_dat[] = {0x42, 0x2a, 0x00, 0x04, 0x4f, 0xef, 0x00, 0x60, 0x24, 0x5f, 0x4e, 0x75, 0x4f, 0xef, 0xff, 0xa0, 0x20, 0x0f};
		base = find_rom_data(0x9000, 0xb000, nvram7_dat, sizeof(nvram7_dat));
		if (base) {
			D(bug("nvram7 %08lx\n", base));
			wp = (uint16 *)(ROMBaseHost + base + 12);
			*wp = htons(M68K_RTS);
		}
	} else {
		static const uint8 nvram2_dat[] = {0x4e, 0xd6, 0x06, 0x41, 0x13, 0x00};
		base = find_rom_data(0x7000, 0xb000, nvram2_dat, sizeof(nvram2_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("nvram2 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base + 2);
		*wp++ = htons(M68K_EMUL_OP_XPRAM2);
		*wp = htons(0x4ed3);			// jmp	(a3)
		} else fprintf(stderr, "[ROMPATCH] SKIP nvram2 (absent in parcels)\n");

		static const uint8 nvram3_dat[] = {0x4e, 0xd3, 0x06, 0x41, 0x13, 0x00};
		base = find_rom_data(0x7000, 0xb000, nvram3_dat, sizeof(nvram3_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("nvram3 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base + 2);
		*wp++ = htons(M68K_EMUL_OP_XPRAM3);
		*wp = htons(0x4ed3);			// jmp	(a3)
		} else fprintf(stderr, "[ROMPATCH] SKIP nvram3 (absent in parcels)\n");

		static const uint32 nvram4_loc[] = {0x582f0, 0xa0a0, 0x7e50, 0xa1d0, 0x538d0, 0};
		wp = (uint16 *)(ROMBaseHost + nvram4_loc[ROMType]);
		*wp++ = htons(0x202f);			// move.l	4(sp),d0
		*wp++ = htons(0x0004);
		*wp++ = htons(M68K_EMUL_OP_NVRAM1);
		if (ROMType == ROMTYPE_ZANZIBAR || ROMType == ROMTYPE_GAZELLE)
			*wp = htons(M68K_RTS);
		else {
			*wp++ = htons(0x1f40);			// move.b	d0,8(sp)
			*wp++ = htons(0x0008);
			*wp++ = htons(0x4e74);			// rtd	#4
			*wp = htons(0x0004);
		}

		static const uint32 nvram5_loc[] = {0x58460, 0xa0f0, 0x7f40, 0xa220, 0x53a20, 0};
		wp = (uint16 *)(ROMBaseHost + nvram5_loc[ROMType]);
		if (ROMType == ROMTYPE_ZANZIBAR || ROMType == ROMTYPE_GAZELLE) {
			*wp++ = htons(0x202f);			// move.l	4(sp),d0
			*wp++ = htons(0x0004);
			*wp++ = htons(0x122f);			// move.b	11(sp),d1
			*wp++ = htons(0x000b);
			*wp++ = htons(M68K_EMUL_OP_NVRAM2);
			*wp = htons(M68K_RTS);
		} else {
			*wp++ = htons(0x202f);			// move.l	6(sp),d0
			*wp++ = htons(0x0006);
			*wp++ = htons(0x122f);			// move.b	4(sp),d1
			*wp++ = htons(0x0004);
			*wp++ = htons(M68K_EMUL_OP_NVRAM2);
			*wp++ = htons(0x4e74);			// rtd	#6
			*wp = htons(0x0006);
		}
	}

	// ============================================================================
	// HEAVY / NewWorld EmulOp service-layer ROUTE  (decision: 2026-06-19)
	// ----------------------------------------------------------------------------
	// SheepShaver installs F-line EmulOps (0xfe40..0xfe43+OP_MAX) over the genuine
	// Mac-OS service routines patched below (FIX_MEMTOP, FIX_MEMSIZE, XPRAM/NVRAM,
	// NAME_REGISTRY, RESET, SCSI, SONY/DISK/CDROM/INSTALL_DRIVERS/INSTIME/ADBOP...).
	// The LIGHT/classic path intercepts these EmulOps in EmulOp_Handler. The HEAVY
	// path runs the REAL 68LC040 DR emulator, which F-line-TRAPS them -> 68k vec 11
	// -> clean-halt (first hit: FIX_MEMTOP @68k 0x5000012c).
	//
	// ROUTE WE TOOK (I, 2026-06-19): ACCURACY. Retire these EmulOp patches on
	// NewWorld ONE-BY-ONE (same pattern as the scc/via/cuda/adb/time "RETIRE@M1"
	// guards below) and run the REAL ROM routines against real machine infra.
	// DEFERRED ALTERNATIVE (documented fallback): a single vec-11 F-line ->
	// EmulOp_Handler bridge in HEAVY that reuses the LIGHT HLE (bounded, clears all
	// ~13 at once). We may fall back to it per-service if a given one needs a large
	// infra phase. Full decision + RE trail:
	//   docs/archive/2026-06/newsheep/FINDINGS-step6-fp-presence-detect.md
	//   docs/newworld-boot/heavy-68k-dr-sequence.md  ("Current wall")
	//   memory: newsheep_emulop_service_layer_decision
	// ============================================================================

	// Fix MemTop/BootGlobs during system startup
	static const uint8 mem_top_dat[] = {0x2c, 0x6c, 0xff, 0xec, 0x2a, 0x4c, 0xdb, 0xec, 0xff, 0xf4};
	base = find_rom_data(0x120, 0x180, mem_top_dat, sizeof(mem_top_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base && MachineProfileIsNewWorld()) {
	// EmulOp service-layer route (see the route anchor above): retire FIX_MEMTOP on
	// the NewWorld/HEAVY profile so the REAL ROM MemTop/BootGlobs routine runs. Its
	// a4-relative inputs (a4 = 0x1fffffe4) are the firmware-handoff block we populate
	// (commit ffca8a93), so gate-off ALONE suffices -- no extra seeding. Verified
	// bounded 2026-06-19: the real routine runs to completion and the 68k advances far
	// past 0x12c. Classic profile keeps the patch (no regression).
	fprintf(stderr, "[M1] FIX_MEMTOP ROM patch retired (newworld profile): real MemTop/BootGlobs routine @%06lx runs\n", (unsigned long)base);

	// NewWorld relocation adapter for the real ROM RAM sizer. The ROM sums bank sizes,
	// which yields a top only when RAM starts at physical zero; NewSheep deliberately maps
	// RAM at RAMBase. Read the authoritative usable top already authored in BootGlobs
	// instead. This is a mandatory machine invariant, not an A/B intervention.
	if (MachineProfileIsNewWorld()) {
		wp = (uint16 *)(ROMBaseHost + base);
		*wp++ = htons(0x4dec);   // lea  0x1c(a4),a6   (was movea.l -$14(a4),a6 = 2c6c ffec)
		*wp   = htons(0x001c);   // a6 = BootGlobs+0x1c = NewWorld usable_top = MemTop
		fprintf(stderr, "[M1] FIX_MEMTOP relocation adapter @%06lx: "
		        "a6 = lea 0x1c(a4) [= BootGlobs+0x1c = usable_top]\n", (unsigned long)base);
	}
	} else if (base) {
	D(bug("mem_top %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(M68K_EMUL_OP_FIX_MEMTOP);
	*wp = htons(M68K_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP mem_top (absent in parcels)\n");

	// Don't initialize SCC (via 0x1ac)
	// M1 (ROM-PATCH-AUDIT: scc_init RETIRE@M1): on the fidelity profile the guest's
	// own SCC init must run and reach the SCC 8530 model through the bus - the patch
	// would make the device model dead code. Paravirtual keeps the patch.
	// MachineUsesMMIOBus() is deliberately NOT the gate: the NS_MMIO_BUS third config
	// is still paravirtual and the rest of the paravirtual patch set expects the
	// patched init - only the full fidelity (newworld) profile retires it.
	static const uint8 scc_init_caller_dat[] = {0x21, 0xce, 0x01, 0x08, 0x22, 0x78, 0x0d, 0xd8};
	base = find_rom_data(0x180, 0x1f0, scc_init_caller_dat, sizeof(scc_init_caller_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (MachineProfileIsNewWorld()) {
	fprintf(stderr, "[M1] scc_init ROM patch retired (newworld profile): guest SCC init will run\n");
	} else if (base) {
	D(bug("scc_init_caller %08lx\n", base + 12));
	wp = (uint16 *)(ROMBaseHost + base + 12);
	loc = ntohs(wp[1]) + ((uintptr)wp - (uintptr)ROMBaseHost) + 2;
	static const uint8 scc_init_dat[] = {0x20, 0x78, 0x01, 0xdc, 0x22, 0x78, 0x01, 0xd8};
	if ((base = find_rom_data(loc, loc + 0x80, scc_init_dat, sizeof(scc_init_dat))) == 0) return false;
	D(bug("scc_init %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(M68K_EMUL_OP_RESET);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP scc_init (absent in parcels)\n");

	// NS_COMPAT_92X: SCC serial monitor patches — REMOVED (non-working).
	// Five patches tried (bset NOP, read bypass, write bypass, table init skip, tst NOP)
	// all treated symptoms of the serial debug monitor stall, not the root cause.
	// The serial monitor is a ROM debugger entered via an exception/trap path;
	// the fix must address WHY 9.2.1 enters it (8.6 never does). See
	// docs/planning/sheepshaver-research/SYSTEM-BOOT-GATES.md §5.

	// Don't EnableExtCache (via 0x1f6) and don't DisableIntSources(via 0x1fc)
	static const uint8 ext_cache_dat[] = {0x4e, 0x7b, 0x00, 0x02};
	base = find_rom_data(0x1d0, 0x230, ext_cache_dat, sizeof(ext_cache_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("ext_cache %08lx\n", base));
	loc = ReadMacInt32(ROMBase + base + 6);
	wp = (uint16 *)(ROMBaseHost + loc + base + 6);
	*wp = htons(M68K_RTS);
	loc = ReadMacInt32(ROMBase + base + 12);
	wp = (uint16 *)(ROMBaseHost + loc + base + 12);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP ext_cache (absent in parcels)\n");

	// Fake CPU speed test (SetupTimeK)
	static const uint8 timek_dat[] = {0x0c, 0x38, 0x00, 0x04, 0x01, 0x2f, 0x6d, 0x3c};
	base = find_rom_data(0x400, 0x500, timek_dat, sizeof(timek_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("timek %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(0x31fc);			// move.w	#xxx,TimeDBRA
	*wp++ = htons(100);
	*wp++ = htons(0x0d00);
	*wp++ = htons(0x31fc);			// move.w	#xxx,TimeSCCDBRA
	*wp++ = htons(100);
	*wp++ = htons(0x0d02);
	*wp++ = htons(0x31fc);			// move.w	#xxx,TimeSCSIDBRA
	*wp++ = htons(100);
	*wp++ = htons(0x0b24);
	*wp++ = htons(0x31fc);			// move.w	#xxx,TimeRAMDBRA
	*wp++ = htons(100);
	*wp++ = htons(0x0cea);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP timek (absent in parcels)\n");

	// Relocate jump tables ($2000..)
	static const uint8 jump_tab_dat[] = {0x41, 0xfa, 0x00, 0x0e, 0x21, 0xc8, 0x20, 0x10, 0x4e, 0x75};
	base = find_rom_data(0x3000, 0x6000, jump_tab_dat, sizeof(jump_tab_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("jump_tab %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base + 16);
	for (;;) {
		D(bug(" %08lx\n", (uintptr)lp - (uintptr)ROMBaseHost));
		while ((ntohl(*lp) & 0xff000000) == 0xff000000) {
			*lp = htonl((ntohl(*lp) & (ROM_SIZE-1)) + ROMBase);
			lp++;
		}
		while (!ntohl(*lp)) lp++;
		if (ntohl(*lp) != 0x41fa000e)
			break;
		lp += 4;
	}
	} else fprintf(stderr, "[ROMPATCH] SKIP jump_tab (absent in parcels)\n");

	// Create SysZone at start of Mac RAM (SetSysAppZone, via 0x22a)
	static const uint8 sys_zone_dat[] = {0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x40, 0x00};
	base = find_rom_data(0x600, 0x900, sys_zone_dat, sizeof(sys_zone_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("sys_zone %08lx\n", base));
	lp = (uint32 *)(ROMBaseHost + base);
	const uint32 sys_zone_base = rom_compat_system_zone_base(RAMBase);
	*lp++ = htonl(sys_zone_base);
	*lp = htonl(sys_zone_base + 0x1800);
	} else fprintf(stderr, "[ROMPATCH] SKIP sys_zone (absent in parcels)\n");

	// Set boot stack at RAMBase+4MB and fix logical/physical RAM size (CompBootStack)
	// The RAM size fix must be done after InitMemMgr!
	static const uint8 boot_stack_dat[] = {0x08, 0x38, 0x00, 0x06, 0x24, 0x0b};
	base = find_rom_data(0x580, 0x800, boot_stack_dat, sizeof(boot_stack_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base && MachineProfileIsNewWorld()) {
	// ROUTE TAKEN 2026-06-19 (revised): retiring FIX_MEMSIZE/CompBootStack so the REAL
	// routine runs is NOT bounded on its own -- CompBootStack computes the boot stack as
	// midpoint([$10c] BufPtr, [$2a6] heap base); the heap base comes from _InitZone (a019
	// @0x678), an input with NO correct producer on HEAVY, so the midpoint underflows to
	// A7=0x8fffec00 (unmapped) -> the next A-trap's frame push faults at PPC 0x6806d7cc.
	// The earlier "verified bounded (gate-off advances past 0x600)" was a false positive
	// (it advanced the PC but fed garbage downstream -- runs != correct). Full chain +
	// the accuracy alternative: docs/archive/2026-07/planning/newsheep/ACCURACY-MEMORY-CONFIG-LAYER.md.
	// per requirements (2026-06-19): clear this wall via the Option-A bridge direction, then bridge
	// the rest of the memory/machine-config cluster. The patch forced CompBootStack to return
	// a mapped stack (RAMBase+4MB) and rts, WITHOUT the FIX_MEMSIZE EmulOp (HEAVY's DR
	// F-line-traps EmulOps -> that would just move the wall), bypassing the broken midpoint.
	//
	// #276 T-5 (RETIRED default-OFF 2026-07-23): POKE #5 is REDUNDANT given #9 (surgical
	// MemTop=the BootGlobs-authored usable top). The relocation adapter keeps the *generic* A7 computations
	// mapped, which subsumes the 0x6806d7cc SP wall this patch was built for. RE-A/B'd on the
	// current milestone-5 tip (heavy-ata-aim-addbus + bootable ATA): with NS_M18_NO_BOOTSTACK_PATCH=1
	// the boot reaches the BYTE-IDENTICAL milestone-5 boot-screen VBL stall (dev-ata reads=576641,
	// terminal HOT-PC 0x680a51c0, dec_expiries=236, 0 SIGSEGV) — cleaner than the stale 2026-07-13
	// Phase-2 audit (which saw a spin-PC shift at the then-current #201 park). The frontier has
	// advanced past where #5 ever mattered. Default now RETIRES it (real routine runs); opt-in
	// NS_M18_BOOTSTACK_PATCH=1 restores the patch for A/B (only the milestone-5 HEAVY config was
	// A/B'd; the opt-in is the escape hatch for any untested NewWorld config).
	// Evidence: /tmp/ss-slots/slot0/runs/20260723-002847.70088 (baseline) vs 20260723-003112.70989 (off).
	const char *reBs = getenv("NS_M18_BOOTSTACK_PATCH");
	// Back-compat: honor the legacy opt-out as an explicit no-op (default is already retired).
	const char *noBs = getenv("NS_M18_NO_BOOTSTACK_PATCH");
	bool apply_bs = (reBs && *reBs && *reBs != '0') && !(noBs && *noBs && *noBs != '0');
	if (!apply_bs) {
	fprintf(stderr, "[M1] FIX_MEMSIZE/CompBootStack ROM patch RETIRED default-OFF (#276 T-5; #9 covers the SP wall): real routine @%06lx runs (opt-in NS_M18_BOOTSTACK_PATCH=1 to restore)\n", (unsigned long)base);
	} else {
		wp = (uint16 *)(ROMBaseHost + base);
		*wp++ = htons(0x207c);				// move.l	#RAMBase+0x3ffffe,a0
		*wp++ = htons((RAMBase + 0x3ffffe) >> 16);
		*wp++ = htons((RAMBase + 0x3ffffe) & 0xffff);
		*wp = htons(M68K_RTS);				// rts (no FIX_MEMSIZE EmulOp on HEAVY)
		fprintf(stderr, "[M1] CompBootStack HEAVY boot-stack patch @%06lx: a7=0x%08x (mapped, midpoint bypassed; NS_M18_BOOTSTACK_PATCH opt-in)\n",
		        (unsigned long)base, (unsigned)(RAMBase + 0x3ffffe));
	}
	} else if (base) {
	D(bug("boot_stack %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(0x207c);			// move.l	#RAMBase+0x3ffffe,a0
	*wp++ = htons((RAMBase + 0x3ffffe) >> 16);
	*wp++ = htons((RAMBase + 0x3ffffe) & 0xffff);
	*wp++ = htons(M68K_EMUL_OP_FIX_MEMSIZE);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP boot_stack (absent in parcels)\n");

	// Get PowerPC page size (InitVMemMgr, via 0x240)
	static const uint8 page_size_dat[] = {0x20, 0x30, 0x81, 0xf2, 0x5f, 0xff, 0xef, 0xd8, 0x00, 0x10};
	base = find_rom_data(0xb000, 0x12000, page_size_dat, sizeof(page_size_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("page_size %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(0x203c);			// move.l	#$1000,d0
	*wp++ = htons(0);
	*wp++ = htons(0x1000);
	*wp++ = htons(M68K_NOP);
	*wp = htons(M68K_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP page_size (absent in 9.0.4)\n");

	// Gestalt PowerPC page size, CPU type, RAM size (InitGestalt, via 0x25c)
	static const uint8 page_size2_dat[] = {0x26, 0x79, 0x5f, 0xff, 0xef, 0xd8, 0x25, 0x6b, 0x00, 0x10, 0x00, 0x1e};
	base = find_rom_data(0x50000, 0x70000, page_size2_dat, sizeof(page_size2_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("page_size2 %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(0x257c);			// move.l	#$1000,$1e(a2)
	*wp++ = htons(0);
	*wp++ = htons(0x1000);
	*wp++ = htons(0x001e);
	*wp++ = htons(0x157c);			// move.b	#PVR,$1d(a2)
	uint32 cput = (PVR >> 16);
	if (cput == 0x7000)
		cput |= 0x20;
	else if (cput >= 0x8000 && cput <= 0x8002)
		cput |= 0x10;
	cput &= 0xff;
	*wp++ = htons(cput);
	*wp++ = htons(0x001d);
	*wp++ = htons(0x263c);			// move.l	#RAMSize,d3
	*wp++ = htons(RAMSize >> 16);
	*wp++ = htons(RAMSize & 0xffff);
	*wp++ = htons(M68K_NOP);
	*wp++ = htons(M68K_NOP);
	*wp = htons(M68K_NOP);
	if (ROMType == ROMTYPE_NEWWORLD)
		wp = (uint16 *)(ROMBaseHost + base + 0x4a);
	else
		wp = (uint16 *)(ROMBaseHost + base + 0x28);
	*wp++ = htons(M68K_NOP);
	*wp = htons(M68K_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP page_size2/CPU-type gestalt (absent in 9.0.4; ROM does its own)\n");

	// Gestalt CPU/bus clock speed (InitGestalt, via 0x25c)
	if (ROMType == ROMTYPE_ZANZIBAR) {
		wp = (uint16 *)(ROMBaseHost + 0x5d87a);
		*wp++ = htons(0x203c);			// move.l	#Hz,d0
		*wp++ = htons(BusClockSpeed >> 16);
		*wp++ = htons(BusClockSpeed & 0xffff);
		*wp++ = htons(M68K_NOP);
		*wp = htons(M68K_NOP);
		wp = (uint16 *)(ROMBaseHost + 0x5d888);
		*wp++ = htons(0x203c);			// move.l	#Hz,d0
		*wp++ = htons(CPUClockSpeed >> 16);
		*wp++ = htons(CPUClockSpeed & 0xffff);
		*wp++ = htons(M68K_NOP);
		*wp = htons(M68K_NOP);
	}

	// Don't write to GC interrupt mask register (via 0x262)
	if (ROMType != ROMTYPE_NEWWORLD) {
		static const uint8 gc_mask_dat[] = {0x83, 0xa8, 0x00, 0x24, 0x4e, 0x71};
		base = find_rom_data(0x13000, 0x20000, gc_mask_dat, sizeof(gc_mask_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("gc_mask %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base);
		*wp++ = htons(M68K_NOP);
		*wp = htons(M68K_NOP);
		wp = (uint16 *)(ROMBaseHost + base + 0x40);
		*wp++ = htons(M68K_NOP);
		*wp = htons(M68K_NOP);
		wp = (uint16 *)(ROMBaseHost + base + 0x78);
		*wp++ = htons(M68K_NOP);
		*wp = htons(M68K_NOP);
		wp = (uint16 *)(ROMBaseHost + base + 0x96);
		*wp++ = htons(M68K_NOP);
		*wp = htons(M68K_NOP);
		} else fprintf(stderr, "[ROMPATCH] SKIP gc_mask (absent in parcels)\n");

		static const uint8 gc_mask2_dat[] = {0x02, 0xa8, 0x00, 0x00, 0x00, 0x80, 0x00, 0x24};
		base = find_rom_data(0x13000, 0x20000, gc_mask2_dat, sizeof(gc_mask2_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("gc_mask2 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base);
		if (ROMType == ROMTYPE_GOSSAMER) {
			*wp++ = htons(M68K_NOP);
			*wp++ = htons(M68K_NOP);
			*wp++ = htons(M68K_NOP);
			*wp++ = htons(M68K_NOP);
		}
		for (int i=0; i<5; i++) {
			*wp++ = htons(M68K_NOP);
			*wp++ = htons(M68K_NOP);
			*wp++ = htons(M68K_NOP);
			*wp++ = htons(M68K_NOP);
			wp += 2;
		}
		if (ROMType == ROMTYPE_ZANZIBAR || ROMType == ROMTYPE_GOSSAMER) {
			for (int i=0; i<6; i++) {
				*wp++ = htons(M68K_NOP);
				*wp++ = htons(M68K_NOP);
				*wp++ = htons(M68K_NOP);
				*wp++ = htons(M68K_NOP);
				wp += 2;
			}
		}
		} else fprintf(stderr, "[ROMPATCH] SKIP gc_mask2 (absent in parcels)\n");
	}

	// Don't initialize Cuda (via 0x274)
	// M3b Task 3 (ROM-PATCH-AUDIT cuda_init_dat row, RETIRE@M3): retired on the
	// newworld profile WITH the Cuda model — dev_cuda now answers the VIA SR/ORB
	// surface, so the guest's own Cuda init must run (the audit's loud-stub
	// tension note anticipated exactly this landing). m7 framing (plan rev 2):
	// on the 9.0.1 parcels ROM this pattern already MISSES its search window
	// (cuda_init @0x9be2, outside 0xa000..0x12000) — the init already ran
	// unpatched there, which is exactly why the boot reached the TREQ poll; the
	// retirement is a 1.1/OldWorld-window-ROM behavior change only. Paravirtual
	// keeps the patch forever. Same idiom as via_init/scc_init: the search still
	// runs (find/skip telemetry stays consistent), only the patching is gated.
	static const uint8 cuda_init_dat[] = {0x08, 0xa9, 0x00, 0x04, 0x16, 0x00, 0x4e, 0x71, 0x13, 0x7c, 0x00, 0x84, 0x1c, 0x00, 0x4e, 0x71};
	base = find_rom_data(0xa000, 0x12000, cuda_init_dat, sizeof(cuda_init_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (MachineProfileIsNewWorld()) {
		// Retired; banner reports whether the retirement changed anything on
		// THIS ROM (Task-3 review minor: on 9.0.1 the pattern misses, no-op).
		fprintf(stderr, "[M3b] cuda_init ROM patch retired (newworld profile, "
		        "pattern %s): guest Cuda init runs against the dev_cuda model\n",
		        base ? "found - patch suppressed" : "absent - no-op on this ROM");
	} else if (base) {
	D(bug("cuda_init %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(M68K_NOP);
	*wp++ = htons(M68K_NOP);
	*wp++ = htons(M68K_NOP);
	*wp++ = htons(M68K_NOP);
	*wp++ = htons(M68K_NOP);
	*wp++ = htons(M68K_NOP);
	*wp = htons(M68K_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP cuda_init (absent in parcels)\n");

	// Patch GetCPUSpeed (via 0x27a) (some ROMs have two of them)
	static const uint8 cpu_speed_dat[] = {0x20, 0x30, 0x81, 0xf2, 0x5f, 0xff, 0xef, 0xd8, 0x00, 0x04, 0x4c, 0x7c};
	base = find_rom_data(0x6000, 0xa000, cpu_speed_dat, sizeof(cpu_speed_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("cpu_speed %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(0x203c);			// move.l	#(MHz<<16)|MHz,d0
	*wp++ = htons(CPUClockSpeed / 1000000);
	*wp++ = htons(CPUClockSpeed / 1000000);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP cpu_speed (absent in 9.0.4)\n");
	if (base && (base = find_rom_data(base, 0xa000, cpu_speed_dat, sizeof(cpu_speed_dat))) != 0) {
		D(bug("cpu_speed2 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base);
		*wp++ = htons(0x203c);			// move.l	#(MHz<<16)|MHz,d0
		*wp++ = htons(CPUClockSpeed / 1000000);
		*wp++ = htons(CPUClockSpeed / 1000000);
		*wp = htons(M68K_RTS);
	}

	// Don't poke VIA in InitTimeMgr (via 0x298)
	// M6a Wave 2 #4 (ROM-PATCH-AUDIT time_via_dat, was RETIRE@M3): retired with
	// the via_init cluster. The audit row flagged "possible early retirement if
	// the VIA timer/IFR surface proves sufficient" — the M2 clock + scheduler VIA
	// timers (T1/T2 state machines, eager IFR latch) are live, so InitTimeMgr's
	// VIA pokes now reach the model. Paravirtual keeps the early-return patch.
	static const uint8 time_via_dat[] = {0x40, 0xe7, 0x00, 0x7c, 0x07, 0x00, 0x28, 0x78, 0x01, 0xd4, 0x43, 0xec, 0x10, 0x00};
	base = find_rom_data(0x30000, 0x40000, time_via_dat, sizeof(time_via_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (MachineProfileIsNewWorld()) {
	fprintf(stderr, "[M6a] time_via ROM patch retired (newworld profile): InitTimeMgr VIA calibration reaches the M2 timer model\n");
	} else if (base) {
	D(bug("time_via %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(0x4cdf);			// movem.l	(sp)+,d0-d5/a0-a4
	*wp++ = htons(0x1f3f);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP time_via (absent in 9.0.4)\n");

	// Don't read from 0xff800000 (Name Registry, Open Firmware?) (via 0x2a2)
	// Remove this if FE03 works!!
	static const uint8 open_firmware_dat[] = {0x2f, 0x79, 0xff, 0x80, 0x00, 0x00, 0x00, 0xfc};
	base = find_rom_data(0x48000, 0x58000, open_firmware_dat, sizeof(open_firmware_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("open_firmware %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(0x2f7c);			// move.l		#deadbeef,0xfc(a7)
	*wp++ = htons(0xdead);
	*wp++ = htons(0xbeef);
	*wp = htons(0x00fc);
	wp = (uint16 *)(ROMBaseHost + base + 0x1a);
	*wp++ = htons(M68K_NOP);		// (FE03 opcode, tries to jump to 0xdeadbeef)
	*wp = htons(M68K_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP open_firmware (absent in 9.0.4)\n");

	// Don't EnableExtCache (via 0x2b2)
	static const uint8 ext_cache2_dat[] = {0x4f, 0xef, 0xff, 0xec, 0x20, 0x4f, 0x10, 0xbc, 0x00, 0x01, 0x11, 0x7c, 0x00, 0x1b};
	base = find_rom_data(0x13000, 0x20000, ext_cache2_dat, sizeof(ext_cache2_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("ext_cache2 %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP ext_cache2 (absent in parcels)\n");

	// Don't install Time Manager task for 60Hz interrupt (Enable60HzInts, via 0x2b8)
	// M6a Wave 2 #4: deliberately NOT retired on the newworld profile (stays
	// RETIRE@M3 per ROM-PATCH-AUDIT tm_task_dat). Its retirement needs M3b's real
	// delivery chain (VIA timer -> PIC -> CPU exception) to replace the host's
	// injected 60 Hz ticks; removing the host injection now would break
	// paravirtual-pattern timing with nothing delivering the interrupts.
	if (ROMType == ROMTYPE_NEWWORLD || ROMType == ROMTYPE_GOSSAMER) {
		static const uint8 tm_task_dat[] = {0x30, 0x3c, 0x4e, 0x2b, 0xa9, 0xc9};
		base = find_rom_data(0x2a0, 0x320, tm_task_dat, sizeof(tm_task_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("tm_task %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base + 28);
		// Verify-EXPECTED-first guard (SLIDE-WALL-RECON.md Q-SL1, tmtask-fix):
		// the 6 NOPs were calibrated against the 1.1 ROM, where base = 0x2f8
		// (in the declared window) and base+28 holds exactly two bsr.l install
		// calls [RAW-ROM 1.1, offline decode md5 5895907db063ef0112f19d930fdc9344]:
		//   +28: 61ff 0001 5db2   bsr.l  (Enable60HzInts install, -> 0x500160c8)
		//   +34: 61ff 0001 5d74   bsr.l  (second install call,    -> 0x50016090)
		// Pin the opcode class (both slots must START a bsr.l, 0x61ff), not the
		// displacements, so a Gossamer layout with drifted targets still passes.
		// On 9.0.1 the anchor lenient-relocates to 0x262 and +28 = 0x27e lands
		// MID-INSTRUCTION (the displacement low word of the boot sequencer's
		// bsr.l 0x5000060a, value 0x038e) — the unguarded write retargeted that
		// bsr.l to odd 0x500050ed and beheaded the SetApplLimit sequence (the
		// 0x505bb060 slide). Guard is default-on; NS_NW_TM_TASK_FORCE=1 restores
		// the unguarded write for A/B.
		if (ntohs(wp[0]) != 0x61ff || ntohs(wp[3]) != 0x61ff) {
			if (MachineEnvFlag("NS_NW_TM_TASK_FORCE")) {
				fprintf(stderr, "[ROMPATCH] tm_task FORCED write at %05x+28 despite expected-bytes mismatch (NS_NW_TM_TASK_FORCE=1)\n", (unsigned)base);
			} else {
				fprintf(stderr, "[ROMPATCH] tm_task GUARDED-SKIP (9.0.1 misalignment): base=%05x, +28 bytes %04x %04x %04x %04x %04x %04x != two bsr.l (61ff .... .... 61ff .... ....) — 60Hz TM task install left intact; NS_NW_TM_TASK_FORCE=1 restores the old write\n",
				        (unsigned)base, ntohs(wp[0]), ntohs(wp[1]), ntohs(wp[2]), ntohs(wp[3]), ntohs(wp[4]), ntohs(wp[5]));
				wp = NULL;
			}
		}
		if (wp) {
		*wp++ = htons(M68K_NOP);
		*wp++ = htons(M68K_NOP);
		*wp++ = htons(M68K_NOP);
		*wp++ = htons(M68K_NOP);
		*wp++ = htons(M68K_NOP);
		*wp = htons(M68K_NOP);
		}
		} else fprintf(stderr, "[ROMPATCH] SKIP tm_task (absent in parcels)\n");
	} else {
		static const uint8 tm_task_dat[] = {0x20, 0x3c, 0x73, 0x79, 0x73, 0x61};
		base = find_rom_data(0x280, 0x300, tm_task_dat, sizeof(tm_task_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("tm_task %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base - 6);
		*wp++ = htons(M68K_NOP);
		*wp++ = htons(M68K_NOP);
		*wp = htons(M68K_NOP);
		} else fprintf(stderr, "[ROMPATCH] SKIP tm_task (absent in parcels)\n");
	}

	// Don't read PVR from 0x5fffef80 in DriverServicesLib (via 0x316)
	if (ROMType != ROMTYPE_NEWWORLD && ROMType != ROMTYPE_GOSSAMER) {
		uint32 dsl_offset = find_rom_resource(FOURCC('n','l','i','b'), -16401);
		if (ROMType == ROMTYPE_ZANZIBAR) {
			static const uint8 dsl_pvr_dat[] = {0x40, 0x82, 0x00, 0x40, 0x38, 0x60, 0xef, 0x80, 0x3c, 0x63, 0x60, 0x00, 0x80, 0x83, 0x00, 0x00, 0x54, 0x84, 0x84, 0x3e};
			base = find_rom_data(dsl_offset, dsl_offset + 0x6000, dsl_pvr_dat, sizeof(dsl_pvr_dat));
		} else {
			static const uint8 dsl_pvr_dat[] = {0x3b, 0xc3, 0x00, 0x00, 0x30, 0x84, 0xff, 0xa0, 0x40, 0x82, 0x00, 0x44, 0x80, 0x84, 0xef, 0xe0, 0x54, 0x84, 0x84, 0x3e};
			base = find_rom_data(dsl_offset, dsl_offset + 0x6000, dsl_pvr_dat, sizeof(dsl_pvr_dat));
		}
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("dsl_pvr %08lx\n", base));
		lp = (uint32 *)(ROMBaseHost + base + 12);
		*lp = htonl(0x3c800000 | (PVR >> 16));	// lis	r4,PVR
		} else fprintf(stderr, "[ROMPATCH] SKIP dsl_pvr (absent in parcels)\n");

		// Don't read bus clock from 0x5fffef88 in DriverServicesLib (via 0x316)
		if (ROMType == ROMTYPE_ZANZIBAR) {
			static const uint8 dsl_bus_dat[] = {0x81, 0x07, 0x00, 0x00, 0x39, 0x20, 0x42, 0x40, 0x81, 0x62, 0xff, 0x20};
			base = find_rom_data(dsl_offset, dsl_offset + 0x6000, dsl_bus_dat, sizeof(dsl_bus_dat));
			if (base == 0 && !g_rom_904_lenient) return false;
			if (base) {
			D(bug("dsl_bus %08lx\n", base));
			lp = (uint32 *)(ROMBaseHost + base);
			*lp = htonl(0x81000000 + XLM_BUS_CLOCK);	// lwz	r8,(bus clock speed)
			} else fprintf(stderr, "[ROMPATCH] SKIP dsl_bus (absent in parcels)\n");
		} else {
			static const uint8 dsl_bus_dat[] = {0x80, 0x83, 0xef, 0xe8, 0x80, 0x62, 0x00, 0x10, 0x7c, 0x04, 0x03, 0x96};
			base = find_rom_data(dsl_offset, dsl_offset + 0x6000, dsl_bus_dat, sizeof(dsl_bus_dat));
			if (base == 0 && !g_rom_904_lenient) return false;
			if (base) {
			D(bug("dsl_bus %08lx\n", base));
			lp = (uint32 *)(ROMBaseHost + base);
			*lp = htonl(0x80800000 + XLM_BUS_CLOCK);	// lwz	r4,(bus clock speed)
			} else fprintf(stderr, "[ROMPATCH] SKIP dsl_bus (absent in parcels)\n");
		}
	}

	// Don't open InterruptTreeTNT in MotherBoardHAL init in DriverServicesLib init
	if (ROMType == ROMTYPE_ZANZIBAR) {
		lp = (uint32 *)(ROMBaseHost + find_rom_resource(FOURCC('n','l','i','b'), -16408) + 0x16c);
		*lp = htonl(0x38600000);		// li	r3,0
	}

	// Don't read from MacPgm in WipeOutMACPGMINFOProcPtrs (StdCLib)
	if (1) {
		uint32 hpchk_offset = find_rom_resource(FOURCC('n','l','i','b'), 10);
		static const uint8 hpchk_dat[] = {0x80, 0x80, 0x03, 0x16, 0x94, 0x21, 0xff, 0xb0, 0x83, 0xc4, 0x00, 0x04};
		base = find_rom_data(hpchk_offset, hpchk_offset + 0x3000, hpchk_dat, sizeof(hpchk_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("macpgm %08lx\n", base));
		lp = (uint32 *)(ROMBaseHost + base);
		*lp = htonl(0x80800000 + XLM_ZERO_PAGE);		// lwz	r4,(zero page)
		} else fprintf(stderr, "[ROMPATCH] SKIP macpgm (absent in parcels)\n");
	}

	// Patch Name Registry
	//
	// FAITHFUL NewWorld skip (Operation NewSheep S37 / #37; POKE-LEDGER #10). This classic-Mac
	// HLE patch rewrites the ROM's `moveq #-1,d0 ; _NameRegistry(0xABEB)` pair into our
	// OP_NAME_REGISTRY EMUL_OP, whose handler (emul_op.cpp PatchNameRegistry()) calls
	// FindLibSymbol("NameRegistryLib") and re-enters the 68k via Execute68k(). On NewWorld that
	// nested resolution NEVER terminates -> the HEAVY boot HANGS at the EMUL_OP (arena
	// 0x500002fa; lldb-confirmed nested-Execute68k loop, r24 ring + blocks frozen across
	// 8s..150s). NewWorld supplies its own OF-derived NameRegistry, so the classic patch is
	// INAPPROPRIATE here. Skipping it lets the native `moveq #-1,d0 ; _abeb` 0xABEB A-trap run
	// (which our environment DOES service), and the boot advances PAST the hang into the
	// Toolbox A-trap phase. Intervention-confirmed A/B (gate on vs off): blocks 5500->6113,
	// r24 ring +287k, new MacIO probes 0xf3060000/0xf3018000; next wall 0x50001be6. This is
	// the removal of a wrong classic intervention (not a poke); precedent = the nvram1
	// NewWorld-skip (fd4e8bab). Paravirtual/OldWorld path is byte-identical (guard is NW-only).
	/* #2847 PK-1 run9: newclassic hung at this EMUL_OP exactly as HEAVY did (68k pc
	 * 0x500002fa, no further block for 59 s): PatchNameRegistry's host FindLibSymbol
	 * re-enters the 68k through Execute68k, whose SheepShaver-private KDP cells the
	 * PseudoKernel does not author. newclassic takes the newworld choice: the ROM's
	 * own `_NameRegistry` init runs. Receipted below. */
	if (!MachineProfileIsNewWorld() && !MachineProfileIsNewClassic()) {
	static const uint8 name_reg_dat[] = {0x70, 0xff, 0xab, 0xeb};
	base = find_rom_data(0x300, 0x380, name_reg_dat, sizeof(name_reg_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("name_reg %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp = htons(M68K_EMUL_OP_NAME_REGISTRY);
	} else fprintf(stderr, "[ROMPATCH] SKIP name_reg (absent in parcels)\n");
	} else {
		fprintf(stderr, "[ROMPATCH] SKIP name_reg on %s (S37: classic PatchNameRegistry HLE hangs in FindLibSymbol; native 0xABEB NameRegistry runs instead)\n",
		        MachineProfileIsNewClassic() ? "newclassic" : "NewWorld");
	}

#if DISABLE_SCSI
	// Fake SCSI Manager
	// Remove this if SCSI Manager works!!
	static const uint8 scsi_mgr_a_dat[] = {0x4e, 0x56, 0x00, 0x00, 0x20, 0x3c, 0x00, 0x00, 0x04, 0x0c, 0xa7, 0x1e};
	static const uint8 scsi_mgr_b_dat[] = {0x4e, 0x56, 0x00, 0x00, 0x2f, 0x0c, 0x20, 0x3c, 0x00, 0x00, 0x04, 0x0c, 0xa7, 0x1e};
	if ((base = find_rom_data(0x1c000, 0x28000, scsi_mgr_a_dat, sizeof(scsi_mgr_a_dat))) == 0)
		base = find_rom_data(0x1c000, 0x28000, scsi_mgr_b_dat, sizeof(scsi_mgr_b_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("scsi_mgr %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(0x21fc);			// move.l	#xxx,0x624	(SCSIAtomic)
	*wp++ = htons((ROMBase + base + 18) >> 16);
	*wp++ = htons((ROMBase + base + 18) & 0xffff);
	*wp++ = htons(0x0624);
	*wp++ = htons(0x21fc);			// move.l	#xxx,0xe54	(SCSIDispatch)
	*wp++ = htons((ROMBase + base + 22) >> 16);
	*wp++ = htons((ROMBase + base + 22) & 0xffff);
	*wp++ = htons(0x0e54);
	*wp++ = htons(M68K_RTS);
	*wp++ = htons(M68K_EMUL_OP_SCSI_ATOMIC);
	*wp++ = htons(M68K_RTS);
	*wp++ = htons(M68K_EMUL_OP_SCSI_DISPATCH);
	*wp = htons(0x4ed0);			// jmp		(a0)
	wp = (uint16 *)(ROMBaseHost + base + 0x20);
	*wp++ = htons(0x7000);			// moveq	#0,d0
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP scsi_mgr (absent in parcels)\n");
#endif

#if DISABLE_SCSI
	// Don't access SCSI variables
	// Remove this if SCSI Manager works!!
	if (ROMType == ROMTYPE_NEWWORLD) {
		static const uint8 scsi_var_dat[] = {0x70, 0x01, 0xa0, 0x89, 0x4a, 0x6e, 0xfe, 0xac, 0x4f, 0xef, 0x00, 0x10, 0x66, 0x00};
		if ((base = find_rom_data(0x1f500, 0x1f600, scsi_var_dat, sizeof(scsi_var_dat))) != 0) {
			D(bug("scsi_var %08lx\n", base));
			wp = (uint16 *)(ROMBaseHost + base + 12);
			*wp = htons(0x6000);	// bra
		}

		static const uint8 scsi_var2_dat[] = {0x4e, 0x56, 0xfc, 0x58, 0x48, 0xe7, 0x1f, 0x38};
		if ((base = find_rom_data(0x1f700, 0x1f800, scsi_var2_dat, sizeof(scsi_var2_dat))) != 0) {
			D(bug("scsi_var2 %08lx\n", base));
			wp = (uint16 *)(ROMBaseHost + base);
			/* Match the no-SCSI/DynWait policy: the scan is complete, so the
			 * startup-device path must not wait for an absent SCSI bus. */
			*wp++ = htons(0x7001);	// moveq #1,d0
			*wp = htons(M68K_RTS);
		}
	}
	else if (ROMType == ROMTYPE_GOSSAMER) {
		static const uint8 scsi_var_dat[] = {0x70, 0x01, 0xa0, 0x89, 0x4a, 0x6e, 0xfe, 0xac, 0x4f, 0xef, 0x00, 0x10, 0x66, 0x00};
		if ((base = find_rom_data(0x1d700, 0x1d800, scsi_var_dat, sizeof(scsi_var_dat))) != 0) {
			D(bug("scsi_var %08lx\n", base));
			wp = (uint16 *)(ROMBaseHost + base + 12);
			*wp = htons(0x6000);	// bra
		}

		static const uint8 scsi_var2_dat[] = {0x4e, 0x56, 0xfc, 0x5a, 0x48, 0xe7, 0x1f, 0x38};
		if ((base = find_rom_data(0x1d900, 0x1da00, scsi_var2_dat, sizeof(scsi_var2_dat))) != 0) {
			D(bug("scsi_var2 %08lx\n", base));
			wp = (uint16 *)(ROMBaseHost + base);
			*wp++ = htons(0x7000);	// moveq #0,d0
			*wp = htons(M68K_RTS);
		}
	}
#endif

	// Don't wait in ADBInit (via 0x36c)
	// M3b Task 3 (ROM-PATCH-AUDIT adb_init_dat row, RETIRE@M3): retired with
	// cuda_init — the ADBInit wait now gets real TREQ responses from the Cuda
	// model + ADB stub (kbd@2/mouse@3 Talk R3, Listen R3 address-move) instead
	// of spinning on the M1 loud stub. m7 framing (plan rev 2): on the 9.0.1
	// parcels ROM this pattern already MISSES its window (adb_init @0x2b780,
	// outside 0x31000..0x3d000), so the retirement only changes behavior on
	// 1.1/OldWorld-window ROMs. Paravirtual keeps the patch forever.
	static const uint8 adb_init_dat[] = {0x08, 0x2b, 0x00, 0x05, 0x01, 0x5d, 0x66, 0xf8};
	base = find_rom_data(0x31000, 0x3d000, adb_init_dat, sizeof(adb_init_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (MachineProfileIsNewWorld()) {
		// Retired; banner reports pattern presence (no-op on 9.0.1 — see above).
		fprintf(stderr, "[M3b] adb_init ROM patch retired (newworld profile, "
		        "pattern %s): ADBInit wait runs against the dev_cuda model + adb_stub\n",
		        base ? "found - patch suppressed" : "absent - no-op on this ROM");
	} else if (base) {
	D(bug("adb_init %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base + 6);
	*wp = htons(M68K_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP adb_init (absent in parcels)\n");

	// Modify check in InitResources() so that addresses >0x80000000 work
	static const uint8 init_res_dat[] = {0x4a, 0xb8, 0x0a, 0x50, 0x6e, 0x20};
	base = find_rom_data(0x78000, 0x8c000, init_res_dat, sizeof(init_res_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("init_res %08lx\n", base));
	bp = (uint8 *)(ROMBaseHost + base + 4);
	*bp = 0x66;
	} else fprintf(stderr, "[ROMPATCH] SKIP init_res (absent in parcels)\n");

	// Modify vCheckLoad() so that we can patch resources (68k Resource Manager)
	static const uint8 check_load_dat[] = {0x20, 0x78, 0x07, 0xf0, 0x4e, 0xd0};
	base = find_rom_data(0x78000, 0x8c000, check_load_dat, sizeof(check_load_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("check_load %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	*wp++ = htons(M68K_JMP);
	*wp++ = htons((ROMBase + CHECK_LOAD_PATCH_SPACE) >> 16);
	*wp = htons((ROMBase + CHECK_LOAD_PATCH_SPACE) & 0xffff);
	wp = (uint16 *)(ROMBaseHost + CHECK_LOAD_PATCH_SPACE);
	*wp++ = htons(0x2f03);			// move.l	d3,-(a7)
	*wp++ = htons(0x2078);			// move.l	$07f0,a0
	*wp++ = htons(0x07f0);
	*wp++ = htons(M68K_JSR_A0);
	*wp++ = htons(M68K_EMUL_OP_CHECKLOAD);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP check_load (absent in parcels)\n");

	// ====================================================================
	// S48 (#48) ROUTE 1 LEG A — guest-stream OF storage-node author.
	// (NS_M18_NR_AUTHOR ∧ NewWorld, default-off, flip-last; gate-off = byte-identical.)
	//
	// WHY guest-stream (not host Execute68k): FM-1 measured that issuing the $abe9
	// create from a host MODE_EMUL_OP context PRE-loader HANGS (nested-Execute68k
	// return wall, #42 family), while the loader's OWN $abe9 selectors RETURN because
	// they are DR-dispatched in-stream. So we splice a pure-68k proc in FRONT of the
	// loader-call site (bsr.l $50001980 @ 0x50000334): the proc issues the create
	// selectors in-stream (same regime), then jsr's the original loader so the walk
	// runs AFTER our node exists and the boot continues normally.
	//
	// WHAT it authors (Q1 node shape): Devices:device-tree (intermediate) then
	// Devices:device-tree:ata-3 with name="ata-3" / device_type="ata" / reg=0x20000,
	// NO inline driver,AAPL,MacOS,PowerPC (so the loader takes its by-name
	// GetNamedResource('ndrv',"ata-3") branch — FM-2b).
	{
		// #78: NS_M18_NR_INIT authors the registry EARLY — spliced at the boot-init call
		// `bsr.l 0x50001690 @ 0x50000268`, BEFORE the first NameRegistry client 0x500014e0
		// (whose sel-8 dispose faults on the empty registry at 0x5008e486 because [0x8a8]=0).
		// It SUPERSEDES the legacy #48 NS_M18_NR_AUTHOR locus (the loader call
		// `bsr.l 0x50001980 @ 0x50000334`), which runs too late — downstream of the #78 fault.
		// Same proven in-stream guest-stream create mechanism (real $abe9 sel-4 creates through
		// NameRegistryLib, NOT a forge of [0x8a8]); only the splice site + the proc's tail-call
		// target differ. The create self-inits the root (parent gating at 0x500518ea), so no
		// separate lib pre-init is needed. POKE-LEDGER classification + A/B in the issue #78.
		//
		// (#80/#82 HEAP_INIT — the injected second _InitZone — was RETIRED + DELETED 2026-07-23,
		//  issue #253; see the retirement note just below. The faithful cold-boot InitZone runs
		//  unaided post-vperm, so this proc no longer touches the heap.)
		//
		// Splice 0x50000268 is after the NK vector copy 0x0159c3b8, so any InitZone [0x108-0x118]
		// writes survive. Reconciled SEPARABLE from the [0x478]/phys-0 coherence work (MemMgr globals
		// are 68k-written + 68k-read = coherent).
		const char *e_init = getenv("NS_M18_NR_INIT");
		const char *e_auth = getenv("NS_M18_NR_AUTHOR");
		bool init_on = (e_init && *e_init && *e_init != '0');
		bool auth_on = (e_auth && *e_auth && *e_auth != '0');
		// #80/#82 HEAP_INIT RETIRED + DELETED 2026-07-23 (#253). #80 injected a redundant SECOND
		// _InitZone at the StartBoot splice (and #82, its CLOSED successor, corrected that injection's
		// zone extent). The JIT vperm fix (PR #200) removed the condition that motivated #80: the
		// FAITHFUL cold-boot InitZone (0x500001ee -> 0x50000674) now runs on its own and builds the
		// SysZone unaided; the injected re-InitZone was redundant AND harmful (it orphaned the live
		// `accl` block -> the Epic #201 park). RE-CONFIRMED on the current milestone-5 tip
		// (heavy-ata-aim-addbus + bootable ATA, #80 default-OFF): the faithful InitZone holds the
		// entire System load, dev-ata reads=576641, ZERO 0xd343xxxx early-alloc faults. Both the #80
		// gate (NS_M18_HEAP_INIT) and its #82 sub-fixes (NS_M18_ZONE_SENTINEL / NS_M18_HEAP_LIMIT) are
		// gone; recover from git if a future HEAVY config is ever found to bypass StartBoot's heap phase.
		bool early    = init_on;                       // #78 early site; #48 auth = loader site
		const char *e = init_on ? e_init : e_auth;     // active gate value (sub-mode parse)
		bool nr_author = (init_on || auth_on) && MachineProfileIsNewWorld();
		// Call-site signatures (both byte-unique `bsr.l` long-forms in the decompressed 9.0.1
		// image) + the ORIGINAL target the proc must re-issue so control flow is preserved.
		static const uint8 early_call_dat[]  = {0x61, 0xff, 0x00, 0x00, 0x14, 0x26}; // bsr.l 0x50001690 @ 0x50000268 (#78/#80)
		static const uint8 loader_call_dat[] = {0x61, 0xff, 0x00, 0x00, 0x16, 0x4a}; // bsr.l 0x50001980 @ 0x50000334 (#48)
		const uint8 *site_dat    = early ? early_call_dat : loader_call_dat;
		const uint32 orig_target = ROMBase + (early ? 0x1690u : 0x1980u);
		uint32 lc = nr_author ? find_rom_data(0x200, 0x400, site_dat, 6) : 0;
		if (nr_author && lc == 0)
			lc = find_rom_data(0x0, 0x80000, site_dat, 6);
		if (nr_author && lc != 0 && check_rom_patch_space(NR_AUTHOR_PATCH_SPACE, 0x400)) {
			// --- data area layout ---
			// DBASE is GUEST-ABSOLUTE (ROMBase | offset) so every pointer baked into the
			// 68k proc (pea/move.w abs / loader addr) is a real guest address. Host writes
			// go through (ROMBaseHost + offset). (Bug history: bare ROM offsets pushed as
			// pea pointed the create at LOW RAM 0x002fdxxx instead of ROM 0x502fdxxx.)
			const uint32 OBASE = NR_AUTHOR_PATCH_SPACE;     // ROM offset (host write / find / check)
			const uint32 DBASE = ROMBase + OBASE;           // guest-absolute (baked pointers)
			uint32 d = 0;
			auto put_cstr = [&](const char *s) -> uint32 {
				uint32 a = DBASE + d;
				size_t n = strlen(s) + 1;
				memcpy(ROMBaseHost + OBASE + d, s, n);
				d += (uint32)n;
				return a;            // guest-absolute address of the cstr
			};
			uint32 a_path_dt  = put_cstr("Devices:device-tree");
			uint32 a_path_ata = put_cstr("Devices:device-tree:ata-3");
			uint32 a_pn_name  = put_cstr("name");
			uint32 a_pn_dtype = put_cstr("device_type");
			uint32 a_pn_reg   = put_cstr("reg");
			uint32 a_val_name = put_cstr("ata-3");
			uint32 a_val_dt   = put_cstr("ata");
			d = (d + 3) & ~3u;
			uint32 a_regid_dt  = DBASE + d; memset(ROMBaseHost + OBASE + d, 0, 8); d += 8;  // RegEntryID scratch
			uint32 a_regid_ata = DBASE + d; memset(ROMBaseHost + OBASE + d, 0, 8); d += 8;
			uint32 a_val_reg   = DBASE + d;                                                  // reg cell = 0x00020000
			*(uint32 *)(ROMBaseHost + OBASE + d) = htonl(0x00020000); d += 4;
			// osErr result slots (proc stores d0.w after each create/prop) — read live
			// via NS_M18_PAGED_READ to see why a create fails. Pre-set 0xeeee = "not run".
			uint32 a_res = DBASE + d;
			for (int k = 0; k < 8; k++) { *(uint16 *)(ROMBaseHost + OBASE + d) = htons(0xeeee); d += 2; }
			d = (d + 1) & ~1u;   // word-align before code

			// --- proc code (in-stream $abe9; args pushed right-to-left) ---
			uint32 code_off = (d + 1) & ~1u;                   // ROM offset of proc entry
			uint32 CODE = DBASE + code_off;                    // guest-absolute proc entry
			uint16 *pp = (uint16 *)(ROMBaseHost + OBASE + code_off);
			auto emit_w = [&](uint16 w) { *pp++ = htons(w); };
			auto emit_pea_abs = [&](uint32 abs) { emit_w(0x4879); emit_w((uint16)(abs >> 16)); emit_w((uint16)(abs & 0xffff)); }; // pea (abs).l
			auto emit_lea_a7 = [&](uint16 disp) { emit_w(0x4fef); emit_w(disp); };   // lea disp(a7),a7
			// RegistryCStrEntryCreate(parent=0, path, &out): push out, path, then clr.l parent
			auto emit_store_d0w = [&](uint32 abs) { emit_w(0x33c0); emit_w((uint16)(abs >> 16)); emit_w((uint16)(abs & 0xffff)); }; // move.w d0,(abs).L
			int res_idx = 0;
			auto emit_create = [&](uint32 a_path, uint32 a_out) {
				emit_pea_abs(a_out);          // out (rightmost)
				emit_pea_abs(a_path);         // path
				emit_w(0x42a7);               // clr.l -(a7)  ; parent = 0 (full path in cstr)
				emit_w(0x7004);               // moveq #4,d0  ; sel 0x04 RegistryCStrEntryCreate
				emit_w(0xabe9);               // dc.w  $abe9
				emit_store_d0w(a_res + 2 * res_idx); res_idx++;   // capture osErr
				emit_lea_a7(0x000c);          // lea 12(a7),a7
			};
			// RegistryPropertyCreate(&entry, name, value, size): push size, value, name, entry
			auto emit_prop = [&](uint32 a_entry, uint32 a_name, uint32 a_value, uint16 size) {
				emit_w(0x2f3c); emit_w(0); emit_w(size);   // move.l #size,-(a7)
				emit_pea_abs(a_value);        // value
				emit_pea_abs(a_name);         // name
				emit_pea_abs(a_entry);        // entry (RegEntryID*, leftmost)
				emit_w(0x7010);               // moveq #$10,d0 ; sel 0x10 RegistryPropertyCreate
				emit_w(0xabe9);               // dc.w  $abe9
				emit_store_d0w(a_res + 2 * res_idx); res_idx++;   // capture osErr
				emit_lea_a7(0x0010);          // lea 16(a7),a7
			};
			// NS_M18_NR_AUTHOR=2 => EMPTY proc (just jsr loader; rts) — isolates the
			// splice/jsr mechanism from the $abe9 create logic during bringup.
			int mode = e ? (int)strtoul(e, NULL, 0) : 0;   // e may be NULL if the env is unset
			// #78 ROOT BOOTSTRAP: call the REAL ROM RegistryInitialize 0x50000f52 in-stream BEFORE
			// the named creates. The first RegistryCStrEntryCreate cannot bootstrap an empty
			// registry — it does `$abeb sel 0x520` (lookup-existing) FIRST (0x50051792), and that
			// lookup pre-walks the root with NO empty guard (0x500706fe movea.l $8a8.w,a3;
			// 0x50070702 movea.l (a3),a0; 0x50070704 tst.w $14(a0)) → SIGSEGVs when [0x8a8] is 0 OR
			// -1 (MEASURED: a -1 sentinel is insufficient; both fail). RegistryInitialize 0x50000f52
			// is flat/self-contained/idempotent (guard 0x50000f56 inits when [0x8a8]==0; rts when
			// already valid) and builds [0x8a8]→handle→node with node+0x14=0xfc00 — exactly the
			// structure the lookup reads — WITHOUT pre-walking. It is the genuine root producer the
			// real boot runs (QEMU memwatch event #7), orphaned on HEAVY because its only ROM caller
			// (0x50000bf2) is dead-coded by the cold-init bypass. We RUN the real routine — NOT a
			// forge of [0x8a8]. Early (#78) path only; runs once before any create.
			// #80/#82 InitZone injection REMOVED 2026-07-23 (#253) — the faithful cold-boot
			// InitZone runs unaided post-vperm (see the retirement note above). #78 (init_on)
			// still runs the real RegistryInitialize below; #48 (auth_on) is the loader site.
			if (init_on) {
				emit_w(0x4eb9); emit_w(0x5000); emit_w(0x0f52);   // jsr 0x50000f52 (RegistryInitialize)
			}
			if ((init_on || auth_on) && mode != 2) {   // NR_AUTHOR=2 (empty-proc probe) authors no nodes
				emit_create(a_path_dt,  a_regid_dt);    // Devices:device-tree
				emit_create(a_path_ata, a_regid_ata);   // Devices:device-tree:ata-3
				emit_prop(a_regid_ata, a_pn_name,  a_val_name, 6);   // name="ata-3" (incl NUL)
				emit_prop(a_regid_ata, a_pn_dtype, a_val_dt,   4);   // device_type="ata"
				emit_prop(a_regid_ata, a_pn_reg,   a_val_reg,  4);   // reg=0x00020000
			}
			// bsr.l the ORIGINAL loader (PC-relative, same form as the original call site),
			// then rts back to the init chain. disp relative to PC after the 0x61ff word.
			{
				// bsr.l displacement = target_guest - (pc_after_opcode_word). Everything
				// guest-absolute (loader = ROMBase|0x1980); the base cancels in the diff.
				uint32 here = DBASE + (uint32)(((uint8 *)pp) - (ROMBaseHost + OBASE));
				int32 ldisp = (int32)orig_target - (int32)(here + 2);   // #48: 0x50001980 loader; #78: 0x50001690
				emit_w(0x61ff); emit_w((uint16)((uint32)ldisp >> 16)); emit_w((uint16)((uint32)ldisp & 0xffff)); // bsr.l <orig_target>
			}
			emit_w(M68K_RTS);

			// --- splice: rewrite the call site `bsr.l $50001980` -> `bsr.l <proc>` ---
			// Keep the SAME PC-relative long-branch FORM as the original (bsr.l, 61 ff +
			// 4-byte signed displacement from PC after the opcode word). The original
			// init chain uses bsr.l/bsr.w exclusively; an absolute `jsr $2fd3xx` triggered
			// a 68k Address Error (vector 3) before the proc even ran — the DR reaches the
			// proc via PC-relative branch, not absolute jsr to the high ROM offset.
			// disp is relative to (lc + 2) (the PC after the 0x61ff opcode word).
			// mode 4 = write proc but DON'T splice the call site (isolate proc-write).
			// mode 9 = rewrite call site with IDENTICAL bytes (isolate content-check).
			if (mode == 9) {
				memcpy(ROMBaseHost + lc, site_dat, 6);   // identical rewrite (isolate content-check), site-agnostic
			} else if (mode != 4) {
				int32 disp = (int32)CODE - (int32)(ROMBase + lc + 2);   // both guest-absolute
				wp = (uint16 *)(ROMBaseHost + lc);
				*wp++ = htons(0x61ff);                   // bsr.l
				*wp++ = htons((uint16)((uint32)disp >> 16));
				*wp   = htons((uint16)((uint32)disp & 0xffff));
			}

			fprintf(stderr, "[%s] NR-author spliced: call-site @%06x -> proc @0x%08x "
			        "(orig-target 0x%08x, data 0x%08x, regid_dt 0x%08x regid_ata 0x%08x, osErr-slots 0x%08x); "
			        "all addrs guest-absolute; authors Devices:device-tree:ata-3 in-stream%s\n",
			        init_on ? "S78-NRINIT" : "S48-LEGA", lc, (unsigned)CODE, (unsigned)orig_target,
			        (unsigned)DBASE, (unsigned)a_regid_dt, (unsigned)a_regid_ata, (unsigned)a_res,
			        init_on ? " (early, before the first NR client 0x500014e0)" : "");
		} else if (nr_author) {
			fprintf(stderr, "[%s] NR-author SKIPPED: call-site lc=%06x patch-space-free=%d\n",
			        init_on ? "S78-NRINIT" : "S48-LEGA", lc, check_rom_patch_space(NR_AUTHOR_PATCH_SPACE, 0x400));
		}
	}

	// ====================================================================
	// [S40.2 vehicles REMOVED 2026-07-07 -- historical breadcrumb]
	// The in-stream $AA5A CFM-connect producers here (~268 lines, gated
	// NS_M18_S40_CFM_CONNECT / NS_M18_S40_PARCEL_REGISTER, default-OFF)
	// tried to publish NameRegistryLib in-ROM to clear the 0x68067ed4 park.
	// They rested on a MISdiagnosis: the park was a JIT vperm codegen bug
	// (fixed, commit c69051fa7), NOT a missing CFM producer -- the +0x1c
	// resolver store is empty and the park clears anyway, so there was
	// never a producer to build. Removed to keep the tree honest.
	// Full code recoverable:  git show fbaa421da
	// The reusable TECHNIQUE (splice a live 68k site with bsr.l to a
	// synthesized stub that invokes the ROM's own $AA5A _CodeFragmentDispatch
	// and captures OSErr in a coherent RAM scratch marker) is written up in
	// docs/archive/2026-07/planning/newsheep/2026-07-07-aa5a-instream-cfm-connect-technique.md
	// ====================================================================

	// [S101-CFM-CONNECT] (#101, NS_M18_CFM_CONNECT ^ NewWorld, default-off)
	// Write a PPC noErr stub at CFM_CONNECT_PATCH_SPACE (0x2fd700, EA 0x502fd700).
	// The DRAM-synthesis in ns_m18_cfm_connect() (ppc-cpu.cpp) installs [0x1da4] pointing
	// to a DRAM RoutineDescriptor whose 36 TVectors all point here.
	// POKE-classified interim: returns noErr (D0=r3=0) for every $ABE9 selector.
	// Retire-plan: replace TVectors with real NRLib function addresses + synthesized RTOC.
	{
		const char *e_cfmconn = getenv("NS_M18_CFM_CONNECT");
		bool cfm_connect_on = (e_cfmconn && *e_cfmconn && *e_cfmconn != '0' && MachineProfileIsNewWorld());
		if (cfm_connect_on)
			fprintf(stderr, "*** [S101-CFM-CONNECT] DIAGNOSTIC-ONLY POKE ENABLED — forges $ABE9 to noErr "
			        "(NameRegistry LIES; load-bearing). Bisection only, NOT a fix; do not land results built "
			        "on it. Faithful = real CFM registration (0x500dd560). See CFM publish contract doc. ***\n");
		if (cfm_connect_on && check_rom_patch_space(CFM_CONNECT_PATCH_SPACE, 0x10)) {
			uint8_t *p8 = (uint8_t *)(ROMBaseHost + CFM_CONNECT_PATCH_SPACE);
			// Stub 0 at +0: li r3, 0; blr  — noErr for most $ABE9 selectors
			p8[0]=0x38; p8[1]=0x60; p8[2]=0x00; p8[3]=0x00;
			p8[4]=0x4E; p8[5]=0x80; p8[6]=0x00; p8[7]=0x20;
			// Stub 1 at +8: li r3, -5552; blr  — nrNotFound for iterator sel=11 (TV[17])
			// -5552 = 0xFFFFEA50; 0xEA50 sign-extended as 16-bit gives 0xFFFFEA50
			p8[8]=0x38; p8[9]=0x60; p8[10]=0xEA; p8[11]=0x50;
			p8[12]=0x4E; p8[13]=0x80; p8[14]=0x00; p8[15]=0x20;
			fprintf(stderr, "[S101-CFM-CONNECT] PPC stubs: noErr@ROM+0x%06x nrNotFound@+8\n",
			        CFM_CONNECT_PATCH_SPACE);
			fflush(stderr);
		} else if (cfm_connect_on) {
			fprintf(stderr, "[S101-CFM-CONNECT] SKIPPED: patch space not free at 0x%06x\n", CFM_CONNECT_PATCH_SPACE);
			fflush(stderr);
		}
	}

	// [#201-ACCL-DISPOSE] (Track Y, NS_M18_ACCL_DISPOSE ^ NewWorld, default-off) — CONFIRMING
	// DIAGNOSTIC POKE, NEVER a landing fix. Tests the (Y) hypothesis by intervention: force a
	// FAITHFUL per-cycle dispose of the 'accl' font-accel handle and A/B whether it clears the
	// 0x50035fb6 MemMgr park. HEAVY never disposes it (the [0x698] hook 0x50066050 pops the
	// dispose return off the stack), so the retain-append-no-dispose churn exhausts the ~88KB
	// zone -> MoreMasters reuses the live mp-block -> park. Here we splice the accl worker's
	// APPEND path (0x50066f54, taken when the anchor em+0x1d2 is non-NIL) to a trampoline that
	// runs the REAL ROM dispose (0x50067224: clr em+0x1d6; clr em+0x1d2; DisposeHandle) then the
	// REAL create path (0x50066fa8, NewHandle 0xfc) — i.e. dispose-old + create-fresh each cycle,
	// bounded, no append-grow. This is a FORGE of the teardown cadence the real flow never reaches;
	// it must NEVER land (I: sequence-faithful). If ON clears the park => (Y) is the root and
	// Track Z's OOM-fidelity backstop is legitimate (not masking a different bug).
	{
		const char *e_accldisp = getenv("NS_M18_ACCL_DISPOSE");
		bool accl_disp_on = (e_accldisp && *e_accldisp && *e_accldisp != '0' && MachineProfileIsNewWorld());
		if (accl_disp_on)
			fprintf(stderr, "*** [#201-ACCL-DISPOSE] DIAGNOSTIC-ONLY POKE ENABLED — forces per-cycle accl "
			        "dispose (splices the append path to dispose+create). Confirms the (Y) dispose-cadence "
			        "hypothesis by intervention; NOT a fix, do NOT land (sequence-faithful). ***\n");
		if (accl_disp_on && check_rom_patch_space(ACCL_DISPOSE_PATCH_SPACE, 0x20)) {
			// Trampoline at ACCL_DISPOSE_PATCH_SPACE: save regs; jsr dispose; restore; jmp create.
			// The register save/restore is REQUIRED: the ROM dispose runs DisposeHandle ($A023),
			// which clobbers scratch regs (d3/d7 etc.) that the create path 0x50066FA8 relies on.
			uint8_t *tp = (uint8_t *)(ROMBaseHost + ACCL_DISPOSE_PATCH_SPACE);
			tp[0]=0x48; tp[1]=0xE7; tp[2]=0xFF; tp[3]=0xFE;                           // movem.l d0-d7/a0-a6,-(a7)
			tp[4]=0x4E; tp[5]=0xB9; tp[6]=0x50; tp[7]=0x06; tp[8]=0x72; tp[9]=0x24;   // jsr $50067224 (dispose)
			tp[10]=0x4C; tp[11]=0xDF; tp[12]=0x7F; tp[13]=0xFF;                       // movem.l (a7)+,d0-d7/a0-a6
			tp[14]=0x4E; tp[15]=0xF9; tp[16]=0x50; tp[17]=0x06; tp[18]=0x6F; tp[19]=0xA8; // jmp $50066FA8 (create)
			// Locate the accl worker's retain-vs-create seam: move.l $1d2(a0),d0 ; beq.b create ; movea.l d0,a0
			static const uint8 accl_seam[8] = { 0x20,0x28,0x01,0xD2, 0x67,0x54, 0x20,0x40 };
			uint32 seam = find_rom_data(0x60000, 0x70000, accl_seam, sizeof(accl_seam));
			if (seam) {
				// Redirect the append-path entry (seam+6 = the `movea.l d0,a0` at 0x50066f54) to the
				// trampoline: jmp abs.l 0x502FD780. (6 bytes; clobbers the append prologue we skip.)
				uint32 tramp_ea = 0x50000000u + ACCL_DISPOSE_PATCH_SPACE;
				uint8_t *ap = (uint8_t *)(ROMBaseHost + seam + 6);
				ap[0]=0x4E; ap[1]=0xF9;
				ap[2]=(tramp_ea>>24)&0xff; ap[3]=(tramp_ea>>16)&0xff; ap[4]=(tramp_ea>>8)&0xff; ap[5]=tramp_ea&0xff;
				fprintf(stderr, "[#201-ACCL-DISPOSE] spliced append-path @ROM+0x%06x -> trampoline @0x%08x "
				        "(dispose 0x50067224 + create 0x50066FA8)\n", seam + 6, tramp_ea);
				fflush(stderr);
			} else {
				fprintf(stderr, "[#201-ACCL-DISPOSE] SKIPPED: accl retain-vs-create seam not found in [0x60000,0x70000)\n");
				fflush(stderr);
			}
		} else if (accl_disp_on) {
			fprintf(stderr, "[#201-ACCL-DISPOSE] SKIPPED: patch space not free at 0x%06x\n", ACCL_DISPOSE_PATCH_SPACE);
			fflush(stderr);
		}
	}

	// [#201-ACCL-DISPOSE-CADENCE] (Direction-2 FAITHFUL, NS_M18_ACCL_DISPOSE_CADENCE ^ NewWorld,
	// default-off). The FAITHFUL dispose-cadence, distinct from the crude NS_M18_ACCL_DISPOSE poke.
	//
	// ROOT (proven, #201): the accl font-accel handle at [$2b6]+0x1d2 (FM globals base [$2b6]=
	// 0x10043450) is created once (NewHandleSys 252B at 0x50066fa8) and thereafter the worker's
	// non-NIL path REUSES it in place (SetHandleSize at 0x50066f84/$a025) — never DisposeHandle,
	// anchor never NIL'd. Under boot churn the live-but-recycled block's master-ptr gets recycled
	// by MoreMasters -> corrupt -> overflow -> park 0x50035fd0. The oracle instead disposes the
	// accl 52x pre-mount via the REAL teardown 0x50067224 (callers 0x50067164/0x50066a2a/0x50065932).
	//
	// WHY THE CRUDE POKE UAF'd: it spliced the WHOLE non-NIL path entry (0x50066f54) to an
	// unconditional dispose+create, so it disposed on the HOT already-current retain path too —
	// where live consumers still hold the handle -> freeing it = UAF (0x4400... ea).
	// WHY THE SIZE-GATE ONLY FORGED: it disposed on a synthetic size threshold, a cadence the flow
	// never issues.
	//
	// FAITHFUL HERE: splice 0x50066f54 to a trampoline that first REPLICATES the worker's own
	// already-current decision (mode word [$b9a]/[$b9e]/d3 compare, then $a5a fract compare,
	// exactly 0x50066f56..0x50066f7c). If already-current -> jmp back to the ORIGINAL reuse at
	// 0x50066f84 (hot path untouched, no dispose, no UAF). ONLY on a genuine REBUILD (mode or
	// fract mismatch -- "old handle exists, rebuild imminent") -> run the REAL 0x50067224 teardown
	// (which NILs the anchor BEFORE DisposeHandle -- ordering-safe) then the REAL create 0x50066fa8
	// (fresh 252B handle). So the handle is disposed+recreated per genuine rebuild rather than
	// grown-in-place forever: anchor goes cyclic (dispose->NIL->rebuild), size stays bounded, the
	// MoreMasters recycle churn stops. FAITHFUL to the ROM's own teardown mechanism, gated on the
	// ROM's own rebuild condition -- NOT a synthetic size cadence. The BOOT arbitrates whether a
	// rebuild-path dispose is genuinely reference-safe (the hot path certainly is left alone).
	{
		const char *e_acclcad = getenv("NS_M18_ACCL_DISPOSE_CADENCE");
		bool accl_cad_on = (e_acclcad && *e_acclcad && *e_acclcad != '0' && MachineProfileIsNewWorld());
		// Guard: never co-run with the crude poke (they share 0x2fd780 and the same seam).
		bool crude_on = (getenv("NS_M18_ACCL_DISPOSE") && *getenv("NS_M18_ACCL_DISPOSE")
		                 && *getenv("NS_M18_ACCL_DISPOSE") != '0');
		if (accl_cad_on && crude_on) {
			fprintf(stderr, "[#201-ACCL-DISPOSE-CADENCE] SKIPPED: NS_M18_ACCL_DISPOSE also set "
			        "(mutually exclusive — they share patch space 0x%06x)\n", ACCL_DISPOSE_CADENCE_PATCH_SPACE);
			fflush(stderr);
			accl_cad_on = false;
		}
		if (accl_cad_on)
			fprintf(stderr, "*** [#201-ACCL-DISPOSE-CADENCE] FAITHFUL dispose-cadence ENABLED — "
			        "already-current retain path untouched; genuine rebuilds run the REAL 0x50067224 "
			        "teardown + 0x50066fa8 create (anchor goes cyclic). Direction-2 build+test. ***\n");
		if (accl_cad_on && check_rom_patch_space(ACCL_DISPOSE_CADENCE_PATCH_SPACE, 0x80)) {
			// 60-byte trampoline @ 0x502fd780. Verified byte-exact against capstone m68k.
			static const uint8 accl_cad_tramp[0x3c] = {
				0x20,0x40,                         // movea.l d0,a0        ; a0 = handle
				0x20,0x50,                         // movea.l (a0),a0      ; a0 = *handle
				0x12,0x38,0x0b,0x9a,               // move.b  $b9a.w,d1
				0x02,0x41,0x00,0x01,               // andi.w  #$1,d1
				0x14,0x38,0x0b,0x9e,               // move.b  $b9e.w,d2
				0x02,0x42,0x00,0x02,               // andi.w  #$2,d2
				0x84,0x41,                         // or.w    d1,d2
				0x84,0x43,                         // or.w    d3,d2        ; d2 = current mode bits
				0xb4,0x58,                         // cmp.w   (a0)+,d2     ; vs stored mode word
				0x66,0x0e,                         // bne.b   rebuild(+0x2a)  ; mode mismatch
				0x08,0x02,0x00,0x00,               // btst.b  #$0,d2
				0x67,0x14,                         // beq.b   reuse(+0x36)    ; no-fract -> reuse
				0x32,0x38,0x0a,0x5a,               // move.w  $a5a.w,d1
				0xb2,0x58,                         // cmp.w   (a0)+,d1     ; fract compare
				0x67,0x0c,                         // beq.b   reuse(+0x36)    ; fract matches -> reuse
				// rebuild (+0x2a): genuine mode/fract change -> faithful teardown + fresh create
				0x4e,0xb9,0x50,0x06,0x72,0x24,     // jsr $50067224 (clr +0x1d6; anchor:=NIL; DisposeHandle)
				0x4e,0xf9,0x50,0x06,0x6f,0xa8,     // jmp $50066fa8 (NewHandleSys 252B, store anchor, build)
				// reuse (+0x36): already-current fast path, ORIGINAL in-place reuse (untouched)
				0x4e,0xf9,0x50,0x06,0x6f,0x84      // jmp $50066f84 (movea.l d0,a0; _SetHandleSize; ...)
			};
			uint8_t *tp = (uint8_t *)(ROMBaseHost + ACCL_DISPOSE_CADENCE_PATCH_SPACE);
			memcpy(tp, accl_cad_tramp, sizeof(accl_cad_tramp));
			// Locate the accl worker's retain-vs-create seam (same signature as the crude poke):
			// move.l $1d2(a0),d0 ; beq.b create(+0x54) ; movea.l d0,a0
			static const uint8 accl_seam2[8] = { 0x20,0x28,0x01,0xD2, 0x67,0x54, 0x20,0x40 };
			uint32 seam = find_rom_data(0x60000, 0x70000, accl_seam2, sizeof(accl_seam2));
			if (seam) {
				// Splice seam+6 = 0x50066f54 (the non-NIL retain-path entry `movea.l d0,a0`) to the
				// trampoline: jmp abs.l 0x502FD780 (6 bytes; overwrites 0x50066f54..0x50066f59, which
				// is only reached by fall-through from the beq at 0x50066f52 — no branch targets it).
				uint32 tramp_ea = 0x50000000u + ACCL_DISPOSE_CADENCE_PATCH_SPACE;
				uint8_t *ap = (uint8_t *)(ROMBaseHost + seam + 6);
				ap[0]=0x4E; ap[1]=0xF9;
				ap[2]=(tramp_ea>>24)&0xff; ap[3]=(tramp_ea>>16)&0xff; ap[4]=(tramp_ea>>8)&0xff; ap[5]=tramp_ea&0xff;
				fprintf(stderr, "[#201-ACCL-DISPOSE-CADENCE] spliced retain-path @ROM+0x%06x -> trampoline "
				        "@0x%08x (already-current REUSE 0x50066f84 | rebuild DISPOSE 0x50067224 + CREATE "
				        "0x50066fa8)\n", seam + 6, tramp_ea);
				fflush(stderr);
			} else {
				fprintf(stderr, "[#201-ACCL-DISPOSE-CADENCE] SKIPPED: accl retain-vs-create seam not found "
				        "in [0x60000,0x70000)\n");
				fflush(stderr);
			}
		} else if (accl_cad_on) {
			fprintf(stderr, "[#201-ACCL-DISPOSE-CADENCE] SKIPPED: patch space not free at 0x%06x\n",
			        ACCL_DISPOSE_CADENCE_PATCH_SPACE);
			fflush(stderr);
		}
	}

	// Replace .Sony driver
	bool preserved_native_floppy = false;
	sony_offset = find_rom_resource(FOURCC('D','R','V','R'), 4);
	if (ROMType == ROMTYPE_ZANZIBAR || ROMType == ROMTYPE_NEWWORLD)
		sony_offset = find_rom_resource(FOURCC('D','R','V','R'), 4, true);		// First DRVR 4 is .MFMFloppy
	if (sony_offset == 0) {
		sony_offset = find_rom_resource(FOURCC('n','d','r','v'), -20196);		// NewWorld 1.6 has "PCFloppy" ndrv
		if (sony_offset && MachineProfileIsNewWorld() && MachineNativeDisplayEnabled()) {
			/* The native-display fidelity path keeps the ROM installer and never enters
			 * OP_INSTALL_DRIVERS.  Rebranding this genuine PCFloppy ndrv as DRVR 4 and
			 * overwriting it with classic SheepShaver HLE drivers is therefore dead,
			 * destroys native ROM data, and embeds runtime-allocated TVector addresses
			 * into an otherwise sealable image.  Preserve the native bank exactly as the
			 * bank-absent parcels variants already do. */
			fprintf(stderr, "[ROMPATCH] PRESERVE native PCFloppy ndrv @%08lx "
			        "(NewWorld native-display profile; classic Sony bank retired)\n",
			        (unsigned long)sony_offset);
			preserved_native_floppy = true;
			sony_offset = 0;
		}
		if (sony_offset == 0) {
			// 9.0.1 parcels ROM: no DRVR 4 and no PCFloppy ndrv (verified against the
			// raw dump's resource map). This used to be a hard `return false` that
			// silently dropped the ENTIRE remaining EMUL_OP tail (Time Manager, ADBOp,
			// PowerOff, scrap, ...) — TRAP-TABLE-RECON.md Q2. Lenient mode: skip the
			// driver replacement only and resume the tail. Every write site in the
			// resumed tail below is verify-target-first (a find_rom_trap/find_rom_resource
			// result of 0 SKIPs with a banner, never writes at ROM offset 0).
			if (!g_rom_904_lenient && !preserved_native_floppy)
				return false;
			if (!preserved_native_floppy)
				fprintf(stderr, "[ROMPATCH] SKIP sony driver replacement (no DRVR 4 / PCFloppy ndrv in parcels) — EMUL_OP tail resumes\n");
		} else {
			lp = (uint32 *)(ROMBaseHost + rsrc_ptr + 8);
			*lp = htonl(FOURCC('D','R','V','R'));
			wp = (uint16 *)(ROMBaseHost + rsrc_ptr + 12);
			*wp = htons(4);
		}
	}
	if (sony_offset) {
	D(bug("sony_offset %08lx\n", sony_offset));
	memcpy((void *)(ROMBaseHost + sony_offset), sony_driver, sizeof(sony_driver));

	// Install .Disk and .AppleCD drivers
	memcpy((void *)(ROMBaseHost + sony_offset + 0x100), disk_driver, sizeof(disk_driver));
	memcpy((void *)(ROMBaseHost + sony_offset + 0x200), cdrom_driver, sizeof(cdrom_driver));

	// Install serial drivers
	gen_ain_driver( ROMBase + sony_offset + 0x300);
	gen_aout_driver(ROMBase + sony_offset + 0x400);
	gen_bin_driver( ROMBase + sony_offset + 0x500);
	gen_bout_driver(ROMBase + sony_offset + 0x600);

	// Copy icons to ROM
	SonyDiskIconAddr = ROMBase + sony_offset + 0x800;
	memcpy(ROMBaseHost + sony_offset + 0x800, SonyDiskIcon, sizeof(SonyDiskIcon));
	SonyDriveIconAddr = ROMBase + sony_offset + 0xa00;
	memcpy(ROMBaseHost + sony_offset + 0xa00, SonyDriveIcon, sizeof(SonyDriveIcon));
	DiskIconAddr = ROMBase + sony_offset + 0xc00;
	memcpy(ROMBaseHost + sony_offset + 0xc00, DiskIcon, sizeof(DiskIcon));
	CDROMIconAddr = ROMBase + sony_offset + 0xe00;
	memcpy(ROMBaseHost + sony_offset + 0xe00, CDROMIcon, sizeof(CDROMIcon));
	} // sony_offset

	// Patch driver install routine
	static const uint8 drvr_install_dat[] = {0xa7, 0x1e, 0x21, 0xc8, 0x01, 0x1c, 0x4e, 0x75};
	base = find_rom_data(0xb00, 0xd00, drvr_install_dat, sizeof(drvr_install_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	/* #2851 PK-6: newclassic also keeps the genuine routine. It has no classic
	 * .Sony/.Disk/.AppleCD bodies to install (no DRVR 4 home; the boot disk comes
	 * from D's separate seam), and replacing 0x500009c4 skipped the ROM display
	 * initializer 0x50000b54 and its _DisplayDispatch discovery pass, so the
	 * host-tree `video` node's ndrv was never opened (PK-5: video_doio=0, no VNC
	 * framebuffer). Receipted with the same line as the newworld branch. */
	if (base && ((MachineProfileIsNewWorld() && MachineNativeDisplayEnabled()) ||
	             MachineProfileIsNewClassic())) {
		/*
		 * #336: the old SheepShaver patch replaces the complete ROM routine at
		 * 0x500009c4 with OP_INSTALL_DRIVERS + RTS.  The NewWorld EmulOp handler
		 * correctly suppresses SheepShaver's classic .Sony/.Disk/.AppleCD HLE,
		 * but that also bypasses the ROM's own 0x50000b54 display initializer
		 * and its _DisplayDispatch selector-2 discovery pass.
		 *
		 * Once the native OF/PCI display endpoint and its NDRV are present,
		 * preserve the genuine routine.  The guest then owns enumeration,
		 * selection, driver installation, and open; no selected RegEntryID,
		 * driver-ref, DisplayID, or GDevice is authored here.
		 *
		 * The complete path is the NewWorld default after #336 acceptance;
		 * NS_M18_DISPLAY_DEVICE=0 preserves the legacy-patch recovery A/B.
		 */
		fprintf(stderr,
		        "[DISPLAY-DEVICE] native endpoint present: OP_INSTALL_DRIVERS ROM patch "
		        "retired; genuine NewWorld routine @%06lx runs\n",
		        (unsigned long)(base + 8));
	} else if (base) {
	D(bug("drvr_install %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base + 8);
	*wp++ = htons(M68K_EMUL_OP_INSTALL_DRIVERS);
	*wp = htons(M68K_RTS);
	} else fprintf(stderr, "[ROMPATCH] SKIP drvr_install (absent in parcels)\n");

	// Don't install serial drivers from ROM
	if (ROMType == ROMTYPE_ZANZIBAR || ROMType == ROMTYPE_NEWWORLD || ROMType == ROMTYPE_GOSSAMER) {
		uint32 serd_offset = find_rom_resource(FOURCC('S','E','R','D'), 0);
		if (serd_offset) {
			wp = (uint16 *)(ROMBaseHost + serd_offset);
			*wp = htons(M68K_RTS);
		} else
			// 9.0.1 parcels has no SERD 0 — the unguarded write would land M68K_RTS
			// at ROM offset 0 (the banked SERD-0 hazard, TRAP-TABLE-RECON.md).
			fprintf(stderr, "[ROMPATCH] SERD-0 GUARDED-SKIP (resource absent — would clobber ROM offset 0)\n");
	} else {
		uint32 sl05_offset = find_rom_resource(FOURCC('s','l','0','5'), 2);
		if (sl05_offset) {
			wp = (uint16 *)(ROMBaseHost + sl05_offset + 0xc4);
			*wp++ = htons(M68K_NOP);
			*wp++ = htons(M68K_NOP);
			*wp++ = htons(M68K_NOP);
			*wp++ = htons(M68K_NOP);
			*wp = htons(0x7000);			// moveq	#0,d0
			wp = (uint16 *)(ROMBaseHost + sl05_offset + 0x8ee);
			*wp = htons(M68K_NOP);
		} else
			fprintf(stderr, "[ROMPATCH] sl05-2 GUARDED-SKIP (resource absent — would clobber ROM offset 0xc4)\n");
	}
	uint32 nsrd_offset = find_rom_resource(FOURCC('n','s','r','d'), 1);
	if (nsrd_offset) {
		lp = (uint32 *)(ROMBaseHost + rsrc_ptr + 8);
		*lp = htonl(FOURCC('x','s','r','d'));
	}

	// Replace ADBOp()
	{
		uint32 adbop_offset = find_rom_trap(0xa07c);
		if (adbop_offset)
			memcpy(ROMBaseHost + adbop_offset, adbop_patch, sizeof(adbop_patch));
		else
			fprintf(stderr, "[ROMPATCH] ADBOp GUARDED-SKIP (find_rom_trap(0xa07c)=0 — would clobber ROM offset 0)\n");
	}

	// Replace Time Manager.
	// Two cases per trap:
	//  (a) find_rom_trap() nonzero (1.1/OldWorld/Zanzibar/Gossamer): upstream's in-place
	//      stub write over the ROM's own TM body (bodies verbatim from kanjitalk755/macemu
	//      rom_patches.cpp; unchanged behavior).
	//  (b) find_rom_trap() == 0: the 9.0.1 parcels ROM genuinely ships NULL trap-table-image
	//      entries for the whole TM cluster {0x58 InsTime/InsXTime, 0x59 RmvTime,
	//      0x5a PrimeTime, 0x93 Microseconds} — on real HW the TM is native-runtime-installed
	//      (parcels world, parked). TRAP-TABLE-RECON.md Q2/Q5. The unguarded upstream write
	//      would clobber ROM offset 0. Instead (NS_NW_TM_TRAPS, newworld): place upstream's
	//      exact stub bodies in TIME_MANAGER_PATCH_SPACE and populate the ROM-embedded
	//      trap-table IMAGE entries (at [ROM+0x22] + 0x1000 + 4*trap#) verify-zero-first;
	//      the guest's OWN installer (ROM 0xe0c8) then installs them into lowmem 0x400 at
	//      boot — both DR dispatch levels consume that same table (recon Q1).
	{
		// NS_NW_TM_TRAPS: NEWWORLD DEFAULT since the instime-fix acceptance battery
		// (FLIP-LAST: implemented default-OFF f808a7fb, flipped after acceptance went
		// green — [0x560]=ROMBase+0x2fd240 installed by the guest installer, InsXTime
		// dispatches into the stub, Enable60HzInts completes and returns to the boot
		// sequencer, SysError-12 park cleared; gated-off A/B reproduces the baseline
		// park signature exactly). Explicit-"0"-only opt-out, the
		// NS_NW_DR_R0_INVARIANT/NS_NW_SC_SURFACE polarity precedent (getenv+strcmp).
		/* #2847 PK-1: newclassic serves the Time Manager on the host too (S-A
		 * MISSING-NEEDED #1, the same image path; PK-1 run8 parked in SysError 12
		 * at InsXTime 0x5000e53a without it). Receipted. */
		const bool tm_traps_on = MachineFrontierGate("NS_NW_TM_TRAPS") || MachineProfileIsNewClassic();
		if (MachineProfileIsNewClassic())
			fprintf(stderr, "[PK-DEV] Time Manager HLE: InsTime/RmvTime/PrimeTime/Microseconds trap-image "
			        "entries -> EMUL_OP stubs at 0x%x (host Time Manager)\n", TIME_MANAGER_PATCH_SPACE);
		bool tm_space_ready = false;	// stub bodies written to patch space?
		uint32 stub_ofs[4] = {0, 0, 0, 0};	// ROM offsets of the 4 stub bodies
		struct { uint16 trap; uint8 kind; const char *name; } tm_traps[4] = {
			{0xa058, 0, "InsTime"},		// kind 0: EMUL_OP + rts
			{0xa059, 1, "RmvTime"},		// kind 1: sr-masked EMUL_OP
			{0xa05a, 2, "PrimeTime"},	// kind 2: sr-masked EMUL_OP
			{0xa093, 3, "Microseconds"},	// kind 3: EMUL_OP + rts
		};
		const uint16 tm_emul_op[4] = {M68K_EMUL_OP_INSTIME, M68K_EMUL_OP_RMVTIME,
		                              M68K_EMUL_OP_PRIMETIME, M68K_EMUL_OP_MICROSECONDS};
		for (int i = 0; i < 4; i++) {
			uint32 ofs = find_rom_trap(tm_traps[i].trap);
			if (ofs) {
				// (a) upstream in-place write (body verbatim)
				wp = (uint16 *)(ROMBaseHost + ofs);
				if (tm_traps[i].kind == 1 || tm_traps[i].kind == 2) {
					*wp++ = htons(0x40e7);		// move	sr,-(sp)
					*wp++ = htons(0x007c);		// ori	#$0700,sr
					*wp++ = htons(0x0700);
					*wp++ = htons(tm_emul_op[i]);
					*wp++ = htons(0x46df);		// move	(sp)+,sr
					*wp = htons(M68K_RTS);
				} else {
					*wp++ = htons(tm_emul_op[i]);
					*wp = htons(M68K_RTS);
				}
				continue;
			}
			if (!tm_traps_on) {
				fprintf(stderr, "[ROMPATCH] %s GUARDED-SKIP (find_rom_trap(0x%04x)=0, NS_NW_TM_TRAPS off — would clobber ROM offset 0)\n",
				        tm_traps[i].name, tm_traps[i].trap);
				continue;
			}
			// (b) image population path
			if (!tm_space_ready) {
				if (!check_rom_patch_space(TIME_MANAGER_PATCH_SPACE, 0x40)) {
					fprintf(stderr, "[ROMPATCH] tm_traps GUARDED-SKIP (patch space 0x%x not free — layout moved)\n",
					        TIME_MANAGER_PATCH_SPACE);
					continue;
				}
				// Stub bodies, upstream-verbatim (kanjitalk755/macemu rom_patches.cpp
				// "Replace Time Manager"), relocated into patch space:
				wp = (uint16 *)(ROMBaseHost + TIME_MANAGER_PATCH_SPACE);
				stub_ofs[0] = TIME_MANAGER_PATCH_SPACE + 0x00;	// InsTime/InsXTime (d1 = trap word)
				*wp++ = htons(M68K_EMUL_OP_INSTIME);
				*wp++ = htons(M68K_RTS);
				*wp++ = htons(M68K_NOP);
				*wp++ = htons(M68K_NOP);
				stub_ofs[1] = TIME_MANAGER_PATCH_SPACE + 0x08;	// RmvTime
				*wp++ = htons(0x40e7);		// move	sr,-(sp)
				*wp++ = htons(0x007c);		// ori	#$0700,sr
				*wp++ = htons(0x0700);
				*wp++ = htons(M68K_EMUL_OP_RMVTIME);
				*wp++ = htons(0x46df);		// move	(sp)+,sr
				*wp++ = htons(M68K_RTS);
				*wp++ = htons(M68K_NOP);
				*wp++ = htons(M68K_NOP);
				stub_ofs[2] = TIME_MANAGER_PATCH_SPACE + 0x18;	// PrimeTime
				*wp++ = htons(0x40e7);		// move	sr,-(sp)
				*wp++ = htons(0x007c);		// ori	#$0700,sr
				*wp++ = htons(0x0700);
				*wp++ = htons(M68K_EMUL_OP_PRIMETIME);
				*wp++ = htons(0x46df);		// move	(sp)+,sr
				*wp++ = htons(M68K_RTS);
				*wp++ = htons(M68K_NOP);
				*wp++ = htons(M68K_NOP);
				stub_ofs[3] = TIME_MANAGER_PATCH_SPACE + 0x28;	// Microseconds
				*wp++ = htons(M68K_EMUL_OP_MICROSECONDS);
				*wp = htons(M68K_RTS);
				tm_space_ready = true;
			}
			// Populate the trap-table image entry, verify-zero-first (entries proven
			// NULL on the raw 9.0.1 dump; nonzero means the layout moved — never overwrite).
			uint32 img = ReadMacInt32(ROMBase + 0x22);
			uint32 ent = img + 0x1000 + 4 * (tm_traps[i].trap & 0xff);	// OS table leg
			lp = (uint32 *)(ROMBaseHost + ent);
			if (ntohl(*lp) != 0) {
				fprintf(stderr, "[ROMPATCH] tm_traps %s GUARDED-SKIP (image entry @ROM+0x%x = %08x, expected 0 — layout moved)\n",
				        tm_traps[i].name, ent, ntohl(*lp));
				continue;
			}
			*lp = htonl(stub_ofs[tm_traps[i].kind]);
			fprintf(stderr, "[ROMPATCH] tm_traps: OS trap #0x%02x %s -> ROM+0x%x (EMUL_OP stub; guest installer 0xe0c8 installs at boot)\n",
			        tm_traps[i].trap & 0xff, tm_traps[i].name, stub_ofs[tm_traps[i].kind]);
		}
	}

	// Disable Egret Manager on Classic profiles only. On NewWorld this signature
	// is the live $A092 dispatch veneer:
	//
	//   move.l ([0x2010],0x18),-(sp)
	//   rts
	//
	// System's native PowerOff path reaches it after the runtime $A05B wrapper.
	// QEMU follows the intact veneer to the Cuda send routine; replacing it with
	// moveq #0/rts suppresses the guest-authored shutdown command. Keep the
	// historical Classic patch, but let the NewWorld ROM and Cuda model own the
	// authentic transport path.
	static const uint8 egret_dat[] = {0x2f, 0x30, 0x81, 0xe2, 0x20, 0x10, 0x00, 0x18};
	base = find_rom_data(0xa000, 0x10000, egret_dat, sizeof(egret_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
		if (MachineProfileIsNewWorld()) {
			fprintf(stderr, "[M3b] Egret dispatch veneer patch retired (newworld profile): authentic $A092/Cuda path @%06lx runs\n",
			        (unsigned long)base);
		} else if (MachineProfileIsNewClassic()) {
			/* #2851 PK-8: same noErr answer, but through an EMUL_OP so a guest-authored
			 * PSEUDO/POWERDOWN is not swallowed: newclassic has no Cuda model, and the
			 * System's native PowerOff reaches this veneer (above). OP_POWEROFF is reused
			 * (the sealed plan fixes the 68k selector set) and told apart by its PC. */
			wp = (uint16 *)(ROMBaseHost + base);
			*wp++ = htons(M68K_EMUL_OP_POWEROFF);
			*wp = htons(M68K_RTS);
			g_pk_egret_veneer = ROMBase + base;
			fprintf(stderr, "[PK-DEV] Egret veneer @%08x -> EMUL_OP (noErr; PSEUDO/POWERDOWN -> host "
			        "power-off intent)\n", (unsigned)g_pk_egret_veneer);
		} else {
			D(bug("egret %08lx\n", base));
			wp = (uint16 *)(ROMBaseHost + base);
			*wp++ = htons(0x7000);
			*wp = htons(M68K_RTS);
		}
	} else fprintf(stderr, "[ROMPATCH] SKIP egret (absent in parcels)\n");

	// Don't call FE0A opcode in Shutdown Manager
	static const uint8 shutdown_dat[] = {0x40, 0xe7, 0x00, 0x7c, 0x07, 0x00, 0x48, 0xe7, 0x3f, 0x00, 0x2c, 0x00, 0x2e, 0x01};
	base = find_rom_data(0x30000, 0x40000, shutdown_dat, sizeof(shutdown_dat));
	if (base == 0 && !g_rom_904_lenient) return false;
	if (base) {
	D(bug("shutdown %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);
	if (ROMType == ROMTYPE_ZANZIBAR)
		*wp = htons(M68K_RTS);
	else if (ntohs(wp[-4]) == 0x61ff)
		*wp = htons(M68K_RTS);
	else if (ntohs(wp[-2]) == 0x6700)
		wp[-2] = htons(0x6000);	// bra
	} else fprintf(stderr, "[ROMPATCH] SKIP shutdown (absent in parcels)\n");

	// Patch PowerOff() → trigger clean host exit via OP_POWEROFF
	{
		uint32 poweroff_offset = find_rom_trap(0xa05b);	// PowerOff()
		if (poweroff_offset) {
			wp = (uint16 *)(ROMBaseHost + poweroff_offset);
			*wp = htons(M68K_EMUL_OP_POWEROFF);
		} else
			fprintf(stderr, "[ROMPATCH] PowerOff GUARDED-SKIP (find_rom_trap(0xa05b)=0 — would clobber ROM offset 0)\n");
	}

	// #334 NewWorld ADB HLE/native compatibility seam (default ON; =0 disables).
	// HLE owns the ADB manager while the native Cuda ISR owns transport, parsing
	// and dequeue. Its request still requires a completion procedure, but calling
	// the displaced native-manager callback mixes owners and a real Power report
	// enters SysError. An F-line host operation is also not dispatchable from this
	// interrupt frame.
	//
	// Install a pure-68k adapter instead. Its registered-request buffer ABI is
	// selected by receive transport. Scripted device/code-data checks cover
	// these offsets; they do not execute the live callback or prove its A0.
	// The supported v02.28 lifecycle is the separate functional witness:
	// callback entry/count/retirement-veneer details remain unauthenticated.
	//
	//     passive: [0]=type, [1]=0x40, [2]=Talk-R0 cmd, [3..]=data
	//     active:  [0]=pre-wire latch, [1]=type, [2]=0x40, [3]=cmd, [4..]=data
	//
	// Select the HLE keyboard/mouse callback from [0xcf8], turn command/data into
	// the historical HLE [length,data...] view in place, and tail-call it. The
	// immediate command values are for the verified HLE keyboard@2/mouse@3
	// layout. main_unix.cpp fails closed if enumeration ever chooses another
	// layout. This callback executes entirely in the native 68k stream: no host
	// re-entry, deferred safe point, synthetic command, packet or IRQ.
	//
	// Guard both the original completion veneer and all 48 destination bytes.
	{
		const bool adb_hle_on = MachineFrontierGate("NS_M18_ADB_HLE_BRIDGE");
		const uint32 rom_completion_off = 0x98a2;
		const uint8 rom_completion_sig[] = {
			0x2f, 0x30, 0x81, 0xe2, 0x20, 0x10, 0x00, 0x24, 0x4e, 0x75
		};
		adb_hle_completion_proc = 0;
		adb_native_completion_proc = 0;
		if (adb_hle_on &&
		    memcmp(ROMBaseHost + rom_completion_off, rom_completion_sig,
		           sizeof(rom_completion_sig)) == 0 &&
		    check_rom_patch_space(ADB_HLE_CALLBACK_PATCH_SPACE, 0x30)) {
			// Passive body offsets below; active uses displacement3 and addq3
			// within the same46-byte body/48-byte reservation. No entry A0 mutation.
			// 0000  moveq #0,d0
			// 0002  move.b 2(a0),d0
			// 0006  moveq #4,d1             ; keyboard table offset
			// 0008  cmpi.b #$2c,d0          ; keyboard Talk-R0
			// 000c  beq.s select
			// 000e  cmpi.b #$3c,d0          ; mouse Talk-R0
			// 0012  bne.s done
			// 0014  moveq #16,d1            ; mouse table offset
			// 0016  movea.l $cf8,a3
			// 001a  movea.l 0(a3,d1.w),a1   ; HLE callback
			// 001e  movea.l 4(a3,d1.w),a2   ; HLE callback data
			// 0022  move.b #2,2(a0)         ; [len,data0,data1]
			// 0028  addq.l #2,a0
			// 002a  jmp (a1)                ; returns to native ISR caller
			// 002c  rts                     ; unknown command, fail closed
			const auto stub = AdbHleCallbackBytes(MachineProfileIsNewWorld() &&
			    MachineFrontierGate("NS_CUDA_SR_TIMER"));

			memcpy(ROMBaseHost + ADB_HLE_CALLBACK_PATCH_SPACE,
			       stub.data(), stub.size());
			adb_hle_completion_proc =
				ROMBase + ADB_HLE_CALLBACK_PATCH_SPACE;
			adb_native_completion_proc = ROMBase + rom_completion_off;
			fprintf(stderr, "[ADB-HLE] pure-68k completion installed at "
			        "%08x (native RX buffer -> HLE callback)\n",
			        (unsigned)adb_hle_completion_proc);
		} else if (adb_hle_on) {
			fprintf(stderr, "[ADB-HLE] pure-68k completion GUARDED-SKIP: "
			        "completion-signature=%s patch-space-free=%d\n",
			        memcmp(ROMBaseHost + rom_completion_off,
			               rom_completion_sig,
			               sizeof(rom_completion_sig)) == 0 ? "match" : "MISS",
			        check_rom_patch_space(ADB_HLE_CALLBACK_PATCH_SPACE, 0x30));
		}
	}

	// Patch VIA interrupt handler
	//
	// NS_M18_NW_NO_CLASSIC_VIAINT (#334, default-ON for NewWorld): suppress the three CLASSIC-Mac
	// via_int/via_int2/via_int3 patches on a NewWorld ROM.
	//
	// WHY: on our NewWorld parcels ROM all three patterns MISS their calibrated search
	// windows and are only rescued by the g_rom_904_lenient whole-image fallback
	// (via_int -> 0x00ef2c, via_int2 -> 0x00bbc8, via_int3 -> 0x00ec50; NS_ROM_LENIENT=1
	// is a ss-slot-boot default, so this is the DEFAULT running state).  They then rewrite
	// what is nominally the classic level-1 VIA handler into `moveq #2,d0`+NOPs and route
	// the 60Hz body into the classic OP_IRQ EMUL_OP.  OP_IRQ writes 0 to
	// [KernelDataAddr+0x67c], which on NewWorld is ECB+0x70 — the NK's interrupt-pending
	// cell; the OP_IRQ_NW variant below (emul_op.cpp) documents that exact write as NK-DEC-
	// scheduler-corrupting.  Precedent: the analogous NewWorld substitution at 0x5000ed08
	// (OP_IRQ_NW / NS_NW_VIA_IFR) was found to corrupt NK init and is deliberately a NO-OP
	// (see the block after via_int3).  The classic via_int trio never got that treatment.
	//
	// Hypothesis under test (#334): with a real periodic 60Hz VIA source
	// (NS_M18_CUDA_AUTOPOLL60), a delivered level-1 interrupt executes this classic-Mac
	// handler code inside a NanoKernel boot and wedges the boot.
	//
	// RESULT (2026-07-24 A/B, heavy-finder profile, 3 boots) — NOT A SUFFICIENT CAUSE:
	//   gate ON, no tick                    -> PASS, [READY] Finder @103.3s, 8.9M ATA reads
	//   gate ON  + AUTOPOLL60 + HOST_EOI    -> FAIL, 68k terminal spin `bra.b *` 0x500047ae
	//                                          (r24=0x500047b0), ATA reads=0, d0=3
	//   gate OFF + AUTOPOLL60 + HOST_EOI    -> FAIL, SAME spin 0x500047ae, ATA reads=0, d0=5
	// Suppressing the trio does not rescue the tick boot.  Byte-level check also showed all
	// three "RELOCATED" hits are semantically CORRECT sites in this ROM (0x5000ef2c = real
	// VIA IFR/IER read, 0x5000bbc8 = real 60Hz handler that does `addq.l #1,$16a.w` (Ticks),
	// 0x5000ec50 = real CHRP level-N dispatch table, entry 0 = level 1) — the lenient
	// fallback found the right code, not a false match.  Independently re-confirmed by the
	// r24 trajectory diff: with the trio suppressed, level 1 reaches the PRISTINE handler at
	// 0x5000ef2c and the boot still dies.
	//
	// ⚠ CONFOUND — READ BEFORE CITING THIS AS AN EXONERATION.  Both tick arms above armed the
	// source at t=0, which is INSIDE the fatal arming window discovered later the same day
	// (NS_M18_AUTOPOLL_ARM_AFTER_S: t=0/+30s/+60s all FAIL, +90s/+125s PASS).  Two cells that
	// both die inside a window that kills everything cannot separate the patches — this is a
	// floor effect.  The supportable claim is therefore "suppression does not rescue a boot
	// from the arming-window effect", i.e. the trio is NOT SUFFICIENT to explain the tick
	// failure.  It remained a contributing suspect until the real-event A/B below.
	//
	// DECISIVE REAL-EVENT A/B (#334, 2026-07-24): after HLE ADB enumeration enabled the
	// Cuda bridge, the patched arm took level 1 once but never reached the ROM Cuda SR
	// consumer (`sr_rx=0`) and left src 0x19 in service (`iacks=1 eois=0`).  Suppressing
	// these Classic patches made the same production Power-key down/up reports traverse
	// the pristine NewWorld IFR dispatcher: 10/10 SR bytes drained and src 0x19 balanced
	// 10 IACKs/10 EOIs with no pending or in-service bit.  This is the source-specific
	// consumer/dequeue proof the earlier fabricated-tick A/B could not provide.
	//
	// Keep the explicit `=0` override as a recovery/A-B lever.  Classic ROMs retain the
	// historical patches; only NewWorld defaults to its native dispatcher.
	const bool suppress_classic_viaint =
		MachineFrontierGate("NS_M18_NW_NO_CLASSIC_VIAINT") &&
		MachineProfileIsNewWorld() &&
		(ROMType == ROMTYPE_NEWWORLD);
	if (suppress_classic_viaint)
		fprintf(stderr, "[ROMPATCH] NS_M18_NW_NO_CLASSIC_VIAINT=1 — SUPPRESSING classic "
		        "via_int/via_int2/via_int3 patches on NewWorld ROM (#334 A/B)\n");

	static const uint8 via_int_dat[] = {0x70, 0x7f, 0xc0, 0x29, 0x1a, 0x00, 0xc0, 0x29, 0x1c, 0x00};
	base = suppress_classic_viaint ? 0 : find_rom_data(0x13000, 0x1c000, via_int_dat, sizeof(via_int_dat));
	if (base == 0 && !g_rom_904_lenient && !suppress_classic_viaint) return false;
	uint32 level1_int = 0;
	if (suppress_classic_viaint) {
		fprintf(stderr, "[ROMPATCH] SUPPRESSED via_int (NS_M18_NW_NO_CLASSIC_VIAINT)\n");
	} else if (base) {
	D(bug("via_int %08lx\n", base));
	level1_int = ROMBase + base;
	wp = (uint16 *)(ROMBaseHost + base);	// Level 1 handler
	*wp++ = htons(0x7002);			// moveq	#2,d0 (60Hz interrupt)
	*wp++ = htons(M68K_NOP);
	*wp++ = htons(M68K_NOP);
	*wp++ = htons(M68K_NOP);
	*wp = htons(M68K_NOP);
	} else fprintf(stderr, "[ROMPATCH] SKIP via_int (absent in parcels)\n");

	static const uint8 via_int2_dat[] = {0x13, 0x7c, 0x00, 0x02, 0x1a, 0x00, 0x4e, 0x71, 0x52, 0xb8, 0x01, 0x6a};
	base = find_rom_data(0x10000, 0x18000, via_int2_dat, sizeof(via_int2_dat));
	if (base == 0 && !g_rom_904_lenient && !suppress_classic_viaint) return false;
	if (base) {
		/* r24 is the 68k prefetch PC, two bytes past the executing opcode.
		 * The addq starts eight bytes into the matched signature and remains
		 * intact on both paths: the Classic patch replaces only the first four
		 * words; NewWorld suppresses that patch. Publishing it for both machine
		 * profiles lets the paired clock observer retire the legacy host rider
		 * only after this real ROM producer proves 60.15 Hz ownership. */
		ns_publish_guest_ticks_producer(ROMBase + base + 10u);   /* #2927 C4 3a: arms the route bit */
		fprintf(stderr, "[ROMPATCH] authentic guest Ticks producer r24=0x%08x "
		        "(signature-derived)\n", g_guest_ticks_instruction_r24);
	}
	if (suppress_classic_viaint) {
		fprintf(stderr, "[ROMPATCH] SUPPRESSED via_int2 (NS_M18_NW_NO_CLASSIC_VIAINT)\n");
	} else if (base) {
	D(bug("via_int2 %08lx\n", base));
	wp = (uint16 *)(ROMBaseHost + base);	// 60Hz handler
	*wp++ = htons(M68K_EMUL_OP_IRQ);
	*wp++ = htons(0x4a80);			// tst.l	d0
	*wp++ = htons(0x6700);			// beq		xxx
	*wp = htons(0xffe8);
	} else fprintf(stderr, "[ROMPATCH] SKIP via_int2 (absent in parcels)\n");

	if (suppress_classic_viaint) {
		// level1_int == 0 by construction above; state it explicitly so the log PROVES the
		// third patch was skipped; marker-present evidence distinguishes the skip from silence.
		fprintf(stderr, "[ROMPATCH] SUPPRESSED via_int3 (NS_M18_NW_NO_CLASSIC_VIAINT)\n");
	} else if (ROMType == ROMTYPE_NEWWORLD && level1_int) {
		static const uint8 via_int3_dat[] = {0x48, 0xe7, 0xf0, 0xf0, 0x76, 0x01, 0x60, 0x26};
		base = find_rom_data(0x15000, 0x19000, via_int3_dat, sizeof(via_int3_dat));
		if (base == 0 && !g_rom_904_lenient) return false;
		if (base) {
		D(bug("via_int3 %08lx\n", base));
		wp = (uint16 *)(ROMBaseHost + base);	// CHRP level 1 handler
		*wp++ = htons(M68K_JMP);
		*wp++ = htons((level1_int - 12) >> 16);
		*wp = htons((level1_int - 12) & 0xffff);
		} else fprintf(stderr, "[ROMPATCH] SKIP via_int3 (absent in parcels)\n");
	}

	/* #2851 PK-10: newclassic VBL rail stub. The live level-1 vector chain ends
	 * at 0x5000ed08 (PK-10 run1 RAM dump: [$64] -> 0x002881ea -> 0x00184330 ->
	 * 0x5000ed08), the NewWorld PendingInts dispatcher, which the via_int3
	 * patch above does not reach (it takes the first signature hit, 0xec50).
	 * Front that entry with a 32-byte stub that does what the original bytes
	 * and the dispatcher's first instruction do (save d0-d3/a0-a3, d3 = 1, bump
	 * the interrupt nest count at ([$2b6],$31c)), runs EMUL_OP_IRQ (d0 = a VBL
	 * tick is due), and if so calls the ROM 60 Hz body's VBLQueue walk at
	 * 0x5000bbd4 as a dispatched VIA handler would, then rejoins the dispatcher
	 * at 0x5000ed3e (PendingInts, then the exit pass). The via_int2 patch at
	 * 0x5000bbc8 must be present (byte-checked) but is not called.
	 * Safe on newclassic only: on NK profiles the NK pattern-scans these
	 * bytes (see below) and its own interrupt path owns the level. Fail-closed:
	 * both sites are byte-checked and the patch space must be free. */
	if (ROMType == ROMTYPE_NEWWORLD && PkVblRailEnabled()) {
		static const uint8 lvl1_dat[] = {0x48, 0xe7, 0xf0, 0xf0, 0x76, 0x01, 0x60, 0x26};
		/* walk = 0x5000bbd4, the body PAST its addq.l #1,Ticks: newclassic's
		 * guest keeps its own TB-derived Ticks (PK-10 run4: with the addq run,
		 * Ticks = wall ticks + served ticks, 2x), as NewWorld hardware, which
		 * has no VIA CA1 tick, never runs that addq. */
		const uint32 entry = 0xed08, body = 0xbbc8, walk = 0xbbd4, stub = 0x2fd840;
		static const uint8 walk_dat[] = {0x08, 0xf8, 0x00, 0x06, 0x01, 0x60};	// bset #6,$160
		const bool ok = !memcmp(ROMBaseHost + entry, lvl1_dat, sizeof(lvl1_dat)) &&
		                ntohs(*(uint16 *)(ROMBaseHost + body)) == M68K_EMUL_OP_IRQ &&
		                !memcmp(ROMBaseHost + walk, walk_dat, sizeof(walk_dat)) &&
		                check_rom_patch_space(stub, 0x20);
		if (ok) {
			wp = (uint16 *)(ROMBaseHost + stub);
			*wp++ = htons(0x48e7); *wp++ = htons(0xf0f0);			// movem.l d0-d3/a0-a3,-(a7)
			*wp++ = htons(0x7601);						// moveq #1,d3
			*wp++ = htons(0x52b0); *wp++ = htons(0x81e2);			// addq.l #1,([$2b6],$31c): the
			*wp++ = htons(0x02b6); *wp++ = htons(0x031c);			// dispatcher's own nest count (ed36)
			*wp++ = htons(M68K_EMUL_OP_IRQ);				// d0 = VBL tick due
			*wp++ = htons(0x4a80);						// tst.l d0
			*wp++ = htons(0x6706);						// beq.s +6 (skip the jsr)
			*wp++ = htons(0x4eb9);						// jsr ROMBase+walk
			*wp++ = htons((ROMBase + walk) >> 16); *wp++ = htons((ROMBase + walk) & 0xffff);
			*wp++ = htons(M68K_JMP);					// jmp ROMBase+0xed3e (after the addq)
			*wp++ = htons((ROMBase + entry + 0x36) >> 16); *wp = htons((ROMBase + entry + 0x36) & 0xffff);
			wp = (uint16 *)(ROMBaseHost + entry);
			*wp++ = htons(M68K_JMP);
			*wp++ = htons((ROMBase + stub) >> 16); *wp++ = htons((ROMBase + stub) & 0xffff);
			*wp = htons(M68K_NOP);
		}
		fprintf(stderr, "[PK-DEV] VBL rail stub %s: level-1 entry %08x -> stub %08x (OP_IRQ) -> VBL walk %08x "
		        "(no Ticks++) -> %08x\n", ok ? "INSTALLED" : "REFUSED (bytes/space mismatch)", ROMBase + entry,
		        ROMBase + stub, ROMBase + walk, ROMBase + entry + 0x36);
	}

	// NS_NW_VIA_IFR: M9 gate — VIA-IFR surface.
	//
	// The previous approach (replacing 0x5000ed08 with OP_IRQ_NW+rte) is WRONG:
	// those 8 bytes are read as DATA by the NK during boot (pattern scan); corrupting
	// them → NK fails to initialize → dec_expiries=5 stall.  The stall is the sole
	// symptom; removing the patch restores dec_expiries to baseline levels.
	//
	// M9 finding (session-4 probe campaign): the 68k handler at 0x5000ed08 does NOT
	// fire in the current boot, even in baseline.  Root cause chain (CORRECTED M10):
	//   1. NK EXT handler (0x50314880) checks r11.bit16 = EE bit (0x8000 mask), NOT PR.
	//      With M7 EE_RISER active, EE=1 during 68k execution → CGRP path IS reachable.
	//      (Session-4 PR-bit analysis was incorrect; Task A / NS_M6A_USER_MSR not needed.)
	//   2. CGRP+0x20 = 1 (a function pointer, never initialized by NK cold-start to a
	//      valid address) — CGRP delivery bails immediately.  This is the sole blocker.
	//
	// NS_NW_VIA_IFR=1 is now a no-op (gate kept; the M10/CGRP delivery approach it
	// once cross-referenced was falsified and removed in the M13 close-out — native
	// 68k interrupt delivery works, the "0x5000ED08 never runs" thesis was a
	// probe-granularity artifact; see docs/archive/2026-06/planning/M13-FINDINGS-interrupt-delivery.md).
	//
	// Analysis: docs/archive/2026-06/machine/VIA-IFR-RECON.md and
	// docs/archive/2026-06/planning/M13-FINDINGS-interrupt-delivery.md.
	if (ROMType == ROMTYPE_NEWWORLD && getenv("NS_NW_VIA_IFR") &&
	    strcmp(getenv("NS_NW_VIA_IFR"), "0") != 0) {
		fprintf(stderr,
		        "[VIA-IFR] NS_NW_VIA_IFR=1 — gate is currently a NO-OP.\n"
		        "[VIA-IFR]   See: docs/archive/2026-06/planning/"
		        "M13-FINDINGS-interrupt-delivery.md.\n");
	}

	// Patch ZeroScrap() for clipboard exchange with host OS
	uint32 zero_scrap = find_rom_trap(0xa9fc);	// ZeroScrap()
	if (zero_scrap) {
		wp = (uint16 *)(ROMBaseHost + ZERO_SCRAP_PATCH_SPACE);
		*wp++ = htons(M68K_EMUL_OP_ZERO_SCRAP);
		*wp++ = htons(M68K_JMP);
		*wp++ = htons((ROMBase + zero_scrap) >> 16);
		*wp++ = htons((ROMBase + zero_scrap) & 0xffff);
		base = ROMBase + ReadMacInt32(ROMBase + 0x22);
		WriteMacInt32(base + 4 * (0xa9fc & 0x3ff), ZERO_SCRAP_PATCH_SPACE);
	} else
		fprintf(stderr, "[ROMPATCH] ZeroScrap GUARDED-SKIP (find_rom_trap(0xa9fc)=0 — stub would jmp ROMBase+0)\n");

	// Patch PutScrap() for clipboard exchange with host OS
	uint32 put_scrap = find_rom_trap(0xa9fe);	// PutScrap()
	if (put_scrap) {
		wp = (uint16 *)(ROMBaseHost + PUT_SCRAP_PATCH_SPACE);
		*wp++ = htons(M68K_EMUL_OP_PUT_SCRAP);
		*wp++ = htons(M68K_JMP);
		*wp++ = htons((ROMBase + put_scrap) >> 16);
		*wp++ = htons((ROMBase + put_scrap) & 0xffff);
		base = ROMBase + ReadMacInt32(ROMBase + 0x22);
		WriteMacInt32(base + 4 * (0xa9fe & 0x3ff), PUT_SCRAP_PATCH_SPACE);
	} else
		fprintf(stderr, "[ROMPATCH] PutScrap GUARDED-SKIP (find_rom_trap(0xa9fe)=0 — stub would jmp ROMBase+0)\n");

	// Patch GetScrap() for clipboard exchange with host OS
	uint32 get_scrap = find_rom_trap(0xa9fd);	// GetScrap()
	if (get_scrap) {
		/* #3741: the same staged-import replay stub the sealed plan publishes,
		 * so the legacy (non-sealed) path never runs ZeroScrap/PutScrap nested
		 * inside the EmulOp either. OP_GET_SCRAP refuses any entry without the
		 * stub's magic, so there is no legacy 8-byte form left to fall back to. */
		const std::vector<uint8_t> stub =
			ScrapImportStubBytes(M68K_EMUL_OP_GET_SCRAP, ROMBase + get_scrap);
		memcpy(ROMBaseHost + GET_SCRAP_PATCH_SPACE, &stub[0], stub.size());
		base = ROMBase + ReadMacInt32(ROMBase + 0x22);
		WriteMacInt32(base + 4 * (0xa9fd & 0x3ff), GET_SCRAP_PATCH_SPACE);
	} else
		fprintf(stderr, "[ROMPATCH] GetScrap GUARDED-SKIP (find_rom_trap(0xa9fd)=0 — stub would jmp ROMBase+0)\n");

	// Independent, validated reservation; never reuse clipboard or callback code.
	if (MachineProfileIsNewWorld() &&
	    check_rom_patch_space(kVolumeMountStubOffset, kVolumeMountStubValidation)) {
		const std::vector<uint8_t> stub = VolumeMountStubBytes(
			M68K_EMUL_OPCODE_BASE + M68K_EMUL_SELECTOR_VOLUME_MOUNT);
		memcpy(ROMBaseHost + kVolumeMountStubOffset, &stub[0], stub.size());
	}

	// Patch SynchIdleTime() for NewWorld even when idlewait is disabled:
	// OP_IDLE_TIME is its mandatory post-startup service seam. The preference
	// controls only whether that service sleeps the host. Preserve the historical
	// OldWorld idlewait=false path byte-for-byte (#397 red-team finding).
	if (MachineProfileIsNewWorld() || PrefsFindBool("idlewait")) {
		base = find_rom_trap(0xabf7);						// SynchIdleTime()
		if (base) {
			base += 4;
			wp = (uint16 *)(ROMBaseHost + base);
			D(bug("SynchIdleTime at %08lx\n", base));
			if (ntohs(*wp) == 0x2078) {					// movea.l	ExpandMem,a0
				*wp++ = htons(M68K_EMUL_OP_IDLE_TIME);
				*wp = htons(M68K_NOP);
			}
			else if (ntohs(*wp) == 0x70fe)				// moveq	#-2,d0
				*wp++ = htons(M68K_EMUL_OP_IDLE_TIME_2);
			else {
				fprintf(stderr, "[ROMPATCH] SynchIdleTime patch not installed "
					"(unrecognized trap-target+4 pattern: 0x%04x -- NewWorld JSR-based "
					"trap shape not yet matched, see #1187)\n", ntohs(*wp));
				/* #1187: this is the legacy patch_68k() path (an unadmitted ROM under
				 * NS_ROM_LENIENT, or a genuine OldWorld boot) failing its OWN
				 * SynchIdleTime pattern match -- unlike an admitted NewWorld ROM
				 * (which installs the same OP_IDLE_TIME seam via a separate,
				 * independent sealed-cutover site, rom_compat_plan.hpp, and works
				 * fine even when this legacy pattern misses), a boot that reaches
				 * here with no sealed-cutover fallback genuinely has no OP_IDLE_TIME
				 * hook installed. Say so at the point we know it. */
				if (MachineEnvFlag("NS_E2E_SHUTDOWN_PAUSE_AT_MODAL"))
					fprintf(stderr,
					        "[ROMPATCH] NS_E2E_SHUTDOWN_PAUSE_AT_MODAL is set but this legacy "
					        "SynchIdleTime patch failed to match -- if this boot has no sealed-cutover "
					        "fallback installing the same hook, expect a hang, not a clean failure.\n");
			}
		} else
			fprintf(stderr, "[ROMPATCH] SynchIdleTime GUARDED-SKIP (find_rom_trap(0xabf7)=0 — would patch ROM offset 4)\n");
	}

	// Construct list of all sifters used by sound components in ROM
	D(bug("Searching for sound components with type sdev in ROM\n"));
	uint32 thing = find_rom_resource(FOURCC('t','h','n','g'));
	while (thing) {
		thing += ROMBase;
		D(bug(" found %c%c%c%c %c%c%c%c\n", ReadMacInt8(thing), ReadMacInt8(thing + 1), ReadMacInt8(thing + 2), ReadMacInt8(thing + 3), ReadMacInt8(thing + 4), ReadMacInt8(thing + 5), ReadMacInt8(thing + 6), ReadMacInt8(thing + 7)));
		if (ReadMacInt32(thing) == FOURCC('s','d','e','v') && ReadMacInt32(thing + 4) == FOURCC('s','i','n','g')) {
			WriteMacInt32(thing + 4, FOURCC('a','w','g','c'));
			D(bug(" found sdev component at offset %08x in ROM\n", thing));
			AddSifter(ReadMacInt32(thing + componentResType), ReadMacInt16(thing + componentResID));
			if (ReadMacInt32(thing + componentPFCount))
				AddSifter(ReadMacInt32(thing + componentPFResType), ReadMacInt16(thing + componentPFResID));
		}
		thing = find_rom_resource(FOURCC('t','h','n','g'), 4711, true);
	}

	// Patch component code
	D(bug("Patching sifters in ROM\n"));
	const int sifter_limit = (num_sifters < 0) ? 0 : (num_sifters > kMaxSifters ? kMaxSifters : num_sifters);
	for (int i=0; i<sifter_limit; i++) {
		if ((thing = find_rom_resource(sifter_list[i].type, sifter_list[i].id)) != 0) {
			D(bug(" patching type %08x, id %d\n", sifter_list[i].type, sifter_list[i].id));
			// Install 68k glue code
			uint16 *wp = (uint16 *)(ROMBaseHost + thing);
			*wp++ = htons(0x4e56); *wp++ = htons(0x0000);	// link a6,#0
			*wp++ = htons(0x48e7); *wp++ = htons(0x8018);	// movem.l d0/a3-a4,-(a7)
			*wp++ = htons(0x266e); *wp++ = htons(0x000c);	// movea.l $c(a6),a3
			*wp++ = htons(0x286e); *wp++ = htons(0x0008);	// movea.l $8(a6),a4
			*wp++ = htons(M68K_EMUL_OP_AUDIO_DISPATCH);
			*wp++ = htons(0x2d40); *wp++ = htons(0x0010);	// move.l d0,$10(a6)
			*wp++ = htons(0x4cdf); *wp++ = htons(0x1801);	// movem.l (a7)+,d0/a3-a4
			*wp++ = htons(0x4e5e);							// unlk a6
			*wp++ = htons(0x4e74); *wp++ = htons(0x0008);	// rtd #8
		}
	}
	
	return true;
}


/*
 *  Install .Sony, disk and CD-ROM drivers
 */

void InstallDrivers(void)
{
	D(bug("Installing drivers...\n"));
	M68kRegisters r;
	SheepArray<SIZEOF_IOParam> pb_var;
	const uintptr pb = pb_var.addr();
	// NOTE: NS_FORCE_ALTIVEC probe was here but InstallDrivers is TOO EARLY — Gestalt('ppcf')
	// returns gestaltUndefSelectorErr (0xEA51) because the System registers 'ppcf' later in
	// boot. The probe now lives at OP_IDLE_TIME (emul_op.cpp), which fires only once the System
	// is fully up and idle. See task #26.

#if DISABLE_SCSI
	// Setup fake SCSI Globals
	r.d[0] = 0x1000;
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	uint32 scsi_globals = r.a[0];
	D(bug("Fake SCSI globals at %08lx\n", scsi_globals));
	WriteMacInt32(0xc0c, scsi_globals);	// Set SCSIGlobals
#endif

	// Install floppy driver
	if (ROMType == ROMTYPE_NEWWORLD || ROMType == ROMTYPE_GOSSAMER) {

		// Force installation of floppy driver with NewWorld and Gossamer ROMs
		r.a[0] = ROMBase + sony_offset;
		r.d[0] = (uint32)SonyRefNum;
		Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
		r.a[0] = ReadMacInt32(ReadMacInt32(0x11c) + ~SonyRefNum * 4);	// Get driver handle from Unit Table
		Execute68kTrap(0xa029, &r);		// HLock()
		uint32 dce = ReadMacInt32(r.a[0]);
		WriteMacInt32(dce + dCtlDriver, ROMBase + sony_offset);
		WriteMacInt16(dce + dCtlFlags, SonyDriverFlags);
	}

	// Open .Sony driver
	SheepString sony_str("\005.Sony");
	WriteMacInt8(pb + ioPermssn, 0);
	WriteMacInt32(pb + ioNamePtr, sony_str.addr());
	r.a[0] = pb;
	Execute68kTrap(0xa000, &r);		// Open()

	// Install disk driver
	r.a[0] = ROMBase + sony_offset + 0x100;
	r.d[0] = (uint32)DiskRefNum;
	Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
	r.a[0] = ReadMacInt32(ReadMacInt32(0x11c) + ~DiskRefNum * 4);	// Get driver handle from Unit Table
	Execute68kTrap(0xa029, &r);		// HLock()
	uint32 dce = ReadMacInt32(r.a[0]);
	WriteMacInt32(dce + dCtlDriver, ROMBase + sony_offset + 0x100);
	WriteMacInt16(dce + dCtlFlags, DiskDriverFlags);

	// Open disk driver
	SheepString disk_str("\005.Disk");
	WriteMacInt32(pb + ioNamePtr, disk_str.addr());
	r.a[0] = pb;
	Execute68kTrap(0xa000, &r);		// Open()

	// Install CD-ROM driver unless nocdrom option given
	if (!PrefsFindBool("nocdrom")) {

		// Install CD-ROM driver
		r.a[0] = ROMBase + sony_offset + 0x200;
		r.d[0] = (uint32)CDROMRefNum;
		Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
		r.a[0] = ReadMacInt32(ReadMacInt32(0x11c) + ~CDROMRefNum * 4);	// Get driver handle from Unit Table
		Execute68kTrap(0xa029, &r);		// HLock()
		dce = ReadMacInt32(r.a[0]);
		WriteMacInt32(dce + dCtlDriver, ROMBase + sony_offset + 0x200);
		WriteMacInt16(dce + dCtlFlags, CDROMDriverFlags);

		// Open CD-ROM driver
		SheepString apple_cd("\010.AppleCD");
		WriteMacInt32(pb + ioNamePtr, apple_cd.addr());
		r.a[0] = pb;
		Execute68kTrap(0xa000, &r);		// Open()
	}

	// Install serial drivers
	r.a[0] = ROMBase + sony_offset + 0x300;
	r.d[0] = (uint32)-6;
	Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
	r.a[0] = ReadMacInt32(ReadMacInt32(0x11c) + ~(-6) * 4);	// Get driver handle from Unit Table
	Execute68kTrap(0xa029, &r);		// HLock()
	dce = ReadMacInt32(r.a[0]);
	WriteMacInt32(dce + dCtlDriver, ROMBase + sony_offset + 0x300);
	WriteMacInt16(dce + dCtlFlags, 0x4d00);

	r.a[0] = ROMBase + sony_offset + 0x400;
	r.d[0] = (uint32)-7;
	Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
	r.a[0] = ReadMacInt32(ReadMacInt32(0x11c) + ~(-7) * 4);	// Get driver handle from Unit Table
	Execute68kTrap(0xa029, &r);		// HLock()
	dce = ReadMacInt32(r.a[0]);
	WriteMacInt32(dce + dCtlDriver, ROMBase + sony_offset + 0x400);
	WriteMacInt16(dce + dCtlFlags, 0x4e00);

	r.a[0] = ROMBase + sony_offset + 0x500;
	r.d[0] = (uint32)-8;
	Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
	r.a[0] = ReadMacInt32(ReadMacInt32(0x11c) + ~(-8) * 4);	// Get driver handle from Unit Table
	Execute68kTrap(0xa029, &r);		// HLock()
	dce = ReadMacInt32(r.a[0]);
	WriteMacInt32(dce + dCtlDriver, ROMBase + sony_offset + 0x500);
	WriteMacInt16(dce + dCtlFlags, 0x4d00);

	r.a[0] = ROMBase + sony_offset + 0x600;
	r.d[0] = (uint32)-9;
	Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
	r.a[0] = ReadMacInt32(ReadMacInt32(0x11c) + ~(-9) * 4);	// Get driver handle from Unit Table
	Execute68kTrap(0xa029, &r);		// HLock()
	dce = ReadMacInt32(r.a[0]);
	WriteMacInt32(dce + dCtlDriver, ROMBase + sony_offset + 0x600);
	WriteMacInt16(dce + dCtlFlags, 0x4e00);
}


// ============================================================================
// #194 disk-load substrate - Path-1 classic .Disk producer (NS_M18_DISK_CLASSIC)
// ============================================================================
//
// WHY THIS EXISTS (the #194 need it serves):
//   Epic #194 (disk-load substrate) needs the boot disk's Drive Queue Element linked
//   into low memory [0x308] so a NewWorld Mac OS mount can discover the boot volume.
//   On NewWorld the full classic InstallDrivers() is skipped (#42: its nested driver
//   installs hang in a re-entrant Execute68kTrap). This installs ONLY the .Disk driver
//   so the *guest's own* ROM Device-Manager Open runs _AddDrive ($A04E) and builds the
//   DQE, backed by the synchronous host block reader in shared/disk.cpp.
//
// WHY THIS WAY (the design choice):
//   Sequence-faithful, not a forge. The DQE at [0x308] is written by REAL ROM AddDrive
//   68k code (spike measured the writer at r24=0x500009c8 via [WATCH], never a host
//   store). We reuse the exact 8.6 install mechanism; the ONLY NewWorld-specific work is
//   relocating the .Disk EMUL_OP stub into guest system heap, because 9.0.1 "parcels"
//   ROMs have sony_offset==0 (no ROM stub slot to memcpy into, unlike OldWorld).
//
// ALTERNATIVES CONSIDERED AND REJECTED:
//   (a) Native dev_ata MMIO transport (Path 2) - NO-GO, measured (A2 bakeoff §5b):
//       enabling NS_M18_DEV_ATA on a live HEAVY boot gave dev-ata reads=0 across the run.
//       The boot .dsk is bare HFS with no APM/Apple_Driver_ATA partition to load, and real
//       keylargo drives data over DBDMA, which dev_ata's polled-PIO Data port does not
//       model. A faithful native ATA ndrv is a much larger, oracle-unvalidated build.
//   (b) Host-writing [0x308]/[0x210]/the DCE directly - that IS the #209 forge: the host
//       fabricates the very signal ("drive queued") meant to prove the guest succeeded.
//   (c) Restoring the ROM's own bypassed .ATALoad/_AddDrive earlier in StartBoot -
//       rejected: the decisive StartInit disasm (A2 §5c) shows .ATALoad is DOWNSTREAM of
//       the #201 park, so injecting it early is both a sequence-forge and mechanically
//       inert (the boot parks before reaching it).
//
// HISTORY - the blocker that parked this, and the measurement that cleared it (#1010):
//   This shipped in PR #211 blocked by #201, a #194-gated deadlock: the boot parked at the
//   accl heap-walk 0x50035fd0, UPSTREAM of _MountVol, so a drive queued at InstallDrivers
//   time was never scanned. #201 closed 2026-07-12 and #194 closed 2026-07-24; the function
//   was left with its only caller inside the OP_INSTALL_DRIVERS handler, which the NewWorld
//   native-display profile never installs, so NS_M18_DISK_CLASSIC was inert there.
//   #1009's second spike called it from the idle seam on a settled desktop instead and
//   measured the whole chain working: install clean, _AddDrive builds a second DQE beside
//   Apple's, the guest issues Control(65 accRun) of its own accord, the volume mounts, and
//   the guest's Desktop Manager builds real Desktop DB/DF files on it. #1010 turns that into
//   a product call site (ns_disk_classic_nw_install_tick() below).
//
//   Gated NS_M18_DISK_CLASSIC (default OFF), NewWorld-only. OldWorld/paravirtual boots
//   never reach this branch (InstallDrivers() runs the full classic install there), so
//   they are byte-identical by construction.
//
// REFERENCES: A2 Task-0 docs/archive/2026-07/planning/newsheep/2026-07-09-substrate-A2-producer-task0.md;
//   PR #211 (https://github.com/khawkins98/NewSheep/pull/211); issues #194, #1009, #1010.
// ----------------------------------------------------------------------------

// Choose a Unit Table slot for the supplementary .Disk driver.
//
// WHY NOT DiskRefNum: ExtFS stamps DiskRefNum (-63, unit 62) onto its own drive-queue
// element while owning NO unit table entry (extfs.cpp, `AddDrive` call).  While unit 62
// is empty that label points at nothing.  Installing here would make it real, so a
// Device-Manager request routed by ExtFS's DQE refnum would land in DiskPrime() for a
// drive this driver does not own.  #1009's spike survived three boots sharing -63, but
// never exercised ExtFS I/O afterwards; picking a genuinely free unit removes the
// collision by construction instead of relying on that survival.
//
// #1650 NOTE: unit 62 stays excluded HERE on purpose.  The one installer allowed to fill it is
// ns_extfs_disk_unit62_tick() (NS_EXTFS_DISK_UNIT62), which restores upstream's "-63 always has
// a live .Disk" invariant only for an EMPTY backend.  This picker serves the supplementary
// volume path, whose driver DOES own drives, and the two are mutually exclusive by admission.
// #38: the NS_EXTFS_SINGLE_DISK_OWNER owner also takes its unit from here (never 62), and
// ExtFS then labels Unix with that unit (ExtFSUnixDriveRefNum()), so the label and a real
// driver agree without touching unit 62, which on app Macs holds Apple's .AppleCD.
//
// Returns 0 (never a guessed refnum) when the unit table cannot be read or has no free
// slot, so the caller aborts rather than installing over something live.
static int16 ns_disk_classic_pick_refnum(void)
{
	const uint32 utable = ReadMacInt32(0x11c);		// UTableBase
	const uint32 count = ReadMacInt16(0x1d2);		// UnitNtryCnt
	if (utable == 0 || count == 0 || count > 512) {
		fprintf(stderr, "[DISK-CLASSIC] refnum: CANNOT MEASURE unit table "
		        "(UTableBase=0x%08x UnitNtryCnt=%u) - refusing to install\n",
		        (unsigned)utable, (unsigned)count);
		return 0;
	}

	// Search downward from the top of the table: high units are the ones the Device
	// Manager itself hands out to dynamically installed drivers, so taking one cannot
	// squat a low refnum a ROM driver expects to own.
	for (uint32 unit = count; unit-- > 0; ) {
		if (unit == (uint32)~DiskRefNum)
			continue;				// unit 62 - see WHY NOT DiskRefNum above
		if (ReadMacInt32(utable + unit * 4) != 0)
			continue;				// slot is live
		const int16 refnum = (int16)~(int16)unit;
		fprintf(stderr, "[DISK-CLASSIC] refnum: unit %u is free -> refnum %d "
		        "(UTableBase=0x%08x UnitNtryCnt=%u, unit %u reserved for the ExtFS DQE label)\n",
		        (unsigned)unit, (int)refnum, (unsigned)utable, (unsigned)count,
		        (unsigned)~DiskRefNum);
		return refnum;
	}

	fprintf(stderr, "[DISK-CLASSIC] refnum: NO free unit among %u entries - refusing to install\n",
	        (unsigned)count);
	return 0;
}

// Relocate-and-install `.Disk` at a caller-chosen refnum, then Open it.  Factored out of
// InstallDiskClassicNW() for #1650, which installs at DiskRefNum (-63) instead of a free unit.
// The mechanics are unchanged; the caller owns the choice of unit and its justification.
static uint32 g_shared_owner_generation = 1;
static uint16 g_shared_owner_sysv = 0;
static NsSharedOwnerRecord g_shared_owner = { NS_SHARED_OWNER_WAIT, 1, 0, 0, 0, 0 };
// -1 = unread for current boot generation; 0 = disabled; 1 = enabled (latched
// once guest sysv is known so idle-tick callers avoid per-tick getenv/prefs).
static int g_shared_owner_requested = -1;

uint32 ns_shared_disk_owner_generation(void)
{
	return g_shared_owner_generation;
}

bool ns_shared_disk_owner_requested(void)
{
	if (g_shared_owner_requested >= 0)
		return g_shared_owner_requested != 0;
	const char *gate = getenv("NS_EXTFS_SINGLE_DISK_OWNER");
	if (!gate || strcmp(gate, "1") != 0) {
		g_shared_owner_requested = 0;
		return false;
	}
	const bool has_extfs_roots = ss_extfs_has_roots();
	const char *classic = getenv("NS_M18_DISK_CLASSIC");
	const char *image = getenv("NS_M18_DISK_CLASSIC_IMAGE");
	const bool classic_armed = (!classic || !*classic || atoi(classic) != 0) &&
		((classic && *classic) || (image && *image));
	const bool requested = MachineProfileIsNewWorld() && RomCompatIsV0228() && has_extfs_roots &&
		classic_armed && MachineFrontierGate("NS_EXTFS_DISK_UNIT62");
	if (!requested || g_shared_owner_sysv != 0)
		g_shared_owner_requested = requested ? 1 : 0;
	return requested;
}

static bool ns_shared_owner_ram(uint32 addr, uint32 bytes)
{
	return addr != 0 && (uint64)addr >= RAMBase &&
		(uint64)addr + bytes <= (uint64)RAMBase + RAMSize;
}

// Read the unit-table slot for `refnum`, the unit the owner was (or will be) installed
// at.  #38: this used to be hard-wired to unit 62; the owner now sits at a free unit
// chosen by ns_disk_classic_pick_refnum(), so every check names the recorded unit.
// Refuses (false) for unit 62 itself as well as for unreadable spans, so no owner
// check can be satisfied by whatever driver the guest keeps at -63.
// #169 note on the plain ReadMacInt of UTableBase/UnitNtryCnt here, where the
// restore scan uses DiskRestoreReadGuest(): every caller of this function
// (ns_shared_disk_owner_status, ExtFSUnixDriveRefNum, the preflight and the
// checked installer) runs from the Process Manager idle service or the ExtFS
// install nested in it, i.e. on the CPU thread inside an EmulOp handler, where
// ReadMacInt is the guest's own translated view.  The restore scan cannot use
// this function precisely because it also runs outside that scope.
static bool ns_shared_owner_slot(int16 refnum, uint32 *handle, uint32 *dce)
{
	if (!ns_shared_owner_refnum_ok(refnum)) return false;
	const uint32 unit = (uint32)(uint16)~refnum;
	const uint32 table = ReadMacInt32(0x11c);
	const uint32 count = ReadMacInt16(0x1d2);
	if (unit >= count || count > 512 || !ns_shared_owner_ram(table, count * 4)) return false;
	*handle = ReadMacInt32(table + unit * 4);
	*dce = 0;
	if (*handle == 0) return true;
	if (!ns_shared_owner_ram(*handle, 4)) return false;
	*dce = ReadMacInt32(*handle);
	return ns_shared_owner_ram(*dce, dCtlRefNum + 2);
}

int ns_shared_disk_owner_status(uint16 sysv)
{
	g_shared_owner_sysv = sysv;
	const NsSharedOwnerPhase scope = ns_shared_owner_scope(ns_shared_disk_owner_requested(),
		true, true, true, true, true, sysv);
	// #38: say once per generation when an explicit opt-in lands outside the supported
	// scope.  That case was already the classic path (OFF); this only names it.
	static uint32 scope_noted_generation = 0;
	if (scope == NS_SHARED_OWNER_OFF && sysv != 0 &&
	    scope_noted_generation != g_shared_owner_generation) {
		scope_noted_generation = g_shared_owner_generation;
		const char *gate = getenv("NS_EXTFS_SINGLE_DISK_OWNER");
		if (gate && strcmp(gate, "1") == 0)
			fprintf(stderr, "[EXTFS-SINGLE-OWNER] FALLBACK classic reason=unsupported-scope "
			        "sysv=0x%04x generation=%u\n", (unsigned)sysv, (unsigned)g_shared_owner_generation);
	}
	if (scope != NS_SHARED_OWNER_VERIFIED) return scope;
	// #38: a request refused before any guest mutation runs the classic path for the
	// rest of this generation, so every caller is told OFF.
	if (g_shared_owner.phase == NS_SHARED_OWNER_FALLBACK) return NS_SHARED_OWNER_OFF;
	if (g_shared_owner.phase == NS_SHARED_OWNER_VERIFIED) {
		uint32 handle = 0, dce = 0;
		const bool readable = ns_shared_owner_slot(g_shared_owner.refnum, &handle, &dce);
		const uint32 stub = readable && dce ? ReadMacInt32(dce + dCtlDriver) : 0;
		if (!readable || !dce ||
		    !ns_shared_owner_dce_flags(ReadMacInt16(dce + dCtlFlags), DiskDriverFlags) ||
		    (int16)ReadMacInt16(dce + dCtlRefNum) != g_shared_owner.refnum ||
		    !ns_shared_owner_matches(g_shared_owner, g_shared_owner_generation,
			handle, dce, stub, DiskDrvrRefNum, DiskDriverIsOpen())) {
			g_shared_owner.phase = NS_SHARED_OWNER_FAILED;
			fprintf(stderr, "[EXTFS-SINGLE-OWNER] FAILED owner changed; further owner operations refused\n");
		}
	}
	return g_shared_owner.phase;
}

// #38: the refnum ExtFS stamps on the Unix drive-queue element (shared/extfs.cpp,
// AddDrive).  Only a VERIFIED single owner (re-checked here, at the moment of
// labelling) moves the label to the owner's actual unit, so Unix's label names a
// live .Disk that ExtFS's drive coexists with.  Every other case, including OldWorld,
// New Classic, single-owner OFF/FALLBACK/FAILED, keeps the historical DiskRefNum
// (-63).  What this does NOT establish: that the owner .Disk answers Unix-drive
// requests usefully (it answers nsDrvErr for drives it does not hold, disk.cpp
// get_drive_info), or anything about a -63 label on the classic path, which still
// names whatever sits at unit 62 (on app Macs, .AppleCD).
int16 ExtFSUnixDriveRefNum(void)
{
	if (ns_shared_disk_owner_status(g_shared_owner_sysv) == NS_SHARED_OWNER_VERIFIED &&
	    ns_shared_owner_refnum_ok(g_shared_owner.refnum))
		return g_shared_owner.refnum;
	return (int16)DiskRefNum;
}

static int16 ns_disk_classic_pick_refnum(void);

// #38: everything the single owner must know BEFORE it touches the guest.  Reads the
// unit table and host backend state only; issues no trap.  Returns the free unit's
// refnum, or 0 with *reason set, in which case the caller falls back to the classic
// path (nothing has been mutated, so the classic path sees exactly the state it would
// have seen with single-owner off).  The checked installer repeats the slot and
// freshness checks itself; this does not replace them.
static int16 ns_shared_owner_preflight(const char **reason)
{
	const uint32 table = ReadMacInt32(0x11c);
	const uint32 count = ReadMacInt16(0x1d2);
	if (count == 0 || count > 512 || !ns_shared_owner_ram(table, count * 4)) {
		*reason = "unit-table-unreadable";
		return 0;
	}
	const int16 refnum = ns_disk_classic_pick_refnum();	// never unit 62
	uint32 handle = 0, dce = 0;
	if (refnum == 0) {
		*reason = "no-free-unit";
		return 0;
	}
	if (!ns_shared_owner_slot(refnum, &handle, &dce) || handle != 0) {
		*reason = "picked-unit-not-free";
		return 0;
	}
	if (!DiskBackendsAwaitFreshRegistration()) {
		*reason = "backends-not-fresh";
		return 0;
	}
	return refnum;
}

// Record a pre-mutation refusal.  Only an INSTALLING record of the current generation
// moves; a reset in between leaves the new generation's record alone.
static void ns_shared_owner_fall_back(uint32 generation, const char *reason)
{
	if (g_shared_owner.generation != generation ||
	    g_shared_owner.phase != NS_SHARED_OWNER_INSTALLING) return;
	g_shared_owner.phase = NS_SHARED_OWNER_FALLBACK;
	fprintf(stderr, "[EXTFS-SINGLE-OWNER] FALLBACK classic reason=%s generation=%u "
	        "(refused before any guest mutation; Unix and Work take the classic path)\n",
	        reason, (unsigned)generation);
}

static uint32 ns_disk_classic_install_at(int16 refnum, bool checked = false);

uint32 InstallDiskClassicNW(void)
{
	// 0. Claim a free unit BEFORE touching anything. See ns_disk_classic_pick_refnum().
	const int16 refnum = ns_disk_classic_pick_refnum();
	if (refnum == 0)
		return 0;
	return ns_disk_classic_install_at(refnum);
}

// A guest trap can reset the Mac. Never write into a previous generation's
// allocation, even when the trap appears to have succeeded.
static bool ns_disk_classic_allocate_icon(uint32 generation)
{
	M68kRegisters r = {};
	r.d[0] = sizeof(DiskIcon);
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	if (generation != g_shared_owner_generation || (int16)r.d[0] != noErr ||
	    !ns_shared_owner_ram((uint32)r.a[0], sizeof(DiskIcon))) return false;
	Host2Mac_memcpy((uint32)r.a[0], DiskIcon, sizeof(DiskIcon));
	DiskIconAddr = (uint32)r.a[0];
	return true;
}

static uint32 ns_disk_classic_install_at(int16 refnum, bool checked)
{
	const uint32 generation = g_shared_owner_generation;
	uint32 initial_handle = 0, initial_dce = 0;
	if (checked && (!ns_shared_owner_slot(refnum, &initial_handle, &initial_dce) ||
	    initial_handle != 0 || !DiskBackendsAwaitFreshRegistration())) return 0;
	M68kRegisters r;
	if (checked) memset(&r, 0, sizeof(r));
	SheepArray<SIZEOF_IOParam> pb_var;
	const uintptr pb = pb_var.addr();

	DiskDrvrRefNum = refnum;

	// 1. Obtain a guest address holding the .Disk driver stub. On OldWorld the stub was
	//    already memcpy'd into the ROM shadow by PatchROM() at sony_offset+0x100; on 9.0.1
	//    parcels (sony_offset==0) there is no such slot, so relocate a fresh copy of the
	//    static disk_driver[] EMUL_OP stub into non-relocatable system heap.
	uint32 disk_stub;
	if (sony_offset) {
		disk_stub = ROMBase + sony_offset + 0x100;
		fprintf(stderr, "[DISK-CLASSIC] using ROM .Disk stub at 0x%08x (sony_offset=%08x)\n",
		        (unsigned)disk_stub, (unsigned)sony_offset);
	} else {
		r.d[0] = sizeof(disk_driver);
		Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
		if (r.a[0] == 0) {
			fprintf(stderr, "[DISK-CLASSIC] NewPtrSysClear FAILED - abort\n");
			return 0;
		}
		if (checked && (generation != g_shared_owner_generation ||
		    (int16)r.d[0] != noErr || !ns_shared_owner_ram((uint32)r.a[0], sizeof(disk_driver)))) return 0;
		disk_stub = (uint32)r.a[0];
		Host2Mac_memcpy(disk_stub, disk_driver, sizeof(disk_driver));
		fprintf(stderr, "[DISK-CLASSIC] relocated .Disk stub to guest RAM 0x%08x (%u bytes)\n",
		        (unsigned)disk_stub, (unsigned)sizeof(disk_driver));

		// 1b. #1010: PatchROM() copies DiskIcon[] into the ROM shadow and publishes
		//     DiskIconAddr only inside `if (sony_offset)`.  We are in the branch where
		//     sony_offset == 0, so that never ran and DiskControl(22 - get disk icon)
		//     would hand the Finder a NULL pointer: the volume appears on the desktop
		//     with its name label and an EMPTY ICON BOX (measured, #1009 spike arm B;
		//     the icon appears in arm C with exactly this relocation).  Same problem and
		//     same fix as the stub above, so it lives beside it.
		if (checked) {
			if (!ns_disk_classic_allocate_icon(generation)) return 0;
		} else {
			DiskRelocateIcon();
		}
	}

	// Allocation traps may re-enter the guest; the originally free slot can change.
	if (checked && (generation != g_shared_owner_generation ||
	    !ns_shared_owner_slot(refnum, &initial_handle, &initial_dce) || initial_handle != 0)) return 0;

	// 2. Install the driver at the claimed refnum via the real ROM trap (smoke-proven safe
	//    at this phase - the #42 hang is in the OTHER drivers, not .Disk alone).
	r.a[0] = disk_stub;
	r.d[0] = (uint32)DiskDrvrRefNum;
	Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
	if (checked && (generation != g_shared_owner_generation || (int16)r.d[0] != noErr)) return 0;

	// 3. Point the unit-table DCE at the stub + flags (mirrors InstallDrivers()' .Disk path).
	uint32 checked_handle = 0, checked_dce = 0;
	if (checked && (!ns_shared_owner_slot(refnum, &checked_handle, &checked_dce) || checked_handle == 0)) return 0;
	const uint32 unit_handle = ReadMacInt32(ReadMacInt32(0x11c) + (~DiskDrvrRefNum & 0xffff) * 4);
	if (unit_handle == 0) {
		// NOTHING IS HALF-INSTALLED HERE. The cell we just read IS the unit table slot
		// _DrvrInstallRsrvMem populates, and it reads 0 - so the trap published nothing at
		// the unit we claimed, and the slot is exactly as free as ns_disk_classic_pick_refnum
		// found it. The one thing this cannot rule out is a system-heap block the trap
		// allocated and then failed to publish; we never received a reference to it, so
		// there is nothing here to release and no way to name it. Resetting DiskDrvrRefNum
		// restores the "no supplementary install in effect" state.
		fprintf(stderr, "[DISK-CLASSIC] DrvrInstallRsrvMem(refnum=%d) left unit %u EMPTY - "
		        "abort (unit table slot unchanged, nothing installed)\n",
		        (int)DiskDrvrRefNum, (unsigned)(~DiskDrvrRefNum & 0xffff));
		DiskDrvrRefNum = DiskRefNum;
		return 0;
	}
	r.a[0] = unit_handle;
	Execute68kTrap(0xa029, &r);		// HLock()
	// Fail closed on HLock/Open/post-install anomalies without calling
	// _DrvrRemove or mutating the owner's unit-table slot: if a trap reset the
	// guest or another owner took that unit, mutating the slot would corrupt guest
	// RAM or tear down a stranger's driver. Returning 0 latches
	// NS_SHARED_OWNER_FAILED in the caller: no retry and no second driver at another
	// slot this generation, Work is not served by this owner, runtime volume
	// requests are refused, and Unix is NEVER labelled with this unit (the label
	// only moves for a VERIFIED owner, ExtFSUnixDriveRefNum()).
	// #38 CHANGE, deliberate: Unix is no longer withheld after such a failure.  It
	// is published on the classic path with the classic -63 label.  The old
	// withholding existed because the owner sat AT unit 62, so ExtFS's -63 label
	// would have routed to this half-checked DCE.  The owner now sits at a unit the
	// picker chose (never 62), so -63 cannot reach it; what -63 names is exactly
	// what it names with single-owner off (empty, .AppleCD, or a #1650 .Disk).
	// That classic-path state is NOT established safe by this; it is the shipped
	// default's state, accepted there after a classic install failure too.
	if (checked && (generation != g_shared_owner_generation ||
	    (int16)r.d[0] != noErr || !ns_shared_owner_slot(refnum, &initial_handle, &initial_dce) ||
	    initial_handle != checked_handle || initial_dce != checked_dce ||
	    (int16)ReadMacInt16(initial_dce + dCtlRefNum) != refnum ||
	    (int16)ReadMacInt16(0x220) != noErr)) return 0;
	uint32 dce = checked ? initial_dce : ReadMacInt32(r.a[0]);
	WriteMacInt32(dce + dCtlDriver, disk_stub);
	WriteMacInt16(dce + dCtlFlags, DiskDriverFlags);
	fprintf(stderr, "[DISK-CLASSIC] installed: refnum=%d unit=%u unitHandle=%08x dce=%08x driver=%08x\n",
	        (int)DiskDrvrRefNum, (unsigned)(~DiskDrvrRefNum & 0xffff),
	        (unsigned)(checked ? checked_handle : r.a[0]), (unsigned)dce, (unsigned)disk_stub);

	// 4. Open('.Disk') - dispatches through the ROM Device Manager into the stub's Open
	//    EMUL_OP -> DiskOpen() (shared/disk.cpp) -> Execute68kTrap($A04E AddDrive). AddDrive
	//    (real ROM 68k) links the DrvQEl into [0x308]; poke-immune because the writer is ROM
	//    code, not this host function.
	SheepString disk_str("\005.Disk");
	WriteMacInt32(pb + ioNamePtr, disk_str.addr());
	WriteMacInt8(pb + ioPermssn, 0);
	r.a[0] = pb;
	fprintf(stderr, "[DISK-CLASSIC] pre-Open  DrvQ[0x308]=%08x [0x30a]=%08x BootDrive[0x210]=%04x\n",
	        (unsigned)ReadMacInt32(0x308), (unsigned)ReadMacInt32(0x30a),
	        (unsigned)ReadMacInt16(0x210));
	Execute68kTrap(0xa000, &r);		// Open()
	if (checked && generation != g_shared_owner_generation) return 0;
	const int16 io_result = (int16)ReadMacInt16(pb + ioResult);
	const int16 opened_refnum = (int16)ReadMacInt16(pb + ioRefNum);
	if (checked) {
		uint32 handle = 0, current_dce = 0;
		const bool same_generation = generation == g_shared_owner_generation;
		const bool identity = same_generation && ns_shared_owner_slot(refnum, &handle, &current_dce) &&
			handle == checked_handle && current_dce == checked_dce &&
			ns_shared_owner_dce_flags(ReadMacInt16(current_dce + dCtlFlags), DiskDriverFlags) &&
			(int16)ReadMacInt16(current_dce + dCtlRefNum) == refnum &&
			ReadMacInt32(current_dce + dCtlDriver) == disk_stub;
		if (!ns_shared_owner_open_admit(same_generation, (int16)r.d[0], io_result,
		    opened_refnum, refnum, DiskDriverIsOpen(), identity,
		    same_generation && DiskRegisteredVolumesMatchRefNum(refnum))) return 0;
		g_shared_owner.handle = handle;
		g_shared_owner.dce = current_dce;
		g_shared_owner.stub = disk_stub;
		g_shared_owner.refnum = refnum;
	}
	fprintf(stderr, "[DISK-CLASSIC] post-Open d0=%08x ioResult=%d ioRefNum=%d DrvQ[0x308]=%08x [0x30a]=%08x BootDrive[0x210]=%04x\n",
	        (unsigned)r.d[0], (int)io_result, (int)opened_refnum,
	        (unsigned)ReadMacInt32(0x308), (unsigned)ReadMacInt32(0x30a),
	        (unsigned)ReadMacInt16(0x210));
	if (io_result != noErr) {
		fprintf(stderr, "[DISK-CLASSIC] Open('.Disk') FAILED ioResult=%d - the driver is "
		        "installed but never opened, so no drive was queued\n", (int)io_result);
		return 0;
	}
	// The Device Manager resolves ".Disk" by NAME across the unit table. If it answered
	// with a different refnum, something else already owns that name and our DQE would be
	// labelled with a refnum nobody dispatches to.
	//
	// WHY THIS FAILS THE INSTALL rather than warning and continuing. Returning success here
	// produces a WRONG DIAGNOSIS downstream, which is worse than a clean failure: the mount
	// observer looks for a VCB carrying DiskDrvrRefNum (DiskFindVolumeForRefNum), the DQE
	// carries the other refnum instead, no VCB ever matches, and the run reports
	// "NOT MOUNTED after 60s" for a volume that may have mounted perfectly well - sending
	// the next reader to the mount path when the fault is in name resolution.
	//
	// The alternative - adopting opened_refnum and carrying on - is only correct if the DCE
	// the Device Manager resolved to is genuinely the stub we installed, and we have no
	// evidence of that; adopting a stranger's driver is the worse failure. So we abort,
	// which needs no evidence to be right, and PRINT the comparison so whoever hits this
	// can tell the two cases apart without adding instrumentation.
	//
	// UNREACHABLE AND THEREFORE UNTESTED: nothing else installs a `.Disk` on this profile,
	// so no boot exercises this branch. It is written fail-closed for exactly that reason.
	//
	// WHAT ABORTING LEAVES BEHIND: unit ~DiskDrvrRefNum still holds the DCE
	// _DrvrInstallRsrvMem created, pointing at our stub, installed but never opened - so
	// nothing dispatches to it and it never acquires a drive queue entry. We deliberately do
	// NOT _DrvrRemove it: that would be a second untested trap call on an already-unreachable
	// path, and the leak is one unit table slot in a boot that has just failed to install.
	if (opened_refnum != DiskDrvrRefNum) {
		// Read-only: is the unit Open resolved to running OUR stub, or a stranger's driver?
		// Bounds-checked against UnitNtryCnt so a bogus refnum cannot index out of the table.
		const uint32 utable = ReadMacInt32(0x11c);
		const uint32 count = ReadMacInt16(0x1d2);
		const uint32 resolved_unit = (uint32)(~opened_refnum & 0xffff);
		uint32 resolved_driver = 0;
		bool resolved_readable = false;
		if (utable != 0 && count != 0 && count <= 512 && resolved_unit < count) {
			const uint32 handle = ReadMacInt32(utable + resolved_unit * 4);
			if (handle != 0) {
				const uint32 other_dce = ReadMacInt32(handle);
				if (other_dce != 0) {
					resolved_driver = ReadMacInt32(other_dce + dCtlDriver);
					resolved_readable = true;
				}
			}
		}
		fprintf(stderr, "[DISK-CLASSIC] Open resolved '.Disk' to refnum %d, not the "
		        "unit %d we installed - drive-queue labelling is NOT the unit we own; "
		        "ABORTING the install. Resolved unit %u dCtlDriver=%s0x%08x (ours=0x%08x, "
		        "%s); unit %u keeps an installed-but-unopened DCE\n",
		        (int)opened_refnum, (int)DiskDrvrRefNum, (unsigned)resolved_unit,
		        resolved_readable ? "" : "CANNOT MEASURE ", (unsigned)resolved_driver,
		        (unsigned)disk_stub,
		        !resolved_readable ? "unknown"
		            : (resolved_driver == disk_stub ? "SAME stub" : "a DIFFERENT driver"),
		        (unsigned)(~DiskDrvrRefNum & 0xffff));
		DiskDrvrRefNum = DiskRefNum;
		return 0;
	}
	return disk_stub;
}


// ============================================================================
// #1010 - the NewWorld native-display call site for InstallDiskClassicNW()
// ============================================================================
//
// WHY THIS EXISTS: InstallDiskClassicNW() has been committed and correct since PR #211,
//   but its ONLY caller is inside the OP_INSTALL_DRIVERS EMUL_OP handler, and the
//   native-display profile deliberately never patches that EMUL_OP into the ROM (#336
//   preserves the genuine ROM routine at 0x500009c4 so its display initializer runs).
//   So NS_M18_DISK_CLASSIC was inert on the one profile that needs it.  This is the
//   missing call site - no new mechanism.
//
// WHY THIS SEAM: the Process Manager idle seam, beside the #332 mount producer.  #1009's
//   spike installed from exactly here across three boots and measured no deadlock: the
//   _MountVol hang measured in the FIRST spike is an ATA completion-IRQ wait, and this
//   driver's backend is a host pread/pwrite inside DiskPrime(), so there is no guest-side
//   device I/O to wait on.  Boot-time install is NOT measured (that is where #42's
//   nested-Execute68kTrap history lives) and is deliberately not attempted here.
//
// GATES:
//   NS_M18_DISK_CLASSIC          DEFAULT ON (#1012).  Set to 0 to keep the driver out of
//                                a boot entirely - which is what a control arm measuring
//                                its absence must do EXPLICITLY, since it can no longer
//                                rely on the default being off.
//   NS_M18_DISK_CLASSIC_IMAGE    host path of the HFS image to present.  THIS is what
//                                actually causes an install on a default boot: with no
//                                image and no explicit NS_M18_DISK_CLASSIC=1, this
//                                function returns without installing anything.  So
//                                default-ON is INERT on every boot that has no volume to
//                                present, which is what makes it safe to default.
//   NS_M18_DISK_CLASSIC_RO       present it write-protected (default 0 = writable)
//   NS_M18_DISK_CLASSIC_DELAY    seconds to settle after the guest has a mounted volume
//                                before installing (default 15)
//   NS_M18_DISK_CLASSIC_EXTFS_PROBE  run the ExtFS file-I/O probe below (default off)
//
// An EXPLICIT NS_M18_DISK_CLASSIC=1 with no image still installs the driver with no
// volume, so volumes can be attached later over RPC (#1012).  That is opt-in rather than
// the default precisely because it is not inert: it claims a unit table slot and adds a
// driver that polls at 1 Hz on a boot that may have no use for either.
//
// MachineProfileIsNewWorld() still gates the whole thing, and the OldWorld path stays
// byte-identical by construction.  Nothing here widens that.
//
// SCOPE of the ORIGINAL #1010 call site: one volume, install-once.  #1012 added runtime
//   attach/detach, multiple simultaneous volumes and the host-write coherence window.

// Write one small file through the ExtFS volume using the guest's own File Manager.
//
// WHY: ExtFS stamps DiskRefNum on its DQE while owning no unit table entry.  Installing a
// real driver at that unit would make the stale label dispatch somewhere.  We now claim a
// different unit (ns_disk_classic_pick_refnum), and this probe is the evidence that ExtFS
// I/O still works - run ONCE BEFORE the install as a positive control and ONCE AFTER, so a
// post-install failure cannot be confused with an ExtFS that was never working here.
//
// Safe at this seam for the same reason the shipped #332 producer's PBVolumeMount is:
// ExtFS has no hardware behind it, so no interrupt has to be delivered for a call to
// complete.  Default OFF; a hang here can never affect the gated product path.
static void ns_disk_classic_extfs_probe(const char *tag)
{
	const char *volume = GetString(STR_EXTFS_VOLUME_NAME);
	if (volume == NULL || volume[0] == 0) {
		fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s: CANNOT MEASURE - no ExtFS volume name\n", tag);
		return;
	}

	// "<Volume>:ns1010-extfs-<tag>.txt" as a Pascal string.
	char path[128];
	const int len = snprintf(path + 1, sizeof(path) - 1, "%s:ns1010-extfs-%s.txt", volume, tag);
	if (len <= 0 || (size_t)len >= sizeof(path) - 1) {
		fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s: CANNOT MEASURE - path too long\n", tag);
		return;
	}
	path[0] = (char)len;

	char payload[128];
	const int payload_len = snprintf(payload, sizeof(payload),
	                                 "ns1010 extfs probe %s\r", tag);

	SheepArray<SIZEOF_IOParam> pb_var;
	SheepString path_var(path);
	SheepString payload_var(payload);
	const uint32 pb = pb_var.addr();
	for (uint32 i = 0; i < SIZEOF_IOParam; i += 2)
		WriteMacInt16(pb + i, 0);

	M68kRegisters r;

	// Create. dupFNErr is fine: a re-run of the gate re-uses the name.
	WriteMacInt32(pb + ioNamePtr, path_var.addr());
	WriteMacInt16(pb + ioVRefNum, 0);
	WriteMacInt8(pb + ioVersNum, 0);
	r.a[0] = pb;
	Execute68kTrap(0xa008, &r);		// PBCreate()
	const int16 create_err = (int16)ReadMacInt16(pb + ioResult);
	if (create_err != noErr && create_err != dupFNErr) {
		fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s: FAIL Create('%s') err=%d\n",
		        tag, path + 1, (int)create_err);
		return;
	}

	// Open read/write.
	WriteMacInt32(pb + ioNamePtr, path_var.addr());
	WriteMacInt16(pb + ioVRefNum, 0);
	WriteMacInt8(pb + ioPermssn, 3);	// fsRdWrPerm
	WriteMacInt32(pb + ioMisc, 0);
	r.a[0] = pb;
	Execute68kTrap(0xa000, &r);		// PBOpen()
	const int16 open_err = (int16)ReadMacInt16(pb + ioResult);
	if (open_err != noErr) {
		fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s: FAIL Open('%s') err=%d\n",
		        tag, path + 1, (int)open_err);
		return;
	}
	const int16 file_ref = (int16)ReadMacInt16(pb + ioRefNum);

	// Write from the start of the file.
	WriteMacInt16(pb + ioRefNum, (uint16)file_ref);
	WriteMacInt32(pb + ioBuffer, payload_var.addr());
	WriteMacInt32(pb + ioReqCount, (uint32)payload_len);
	WriteMacInt32(pb + ioActCount, 0);
	WriteMacInt16(pb + ioPosMode, 1);	// fsFromStart
	WriteMacInt32(pb + ioPosOffset, 0);
	r.a[0] = pb;
	Execute68kTrap(0xa003, &r);		// PBWrite()
	const int16 write_err = (int16)ReadMacInt16(pb + ioResult);
	const uint32 written = ReadMacInt32(pb + ioActCount);

	WriteMacInt16(pb + ioRefNum, (uint16)file_ref);
	r.a[0] = pb;
	Execute68kTrap(0xa001, &r);		// PBClose()
	const int16 close_err = (int16)ReadMacInt16(pb + ioResult);

	// A matching readback cannot erase a failed close. Stop before another trap
	// overwrites its result, or the final PASS would hide an incomplete operation.
	if (write_err != noErr || close_err != noErr || written != (uint32)payload_len) {
		fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s: FAIL Write('%s') err=%d close=%d wrote=%u of %d\n",
		        tag, path + 1, (int)write_err, (int)close_err, (unsigned)written, payload_len);
		return;
	}

	// #3737: Read back the written bytes via PBOpen(fsRdPerm)/PBRead(0xa002)/PBClose
	// so the probe proves bidirectional File Manager read+write over ExtFS.
	for (uint32 i = 0; i < SIZEOF_IOParam; i += 2)
		WriteMacInt16(pb + i, 0);
	WriteMacInt32(pb + ioNamePtr, path_var.addr());
	WriteMacInt16(pb + ioVRefNum, 0);
	WriteMacInt8(pb + ioPermssn, 1);	// fsRdPerm
	WriteMacInt32(pb + ioMisc, 0);
	r.a[0] = pb;
	Execute68kTrap(0xa000, &r);		// PBOpen()
	const int16 rd_open_err = (int16)ReadMacInt16(pb + ioResult);
	if (rd_open_err != noErr) {
		fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s: FAIL ReadOpen('%s') err=%d\n",
		        tag, path + 1, (int)rd_open_err);
		return;
	}
	const int16 rd_ref = (int16)ReadMacInt16(pb + ioRefNum);
	SheepVar read_buf_var(sizeof(payload));
	for (uint32 i = 0; i < SIZEOF_IOParam; i += 2)
		WriteMacInt16(pb + i, 0);
	WriteMacInt16(pb + ioRefNum, (uint16)rd_ref);
	WriteMacInt32(pb + ioBuffer, read_buf_var.addr());
	WriteMacInt32(pb + ioReqCount, (uint32)payload_len);
	WriteMacInt32(pb + ioActCount, 0);
	WriteMacInt16(pb + ioPosMode, 1);	// fsFromStart
	WriteMacInt32(pb + ioPosOffset, 0);
	r.a[0] = pb;
	Execute68kTrap(0xa002, &r);		// PBRead()
	const int16 read_err = (int16)ReadMacInt16(pb + ioResult);
	const uint32 read_bytes = ReadMacInt32(pb + ioActCount);

	for (uint32 i = 0; i < SIZEOF_IOParam; i += 2)
		WriteMacInt16(pb + i, 0);
	WriteMacInt16(pb + ioRefNum, (uint16)rd_ref);
	r.a[0] = pb;
	Execute68kTrap(0xa001, &r);		// PBClose()
	const int16 read_close_err = (int16)ReadMacInt16(pb + ioResult);

	char read_host[128];
	memset(read_host, 0, sizeof(read_host));
	if (read_bytes <= sizeof(read_host))
		Mac2Host_memcpy(read_host, read_buf_var.addr(), read_bytes);
	if (read_err != noErr || read_close_err != noErr || read_bytes != (uint32)payload_len ||
	    memcmp(read_host, payload, (size_t)payload_len) != 0) {
		fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s: FAIL Read('%s') err=%d close=%d read=%u of %d\n",
		        tag, path + 1, (int)read_err, (int)read_close_err, (unsigned)read_bytes, payload_len);
		return;
	}

	// If the host seeded "<Volume>:host-seed.txt" in the shared directory, read and
	// report its bytes through PBOpen/PBRead/PBClose too (silent when absent).
	char seed_path[128];
	const int seed_len = snprintf(seed_path + 1, sizeof(seed_path) - 1, "%s:host-seed.txt", volume);
	if (seed_len > 0 && (size_t)seed_len < sizeof(seed_path) - 1) {
		seed_path[0] = (char)seed_len;
		SheepString seed_path_var(seed_path);
		for (uint32 i = 0; i < SIZEOF_IOParam; i += 2)
			WriteMacInt16(pb + i, 0);
		WriteMacInt32(pb + ioNamePtr, seed_path_var.addr());
		WriteMacInt16(pb + ioVRefNum, 0);
		WriteMacInt8(pb + ioPermssn, 1);	// fsRdPerm
		WriteMacInt32(pb + ioMisc, 0);
		r.a[0] = pb;
		Execute68kTrap(0xa000, &r);		// PBOpen()
		const int16 seed_open_err = (int16)ReadMacInt16(pb + ioResult);
		if (seed_open_err == noErr) {
			const int16 seed_ref = (int16)ReadMacInt16(pb + ioRefNum);
			for (uint32 i = 0; i < SIZEOF_IOParam; i += 2)
				WriteMacInt16(pb + i, 0);
			WriteMacInt16(pb + ioRefNum, (uint16)seed_ref);
			WriteMacInt32(pb + ioBuffer, read_buf_var.addr());
			WriteMacInt32(pb + ioReqCount, (uint32)(sizeof(read_host) - 1));
			WriteMacInt32(pb + ioActCount, 0);
			WriteMacInt16(pb + ioPosMode, 1);	// fsFromStart
			WriteMacInt32(pb + ioPosOffset, 0);
			r.a[0] = pb;
			Execute68kTrap(0xa002, &r);		// PBRead()
			const int16 s_err = (int16)ReadMacInt16(pb + ioResult);
			const uint32 s_bytes = ReadMacInt32(pb + ioActCount);
			for (uint32 i = 0; i < SIZEOF_IOParam; i += 2)
				WriteMacInt16(pb + i, 0);
			WriteMacInt16(pb + ioRefNum, (uint16)seed_ref);
			r.a[0] = pb;
			Execute68kTrap(0xa001, &r);		// PBClose()
			const int16 seed_close_err = (int16)ReadMacInt16(pb + ioResult);
			char seed_host[128];
			memset(seed_host, 0, sizeof(seed_host));
			if (s_bytes > 0 && s_bytes < sizeof(seed_host))
				Mac2Host_memcpy(seed_host, read_buf_var.addr(), s_bytes);
			if ((s_err == noErr || s_err == -39 /* eofErr */) && s_bytes > 0 && seed_close_err == noErr) {
				fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s-host-seed: PASS read %u bytes from '%s' close=%d payload='%s'\n",
				        tag, (unsigned)s_bytes, seed_path + 1, (int)seed_close_err, seed_host);
			} else {
				fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s-host-seed: FAIL Read('%s') err=%d close=%d read=%u\n",
				        tag, seed_path + 1, (int)s_err, (int)seed_close_err, (unsigned)s_bytes);
				return;
			}
		} else if (seed_open_err != fnfErr) {
			// The seed is optional only when absent. Other open errors must not
			// become a successful probe merely because the main file worked.
			fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s-host-seed: FAIL Open('%s') err=%d\n",
			        tag, seed_path + 1, (int)seed_open_err);
			return;
		}
	}

	fprintf(stderr, "[DISK-CLASSIC-EXTFS] %s: PASS wrote %u bytes to '%s' "
	        "(create=%d open=%d write=%d close=%d fileRef=%d read=%d read_bytes=%u read_close=%d)\n",
	        tag, (unsigned)written, path + 1, (int)create_err, (int)open_err,
	        (int)write_err, (int)close_err, (int)file_ref, (int)read_err,
	        (unsigned)read_bytes, (int)read_close_err);
}

static int ns_disk_classic_env_int(const char *name, int fallback)
{
	const char *v = getenv(name);
	if (v == NULL || v[0] == 0)
		return fallback;
	return atoi(v);
}

// Only a restored process starts with live guest units but cold host latches.
// A normal boot (including same-process Restart) must still install from scratch.
static bool g_disk_classic_restore_pending = false;

void ns_disk_classic_snapshot_restored(void)
{
	g_disk_classic_restore_pending = true;
}

enum DiskClassicNwInstallState {
	DISK_CLASSIC_NW_UNREAD = -1,
	DISK_CLASSIC_NW_OFF = 0,
	DISK_CLASSIC_NW_ARMED = 1,
	DISK_CLASSIC_NW_OBSERVING = 2,
	DISK_CLASSIC_NW_DONE = 3,
	DISK_CLASSIC_NW_RESTORED = 4
};

static NsOs93SetupMedia ns_os93_media;

// The startup image the idle-seam install presents, or NULL when the classic
// path is opted out, this is not the NewWorld profile, or no image is named.
// One parser for the tick and for the #169 restore pre-attach, so a restored
// process can never attach an image a normal boot would not have.
static const char *ns_disk_classic_startup_image(bool *read_only)
{
	if (!ns_disk_classic_env_int("NS_M18_DISK_CLASSIC", 1) || !MachineProfileIsNewWorld())
		return NULL;
	const char *image = getenv("NS_M18_DISK_CLASSIC_IMAGE");
	if (image == NULL || image[0] == 0 || ns_os93_media.retired(image))
		return NULL;
	*read_only = ns_disk_classic_env_int("NS_M18_DISK_CLASSIC_RO", 0) != 0;
	return image;
}

enum DiskClassicRestoreScan {
	DISK_CLASSIC_SCAN_UNREADABLE,	// unit table could not be read at all
	DISK_CLASSIC_SCAN_NONE,			// saved before the first installation
	DISK_CLASSIC_SCAN_AMBIGUOUS,	// two stubs, or one whose DCE does not agree
	DISK_CLASSIC_SCAN_ONE
};

// Snapshots have no host-side .Disk record. Match the entire
// relocated EMUL_OP driver, never a name, a preferred unit or a free slot.
//
// Reads guest RAM only, and only through DiskRestoreReadGuest(): this runs both
// from the idle tick (inside an HLE scope) and, for #169, at restore completion
// (outside one), where the plain accessors would read flat frames with guest VM
// on.  One reader also means one view of UTableBase/UnitNtryCnt for both.  A
// unit whose handle, DCE or stub cannot be resolved is skipped exactly as an
// unreadable slot always was; an unresolvable TABLE is "unreadable".
static bool ns_disk_classic_restore_read(uint32 addr, uint32 bytes, uint32 *value)
{
	uint8 b[4] = { 0, 0, 0, 0 };
	if (!DiskRestoreReadGuest(addr, b, bytes))
		return false;
	uint32 v = 0;
	for (uint32 i = 0; i < bytes; ++i)
		v = (v << 8) | b[i];
	*value = v;
	return true;
}

static DiskClassicRestoreScan ns_disk_classic_scan_restored_driver(NsSharedOwnerRecord *out)
{
	uint32 count = 0, table = 0;
	if (!ns_disk_classic_restore_read(0x1d2, 2, &count) ||
	    !ns_disk_classic_restore_read(0x11c, 4, &table) ||
	    !count || count > 512 || !ns_shared_owner_ram(table, count * 4))
		return DISK_CLASSIC_SCAN_UNREADABLE;

	NsSharedOwnerRecord saved = {};
	for (uint32 unit = 0; unit < count; ++unit) {
		const int16 refnum = (int16)~unit;
		uint32 handle = 0, dce = 0, stub = 0, dce_refnum = 0, flags = 0;
		if (!ns_shared_owner_refnum_ok(refnum))
			continue; // reserved unit 62
		if (!ns_disk_classic_restore_read(table + unit * 4, 4, &handle) ||
		    !ns_shared_owner_ram(handle, 4) ||
		    !ns_disk_classic_restore_read(handle, 4, &dce) ||
		    !ns_shared_owner_ram(dce, dCtlRefNum + 2) ||
		    !ns_disk_classic_restore_read(dce + dCtlDriver, 4, &stub) ||
		    !ns_shared_owner_ram(stub, sizeof(disk_driver)))
			continue;
		uint8 bytes[sizeof(disk_driver)];
		if (!DiskRestoreReadGuest(stub, bytes, sizeof(bytes)) ||
		    memcmp(bytes, disk_driver, sizeof(bytes)) != 0)
			continue;
		if (saved.refnum ||
		    !ns_disk_classic_restore_read(dce + dCtlRefNum, 2, &dce_refnum) ||
		    !ns_disk_classic_restore_read(dce + dCtlFlags, 2, &flags) ||
		    (int16)dce_refnum != refnum ||
		    !ns_shared_owner_dce_flags((uint16)flags, DiskDriverFlags))
			return DISK_CLASSIC_SCAN_AMBIGUOUS;
		saved = { NS_SHARED_OWNER_VERIFIED, g_shared_owner_generation, handle, dce, stub, refnum };
	}
	if (!saved.refnum)
		return DISK_CLASSIC_SCAN_NONE;
	*out = saved;
	return DISK_CLASSIC_SCAN_ONE;
}

static DiskClassicNwInstallState ns_disk_classic_resume_empty(bool shared_owner)
{
	NsSharedOwnerRecord saved = {};
	const DiskClassicRestoreScan scan = ns_disk_classic_scan_restored_driver(&saved);
	if (scan == DISK_CLASSIC_SCAN_UNREADABLE) {
		if (shared_owner) g_shared_owner.phase = NS_SHARED_OWNER_FAILED;
		fprintf(stderr, "[DISK-CLASSIC] restore refused: unreadable unit table\n");
		return DISK_CLASSIC_NW_DONE;
	}
	if (scan == DISK_CLASSIC_SCAN_NONE)
		return DISK_CLASSIC_NW_ARMED; // saved before the first installation
	if (scan == DISK_CLASSIC_SCAN_AMBIGUOUS || !DiskRestoreEmptyDriver(saved.refnum)) {
		if (shared_owner) g_shared_owner.phase = NS_SHARED_OWNER_FAILED;
		fprintf(stderr, "[DISK-CLASSIC] restore refused: conflicting driver or backend state\n");
		return DISK_CLASSIC_NW_DONE;
	}
	if (shared_owner) g_shared_owner = saved;
	fprintf(stderr, "[DISK-CLASSIC] restored open driver refnum=%d unit=%u stub=%08x\n",
	        (int)saved.refnum, (unsigned)~saved.refnum, (unsigned)saved.stub);
	return DISK_CLASSIC_NW_RESTORED;
}

// #169: a session saved with a Work Disk mounted.  The snapshot's RAM holds the
// open driver, its DrvSts and the VCB; the host side has to be put back under
// them, in two steps:
//   pre-attach (main thread, before the snapshot's disk inventory is checked)
//     opens the host file, so the inventory and sha256 check can see the disk;
//   bind (CPU thread, at restore completion, before the guest runs) points that
//     file at the guest's existing drive queue element.
// Neither issues a guest trap.  The bind is NOT deferred to the idle tick: until
// it happens the guest's mounted volume answers nsDrvErr, a restore that has
// reported success can no longer be refused, and the app discards its
// pre-restore copy of the disk once the restore is reported complete.  So a
// bind failure is fatal to the restore (the caller exits), and the tick only
// adopts a bind that already succeeded.
static bool g_disk_classic_restore_preattached = false;
static int g_disk_classic_restore_bind_result = 0;	// 0 untried, 1 bound, -1 refused
static NsSharedOwnerRecord g_disk_classic_restore_owner = {};

// 1 attached, 0 no image is named for this launch, -1 the named image could not
// be opened (missing, or locked by another process).  The path handed to the
// disk layer is the same getenv() string the tick uses, byte for byte, because
// the disk layer finds a volume by exact path compare.
int ns_disk_classic_restore_preattach(void)
{
	bool read_only = false;
	const char *image = ns_disk_classic_startup_image(&read_only);
	// sony_offset != 0 means the driver lives in a ROM slot and was installed by
	// InstallDrivers(); the whole-stub scan the bind relies on is for the
	// relocated copy only (same bound as the #149 empty resume).
	if (image == NULL || sony_offset)
		return 0;
	DiskVolumeState state;
	if (!DiskVolumeStateForPath(image, &state) && !DiskAttachHostVolume(image, read_only))
		return -1;
	g_disk_classic_restore_preattached = true;
	return 1;
}

// One attempt.  A second call repeats the first answer rather than scanning a
// guest that may have run since.
bool ns_disk_classic_restore_bind(char *err, unsigned err_size)
{
	static char why[192];
	if (g_disk_classic_restore_bind_result == 0) {
		NsSharedOwnerRecord saved = {};
		const DiskClassicRestoreScan scan = g_disk_classic_restore_preattached
			? ns_disk_classic_scan_restored_driver(&saved) : DISK_CLASSIC_SCAN_NONE;
		bool bound = false;
		if (!g_disk_classic_restore_preattached)
			snprintf(why, sizeof(why), "no host image was pre-attached");
		else if (scan != DISK_CLASSIC_SCAN_ONE)
			snprintf(why, sizeof(why), "%s", scan == DISK_CLASSIC_SCAN_UNREADABLE
			         ? "unit table unreadable" : scan == DISK_CLASSIC_SCAN_NONE
			         ? "no open .Disk driver in the restored guest"
			         : "conflicting .Disk drivers in the restored guest");
		else
			bound = DiskRestoreBindDriver(saved.refnum, saved.dce, why, sizeof(why));
		if (bound)
			g_disk_classic_restore_owner = saved;
		g_disk_classic_restore_bind_result = bound ? 1 : -1;
	}
	if (err != NULL && err_size > 0)
		snprintf(err, err_size, "%s", why);
	return g_disk_classic_restore_bind_result > 0;
}

static int g_disk_classic_nw_state = DISK_CLASSIC_NW_UNREAD;
static time_t g_disk_classic_nw_installed_at = 0;
static time_t g_disk_classic_nw_ready_at = 0;

void ns_disk_classic_nw_install_tick(void)
{
	const int owner_status = ns_shared_disk_owner_status(g_shared_owner_sysv);
	// Not const: a pre-mutation refusal below (#38 FALLBACK) switches this call to
	// the classic path.
	bool shared_owner = owner_status != NS_SHARED_OWNER_OFF;
	if (shared_owner && (g_shared_owner_sysv == 0 || owner_status == NS_SHARED_OWNER_INSTALLING ||
		owner_status == NS_SHARED_OWNER_FAILED)) return;

	static const char *image = NULL;
	static bool read_only = false;
	static bool extfs_probe = false;
	static int settle_seconds = 15;

	if (g_disk_classic_nw_state == DISK_CLASSIC_NW_UNREAD) {
		g_disk_classic_nw_state = DISK_CLASSIC_NW_OFF;
		// #1012: DEFAULT ON.  Writable volumes are a product feature now, not an opt-in
		// diagnostic, so a user who supplies an image should not also have to set a flag.
		const char *arm_env = getenv("NS_M18_DISK_CLASSIC");
		const bool armed_explicitly = (arm_env != NULL && arm_env[0] != 0);
		if (!ns_disk_classic_env_int("NS_M18_DISK_CLASSIC", 1))
			return;					// explicit opt-out, e.g. a control arm
		if (!MachineProfileIsNewWorld()) {
			// Silent unless someone ASKED for it: with the default on, this would
			// otherwise print on every OldWorld and paravirtual boot in the suite.
			if (armed_explicitly)
				fprintf(stderr, "[DISK-CLASSIC] NS_M18_DISK_CLASSIC=1 but this is not "
				        "the NewWorld profile - the classic install runs from "
				        "InstallDrivers() there; NOT installing from the idle seam\n");
			return;
		}
		image = ns_disk_classic_startup_image(&read_only);
		if (image == NULL && !armed_explicitly) {
			// THE GATE THAT MAKES DEFAULT-ON SAFE.  Nothing to present and nobody
			// asked, so this boot is exactly as it was before the default flipped:
			// no unit table slot claimed, no driver, no 1 Hz poll.  Silent, because
			// this is now the ordinary case for most boots.
			return;
		}
		if (image == NULL) {
			// Explicitly armed with no image.  The driver has to be OPEN before a
			// volume can be attached at runtime - DiskOpen() is the only thing that
			// makes the Device Manager hold it - so install it empty and wait for
			// the RPC.  Opt-in, because unlike the case above it is NOT inert.
			fprintf(stderr, "[DISK-CLASSIC] NS_M18_DISK_CLASSIC=1 with no "
			        "NS_M18_DISK_CLASSIC_IMAGE - installing the driver with NO volume; "
			        "volumes can be attached at runtime (#1012)\n");
		}
		read_only = ns_disk_classic_env_int("NS_M18_DISK_CLASSIC_RO", 0) != 0;
		extfs_probe = ns_disk_classic_env_int("NS_M18_DISK_CLASSIC_EXTFS_PROBE", 0) != 0;
		settle_seconds = ns_disk_classic_env_int("NS_M18_DISK_CLASSIC_DELAY", 15);
		if (settle_seconds < 0)
			settle_seconds = 0;
		fprintf(stderr, "[DISK-CLASSIC] armed image='%s' %s settle=%ds extfs_probe=%d "
		        "(idle-seam install, #1010)\n", image ? image : "(none)",
		        read_only ? "read-only" : "read-write", settle_seconds, (int)extfs_probe);
		g_disk_classic_nw_state = DISK_CLASSIC_NW_ARMED;
	}

	// After the install, watch for OUR volume to appear in the guest's VCB queue.  The
	// classic driver mounts it by itself: the guest issues Control(65 accRun), which runs
	// mount_mountable_volumes() and posts the diskEvt.  Nothing here nudges it - this only
	// observes, so a mount reported below really was the guest's.
	if (g_disk_classic_nw_state == DISK_CLASSIC_NW_OBSERVING) {
		const int mount_deadline_seconds = 60;
		int16 drive = 0;
		char name[32];
		const bool found = shared_owner
			? DiskFindMountedVolumeForPath(image, DiskDrvrRefNum, &drive, name, sizeof(name))
			: DiskFindVolumeForRefNum(DiskDrvrRefNum, &drive, name, sizeof(name));
		if (found) {
			fprintf(stderr, "[DISK-CLASSIC] MOUNTED drive=%d refnum=%d name='%s'\n",
			        (int)drive, (int)DiskDrvrRefNum, name);
			DiskDumpVolumeQueues("post-mount");
			g_disk_classic_nw_state = DISK_CLASSIC_NW_DONE;
		} else if (time(NULL) - g_disk_classic_nw_installed_at >= mount_deadline_seconds) {
			if (shared_owner)
				fprintf(stderr, "[DISK-CLASSIC] NOT MOUNTED: no matching backend-path drive VCB for '%s' after %ds\n",
				        image, mount_deadline_seconds);
			else
				fprintf(stderr, "[DISK-CLASSIC] NOT MOUNTED: no VCB carries refnum %d after %ds\n",
				        (int)DiskDrvrRefNum, mount_deadline_seconds);
			DiskDumpVolumeQueues("mount-deadline");
			g_disk_classic_nw_state = DISK_CLASSIC_NW_DONE;
		}
		return;
	}

	if (g_disk_classic_nw_state != DISK_CLASSIC_NW_ARMED)
		return;

	// Readiness: the guest has a mounted HFS volume, so its File Manager and Device
	// Manager are live.  -1 means the VCB queue could not be read at all - say so rather
	// than let "cannot measure" masquerade as "not ready yet".
	const int mounted = DiskGuestHfsVolumeCount();
	if (mounted <= 0) {
		static int unreadable_reports = 0;
		if (mounted < 0 && unreadable_reports < 3) {
			unreadable_reports++;
			fprintf(stderr, "[DISK-CLASSIC] waiting: VCB queue head unreadable "
			        "(CANNOT MEASURE, not a measured zero)\n");
		}
		return;
	}

	if (g_disk_classic_restore_pending) {
		g_disk_classic_restore_pending = false;
		if (g_disk_classic_restore_preattached && !sony_offset) {
			// #169: the restored guest already holds this driver with the Work
			// Disk on it, bound at restore completion.  This branch ALWAYS
			// returns: falling through would reach the install below, where the
			// pre-attached volume passes the retained-image guard and a second
			// .Disk is installed over a mounted volume.
			//
			// The unbound case below is UNREACHABLE BY CONSTRUCTION: the latch
			// that brings us here (restore_pending) is set only by
			// snapshot_start_post_restore_runtime(), which restore completion
			// calls AFTER the bind, and a failed bind has already ended the
			// process through fail_restore().  It is kept because the
			// alternative to handling it is the second install.  If it is ever
			// reached the guest is running with a mounted volume whose driver
			// answers nsDrvErr, which nothing here can repair (the tick must
			// not bind: see the latches above), so it says so in one line that
			// cannot be mistaken for a routine refusal.
			if (g_disk_classic_restore_bind_result <= 0) {
				if (shared_owner) g_shared_owner.phase = NS_SHARED_OWNER_FAILED;
				fprintf(stderr, "[DISK-CLASSIC] ERROR restored guest reached idle with "
				        "'%s' pre-attached but NOT BOUND (bind result %d): its mounted "
				        "volume has no backing and will fail I/O; NOT installing a second "
				        "driver. This state should be impossible; report it.\n",
				        image ? image : "", g_disk_classic_restore_bind_result);
				g_disk_classic_nw_state = DISK_CLASSIC_NW_DONE;
				return;
			}
			if (shared_owner) g_shared_owner = g_disk_classic_restore_owner;
			g_disk_classic_nw_state = DISK_CLASSIC_NW_RESTORED;
			// DiskIconAddr is process-local and the snapshot does not say where
			// the saved icon block is, so a fresh one is allocated (the old
			// block stays allocated in the guest's system heap: 258 bytes per
			// restore).  Last, because this trap may reset the guest, and the
			// reset path has then already rewritten every latch set above.
			const uint32 generation = g_shared_owner_generation;
			const bool icon = DiskIconAddr != 0 || ns_disk_classic_allocate_icon(generation);
			if (generation != g_shared_owner_generation)
				return;
			fprintf(stderr, "[DISK-CLASSIC] restored bound driver refnum=%d image='%s' "
			        "DiskIconAddr=0x%08x%s\n", (int)DiskDrvrRefNum, image ? image : "",
			        (unsigned)DiskIconAddr, icon ? "" : " (icon allocation FAILED)");
			return;
		}
		if (!sony_offset) {
			// No pre-attach: either no image is named (#149), or one is named but
			// the session was saved without it.  An open driver found here is
			// resumed EMPTY and the named image is not presented, because the
			// saved guest had no such volume; only a guest with no driver at all
			// (saved before the first installation) goes on to the install.
			g_disk_classic_nw_state = ns_disk_classic_resume_empty(shared_owner);
			if (g_disk_classic_nw_state != DISK_CLASSIC_NW_ARMED) {
				if (image && g_disk_classic_nw_state == DISK_CLASSIC_NW_RESTORED)
					fprintf(stderr, "[DISK-CLASSIC] '%s' NOT presented: the session was "
					        "saved without it\n", image);
				return;
			}
		}
	}

	const time_t now = time(NULL);
	if (g_disk_classic_nw_ready_at == 0) {
		g_disk_classic_nw_ready_at = now;
		fprintf(stderr, "[DISK-CLASSIC] guest has %d mounted HFS volume(s); settling %ds "
		        "before install\n", mounted, settle_seconds);
		return;
	}
	if (now - g_disk_classic_nw_ready_at < settle_seconds)
		return;

	// One-shot from here: a failure below must not be retried into a half-installed unit.
	g_disk_classic_nw_state = DISK_CLASSIC_NW_DONE;

	DiskDumpVolumeQueues("pre-install");

	if (shared_owner) {
		if (!ns_shared_owner_begin(g_shared_owner, g_shared_owner_generation)) return;
		fprintf(stderr, "[EXTFS-SINGLE-OWNER] INSTALLING generation=%u before Unix publication\n",
			(unsigned)g_shared_owner_generation);
	}
	const uint32 owner_generation = g_shared_owner_generation;
	if (extfs_probe && !shared_owner)
		ns_disk_classic_extfs_probe("pre-install");

	if (image != NULL) {
		DiskVolumeState retained;
		if (DiskVolumeStateForPath(image, &retained)) {
			// Same-PID Restart retains the owned host file but clears guest
			// registration. DiskOpen must enumerate that same entry, not try
			// to open the image again or reuse a previous generation's DQE.
			// read_only is effective: preserve a stricter RO fallback for an
			// RW request, but never satisfy a requested RO policy with an RW
			// handle. Named entries without a host window retain their handle;
			// detach clears the path and window-open marks released handles.
			if (DiskDriverIsOpen() || retained.installed || retained.drive != 0 ||
			    retained.host_window || (read_only && !retained.read_only)) {
				// #38: host-state refusal before any guest trap.  Work stays
				// uninstalled exactly as on the classic path (this guard is
				// shared by both); only Unix publication follows the classic
				// path instead of being withheld.
				if (shared_owner) ns_shared_owner_fall_back(owner_generation, "retained-volume-registered");
				fprintf(stderr, "[DISK-CLASSIC] install ABORTED - retained startup "
				        "volume is registered, held for host writes, or has incompatible protection\n");
				return;
			}
			fprintf(stderr, "[DISK-CLASSIC] reusing retained startup image '%s' (%s); "
			        "guest driver will register it anew\n", image,
			        retained.read_only ? "read-only" : "read-write");
		} else if (!DiskAttachHostVolume(image, read_only)) {
			// #38: the host open failed; nothing was attached and no guest trap ran.
			if (shared_owner) ns_shared_owner_fall_back(owner_generation, "attach-failed");
			fprintf(stderr, "[DISK-CLASSIC] install ABORTED - no volume attached\n");
			return;
		}
	}

	// #38: the owner takes a FREE unit (never 62), chosen before any guest trap.  On
	// app Macs Apple's .AppleCD holds unit 62, which made the old fixed-62 owner refuse
	// and withhold Unix.  If no usable unit exists, fall back to the classic path in
	// this same call: InstallDiskClassicNW() then runs the same picker and reports its
	// own outcome, and ExtFS publishes Unix with the classic label.
	int16 owner_refnum = 0;
	if (shared_owner) {
		const char *reason = "unknown";
		owner_refnum = ns_shared_owner_preflight(&reason);
		if (owner_refnum == 0) {
			ns_shared_owner_fall_back(owner_generation, reason);
			shared_owner = false;
		} else {
			fprintf(stderr, "[EXTFS-SINGLE-OWNER] owner unit chosen refnum=%d unit=%u generation=%u\n",
			        (int)owner_refnum, (unsigned)(uint16)~owner_refnum, (unsigned)owner_generation);
		}
	}
	const uint32 stub = shared_owner ? ns_disk_classic_install_at(owner_refnum, true)
                                  : InstallDiskClassicNW();
	if (shared_owner) {
		if (owner_generation != g_shared_owner_generation) return;
		if (!ns_shared_owner_finish(g_shared_owner, owner_generation, stub != 0)) return;
		fprintf(stderr, "[EXTFS-SINGLE-OWNER] %s generation=%u refnum=%d handle=%08x dce=%08x stub=%08x\n",
			stub ? "VERIFIED" : "FAILED", (unsigned)g_shared_owner_generation,
			(int)(stub ? g_shared_owner.refnum : owner_refnum),
			(unsigned)g_shared_owner.handle, (unsigned)g_shared_owner.dce, (unsigned)g_shared_owner.stub);
	}

	if (stub == 0) {
		fprintf(stderr, "[DISK-CLASSIC] install FAILED - see the reason above\n");
		return;
	}
	fprintf(stderr, "[DISK-CLASSIC] install COMPLETE stub=0x%08x refnum=%d DiskIconAddr=0x%08x\n",
	        (unsigned)stub, (int)DiskDrvrRefNum, (unsigned)DiskIconAddr);
	DiskDumpVolumeQueues("post-install");

	if (extfs_probe && !shared_owner)
		ns_disk_classic_extfs_probe("post-install");

	if (image == NULL) {
		// No named startup image to watch. Retained runtime volumes, if any,
		// were enumerated by DiskOpen and use their normal mount callbacks.
		fprintf(stderr, "[DISK-CLASSIC] driver open with no startup image; runtime "
		        "volumes use normal mount callbacks (#1012)\n");
		g_disk_classic_nw_state = DISK_CLASSIC_NW_DONE;
		return;
	}
	g_disk_classic_nw_installed_at = time(NULL);
	g_disk_classic_nw_state = DISK_CLASSIC_NW_OBSERVING;
}


// ============================================================================
// #2847 option (ii) D0 - boot-time .Disk HLE serving the BOOT disk (NS_II_BOOT_DISK_HLE)
// ============================================================================
//
// WHAT: research-profile gate (default OFF) for tracker #2847 option (ii): keep the real
//   Trampoline and NanoKernel, replace one emulated device with a host service.  Disk is
//   first.  When armed, the boot disk that product launchers deliver as NS_M18_ATA_IMAGE is
//   opened by the classic .Disk driver (shared/disk.cpp, host pread/pwrite) instead of the
//   KeyLargo ATA/DBDMA model (main_unix.cpp hands the path over; the ATA device stays
//   registered with no medium for D0, and NS_M18_DEV_ATA=0 removes it for D1).
//
// THE SEAM, and why it is not the retired OP_INSTALL_DRIVERS patch: on the native-display
//   product the genuine routine at 0x500009c4 must run, because it is ALSO the ROM display
//   initializer (it calls 0x50000b54 and the _DisplayDispatch discovery pass, #336); the old
//   SheepShaver patch replaced the whole routine with OP_INSTALL_DRIVERS + RTS.  So the seam
//   goes AFTER it returns: StartBoot calls it at 0x5000033a (`bsr.w $500009c4`) and then
//   0x5002b69c at 0x5000033e (`bsr.l`).  We retarget that bsr.l to an 8-byte stub in the
//   free 68k patch band, `EMUL_OP(INSTALL_DRIVERS); jmp $5002b69c`.  The jmp leaves StartBoot's
//   return address on the stack, so 0x5002b69c returns to 0x50000344 exactly as before.  The
//   drive is therefore in the drive queue at the same StartBoot point where OldWorld
//   SheepShaver's OP_INSTALL_DRIVERS ran, before the Start Manager looks for a boot volume.
//   Plain terms: we let the ROM's own setup finish, then slip one extra step in before the
//   next one, without moving anything the ROM already does.
//
// WHERE IT IS NOT: no byte in the NanoKernel/Trampoline range 0x310000-0x330000 is touched
//   (that would be #2847's D0 KILL), and no Open Firmware property is authored.  The two
//   writes are 68k MainCode 0x33e (6 bytes) and patch space 0x2fd800 (8 bytes).
//
// NESTED-EXECUTE68K RISK (#42, #2328): the install runs nested 68k traps from MODE_EMUL_OP
//   (NewPtrSysClear, DrvrInstallRsrvMem, HLock, Open -> AddDrive).  #42 measured a hang
//   doing the FULL classic InstallDrivers() on an early HEAVY NewWorld; .Disk alone was
//   later smoke-proven at that phase (see InstallDiskClassicNW()).  The `ENTER`/`RETURNED`
//   receipts below bracket it so a hang is named, not inferred.
//
// LIMITS, deliberately kept (do not widen without a new measurement):
//   - Sealed-plan path only.  The legacy mutator path (no admitted identity) is not
//     modelled; the seam refuses there rather than guessing.
//   - Exact preimage match of all 10 call-site bytes, the 0x500009bc pattern, and a free
//     patch band.  Any mismatch refuses the seam (fail-closed: with the image already
//     withheld from ATA, the boot visibly has no boot disk instead of silently using ATA).
//   - One install per boot; a re-entered seam is ignored.
//   - The post-[READY] receipt reads only; it says which driver serves the volume that
//     holds the open System file.  It does NOT establish write correctness, Restart, or
//     the ATAPI installer path.

extern "C" bool of_ci_ii_boot_disk_startlib_on(void);	// openfirmware_ci.cpp
static bool g_ii_seam_patched = false;
static bool g_ii_installed = false;

// The 68k patch band after ACCL_DISPOSE_CADENCE_PATCH_SPACE (0x2fd780 + 60 bytes).  Measured
// all 'kckc' fill in the decoded v02.28 image; check_rom_patch_space() re-verifies per boot.
static const uint32 II_BOOT_DISK_PATCH_SPACE = 0x2fd800;
// The StartLib-identity stub (below) is 20 words plus a 4-byte jmp target = 0x2c bytes; the
// free-space check covers 0x30, as newclassic PK-7 did.
static const uint32 II_STARTLIB_STUB_BYTES = 0x2c;
static const uint32 II_STARTLIB_STUB_SPACE = 0x30;
static bool g_ii_startlib_stub = false;		// the 0x2c-byte stub, not the 8-byte one, is live
static uint32 g_ii_startlib_block = 0;		// guest address of the lookup block (0 = none)

bool NsIiBootDiskHleArmed(void)
{
	/* #2851 New Classic takes the same seam. WHY: that profile has no Trampoline and no
	 * ATA model, so the .Disk HLE is its only boot-disk path; the image is attached
	 * read-only unless NS_PK_DISK_RW=1 (NsIiBootDiskInstall). The newworld arm is
	 * unchanged and paravirtual never arms it. */
	return MachineEnvFlag("NS_II_BOOT_DISK_HLE") &&
	       (MachineProfileIsNewWorld() || MachineProfileIsNewClassic());
}

bool NsIiBootDiskSeamOwnsInstallDriversOp(void)
{
	return g_ii_seam_patched;
}

void NsIiBootDiskPatchSeam(void)
{
	if (!NsIiBootDiskHleArmed())
		return;
	// StartBoot: 0x33a bsr.w $9c4 ; 0x33e bsr.l $2b69c ; and the 0x9bc driver-install
	// pattern immediately before the routine (the same pattern the sealed plan pins as
	// "patch68k-driver-install-policy").
	static const uint8 call_site[] = {0x61, 0x00, 0x06, 0x88, 0x61, 0xff, 0x00, 0x02, 0xb3, 0x5c};
	static const uint8 drvr_install_dat[] = {0xa7, 0x1e, 0x21, 0xc8, 0x01, 0x1c, 0x4e, 0x75};
	const uint32 site = 0x33a;
	if (memcmp(ROMBaseHost + site, call_site, sizeof(call_site)) != 0 ||
	    memcmp(ROMBaseHost + 0x9bc, drvr_install_dat, sizeof(drvr_install_dat)) != 0) {
		fprintf(stderr, "[II-DISK] seam REFUSED: StartBoot call-site preimage at 0x%x or the "
		        "0x9bc driver-install pattern does not match the measured v02.28 bytes; "
		        "boot disk is NOT served (fail-closed)\n", (unsigned)site);
		return;
	}
	/* New Classic always takes the StartLib-identity stub. WHY: its host-built tree
	 * carries mac-io/disk and /chosen bootpath (pseudo_kernel.cpp), and without the
	 * identity StartLib matches no drive and the ROM boot-device loop waits out its 25 s
	 * startup delay (#2851 PK-6/PK-7). On newworld the OF-CI gate still decides. */
	const bool startlib = MachineProfileIsNewClassic() || of_ci_ii_boot_disk_startlib_on();
	if (!check_rom_patch_space(II_BOOT_DISK_PATCH_SPACE, startlib ? II_STARTLIB_STUB_SPACE : 0x10)) {
		fprintf(stderr, "[II-DISK] seam REFUSED: patch space 0x%x not free; boot disk is NOT "
		        "served (fail-closed)\n", (unsigned)II_BOOT_DISK_PATCH_SPACE);
		return;
	}
	const uint32 bsrl = site + 4;				// 0x33e
	const uint32 orig_disp = ntohl(*(uint32 *)(ROMBaseHost + bsrl + 2));
	const uint32 orig_target = bsrl + 2 + orig_disp;	// 0x2b69c
	uint8 *stub = ROMBaseHost + II_BOOT_DISK_PATCH_SPACE;
	if (startlib) {
		/* #2847 (ii) follow-up, StartLib identity (see ns_ii_disk_startlib_identity).
		 * The EMUL_OP returns the lookup block in a0 (0 = none, which skips the
		 * lookup); the stub then calls RegistryCStrEntryLookup(NULL, block+18, block)
		 * through _NameRegistryDispatch ($ABE9, selector 0x0C) in the 68k stream and
		 * stores its OSErr at block+16.  WHY in-stream: a host CallMacOS/FindLibSymbol
		 * from this EMUL_OP is the nested-call wall (#42; PK-7 run2 halted on it).
		 * d0-d2/a0-a1 are saved and restored, so 0x5002b69c sees exactly the caller's
		 * registers, as with the 8-byte stub.  Ported from newclassic #2851 PK-7
		 * (classic-pk7 4f7f4406c); the encoding is unchanged. */
		static const uint16 kStub[] = {
			0x48e7, 0xe0c0,				// movem.l d0-d2/a0-a1,-(a7)
			M68K_EMUL_OP_INSTALL_DRIVERS,		// host: install .Disk, a0 = block
			0x2008, 0x6718,				// move.l a0,d0 ; beq.s skip
			0x2f08, 0x4868, 0x0012, 0x42a7,		// push &id, block+18, NULL
			0x700c, 0xabe9,				// moveq #$0c,d0 ; _NameRegistryDispatch
			0x206f, 0x0008, 0x3140, 0x0010,		// move.l 8(a7),a0 ; move.w d0,16(a0)
			0x4fef, 0x000c,				// lea 12(a7),a7
			0x4cdf, 0x0307,				// skip: movem.l (a7)+,d0-d2/a0-a1
			M68K_JMP,
		};
		static_assert(sizeof kStub + 4 == II_STARTLIB_STUB_BYTES, "stub size");
		for (size_t i = 0; i < sizeof kStub / sizeof kStub[0]; i++)
			*(uint16 *)(stub + 2 * i) = htons(kStub[i]);
		*(uint32 *)(stub + sizeof kStub) = htonl(ROMBase + orig_target);
		g_ii_startlib_stub = true;
	} else {
		stub[0] = M68K_EMUL_OP_INSTALL_DRIVERS >> 8;
		stub[1] = M68K_EMUL_OP_INSTALL_DRIVERS & 0xff;
		stub[2] = M68K_JMP >> 8;
		stub[3] = M68K_JMP & 0xff;
		*(uint32 *)(stub + 4) = htonl(ROMBase + orig_target);
	}
	*(uint32 *)(ROMBaseHost + bsrl + 2) = htonl(II_BOOT_DISK_PATCH_SPACE - (bsrl + 2));
	g_ii_seam_patched = true;
	fprintf(stderr, "[II-DISK] seam PATCHED: bsr.l @%08x -> stub %08x (EMUL_OP %04x; jmp %08x); "
	        "genuine 0x%08x driver/display routine untouched; NK range 0x310000-0x330000 "
	        "untouched; startlib-identity=%d\n", (unsigned)(ROMBase + bsrl),
	        (unsigned)(ROMBase + II_BOOT_DISK_PATCH_SPACE),
	        (unsigned)M68K_EMUL_OP_INSTALL_DRIVERS, (unsigned)(ROMBase + orig_target),
	        (unsigned)(ROMBase + 0x9c4), startlib ? 1 : 0);
}

/* #2847 (ii) follow-up: give StartLib a drive it can match, on the gated lane only.
 * WHY (technical): StartLib's GetStartupDevice (PEF +0x2660, the same code in the
 * v02.28 and 9.0.1 ROMs) picks the boot DQE by resolving /chosen bootpath to a Name
 * Registry entry and comparing it with each driver's Driver Gestalt answers ('nmrg'
 * RegEntryID, 'dvrf'/'intf' device address, 'ofpt' partition).  The product bootpath
 * names ata-3/ata-disk@0:6, which does not exist when .Disk serves the boot disk, and
 * .Disk had no 'nmrg', so no drive matched and the 68k boot-volume loop at 0x5000362c
 * waited out its 25 s deadline before its "any bootable drive" fallback
 * (BOOT-QUESTION-MARK-STALL.md).  (Plain terms: the boot waited because the ROM could
 * not tell which disk it had been told to start from.)
 * The OF-CI tree carries /pci/mac-io/disk@0 and a bootpath naming it
 * (openfirmware_ci.cpp).  This allocates the block whose RegEntryID the seam stub fills
 * in-stream; .Disk then answers 'nmrg' with it.  Block layout (system heap, lives for
 * the boot): +0 RegEntryID (16 bytes), +16 lookup OSErr (0xeeee = not run), +18 path.
 * Ported from the New Classic research branch (#2851 PK-7, classic-pk7 e934a0a82 +
 * 4f7f4406c). On newworld the node path is the product OF-CI one; on New Classic
 * (#2851) it is its host-built tree's mac-io:disk (below) and the stub is always used.
 * NOT changed: dCtlFlags, the declined 'boot' answer, the gate-unset product, and the
 * NS_II_BOOT_DISK_STARTLIB=0 control (identity stays 0, the 8-byte stub is written). */
static void ns_ii_disk_startlib_identity(void)
{
	/* New Classic's host-built tree has no pci node: its disk node sits directly under
	 * mac-io (pseudo_kernel.cpp PkBuildDeviceTree), so the lookup path differs. */
	static const char kPathOfCi[] = "Devices:device-tree:pci:mac-io:disk";
	static const char kPathNewClassic[] = "Devices:device-tree:mac-io:disk";
	const char *kPath = MachineProfileIsNewClassic() ? kPathNewClassic : kPathOfCi;
	const uint32 path_len = (uint32)strlen(kPath) + 1;
	M68kRegisters r;
	memset(&r, 0, sizeof r);
	r.d[0] = 18 + path_len;
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	if (r.a[0] == 0) {
		fprintf(stderr, "[II-DISK] StartLib identity NOT set (NewPtrSysClear failed)\n");
		return;
	}
	g_ii_startlib_block = (uint32)r.a[0];
	WriteMacInt16(g_ii_startlib_block + 16, 0xeeee);
	Host2Mac_memcpy(g_ii_startlib_block + 18, kPath, path_len);
	DiskSetStartLibIdentity(g_ii_startlib_block);
	fprintf(stderr, "[II-DISK] StartLib identity: block=%08x path='%s'; .Disk Driver Gestalt "
	        "'nmrg'=RegEntryID (stub $ABE9 lookup), 'dvrf'=0, 'intf'='ata ', 'ofpt'=4 "
	        "not-partitioned, 'boot' declined\n", (unsigned)g_ii_startlib_block, kPath);
}

uint32 NsIiBootDiskStartLibBlock(void)
{
	return g_ii_startlib_stub ? g_ii_startlib_block : 0;
}

bool NsIiBootDiskStartLibStub(void)
{
	return g_ii_startlib_stub;
}

void NsIiBootDiskInstall(void)
{
	static bool entered = false;
	if (entered) {
		fprintf(stderr, "[II-DISK] seam re-entered; ignoring (one install per boot)\n");
		return;
	}
	entered = true;
	const char *image = getenv("NS_M18_ATA_IMAGE");
	fprintf(stderr, "[II-DISK] seam ENTER image='%s' DrvQ[0x308]=%08x [0x30a]=%08x "
	        "BootDrive[0x210]=%04x UnitNtryCnt=%u (nested 68k traps follow; no RETURNED "
	        "line = hang)\n", image ? image : "(none)",
	        (unsigned)ReadMacInt32(0x308), (unsigned)ReadMacInt32(0x30a),
	        (unsigned)ReadMacInt16(0x210), (unsigned)ReadMacInt16(0x1d2));
	if (image == NULL || image[0] == 0) {
		fprintf(stderr, "[II-DISK] seam: no NS_M18_ATA_IMAGE; nothing to serve\n");
		return;
	}
	/* #2851 New Classic attaches READ-ONLY by default (the installer ISO). NS_PK_DISK_RW=1
	 * allows writes; receipted. Newworld is unchanged (read-write).
	 * WHY the receipt names the image and not a "private copy" (#2899): the research
	 * profile newclassic-disk-922 still writes a sheep per-run ATA_IMAGE copy, but the
	 * product profile newclassic-product-v0228 now writes the Mac's REAL system disk, with
	 * SiliconSheep's APFS clone snapshot (newclassic-snapshot.dsk) taken before launch as
	 * the only undo. In plain terms: guest writes land in the file named here, so read the
	 * path, not this line, to know whether it was a copy. This line cannot tell which
	 * protection the caller arranged; the snapshot's existence is SiliconSheep's receipt.
	 * The "READ-WRITE"/"READ-ONLY" tokens are kept: profile GUARD lines match them. */
	const bool nc = MachineProfileIsNewClassic();
	const bool nc_rw = nc && MachineEnvFlag("NS_PK_DISK_RW");
	if (nc)
		fprintf(stderr, "[II-DISK] newclassic attach %s image='%s' (NS_PK_DISK_RW=%d)\n",
		        nc_rw ? "READ-WRITE (guest writes persist in this image; any undo is the "
		                "caller's: per-run copy or SiliconSheep APFS snapshot)"
		              : "READ-ONLY", image, nc_rw ? 1 : 0);
	if (!DiskAttachHostVolume(image, nc && !nc_rw)) {
		fprintf(stderr, "[II-DISK] seam: attach FAILED; boot disk is NOT served\n");
		return;
	}
	// The guest's first requests to the boot driver localise any boot-time fault.  Bounded.
	DiskIoTraceArm(64);
	// StartLib reads DriverGestalt 'boot' as a boot key; upstream's {drive,refnum} answer
	// sends it down a SCSI lookup that faults (disk.cpp has the measurement).  Decline it.
	DiskDeclineBootGestalt(true);
	uint32 stub = 0;
	if (nc) {
		// #3737: On New Classic, claim DiskRefNum (-63, unit 62) for the single boot .Disk
		// driver when slot 62 is readable and free so ExtFS's -63 DQE never points at an
		// empty Unit Table slot during Mac OS 9.2.2 Shut Down. NewWorld stays unchanged.
		const uint32 utable = ReadMacInt32(0x11c);
		const uint32 count = ReadMacInt16(0x1d2);
		const bool utable_readable =
			utable != 0 && count > 62 && count <= 512 &&
			(uint64_t)utable >= RAMBase &&
			(uint64_t)utable + (uint64_t)count * 4 <= (uint64_t)RAMBase + RAMSize;
		const uint32 unit62_handle = utable_readable ? ReadMacInt32(utable + 62 * 4) : 0;
		if (ns_unit62_use_boot_disk_refnum(nc, utable_readable, count, unit62_handle)) {
			fprintf(stderr, "[II-DISK] newclassic claiming unit 62 (refnum=%d) for boot .Disk "
			        "(UTableBase=0x%08x UnitNtryCnt=%u UT[62]=0x%08x)\n",
			        (int)DiskRefNum, (unsigned)utable, (unsigned)count, (unsigned)unit62_handle);
			stub = ns_disk_classic_install_at((int16)DiskRefNum);
		} else {
			fprintf(stderr, "[II-DISK] newclassic unit 62 unavailable "
			        "(readable=%d UTableBase=0x%08x UnitNtryCnt=%u UT[62]=0x%08x); "
			        "falling back to InstallDiskClassicNW()\n",
			        (int)utable_readable, (unsigned)utable, (unsigned)count, (unsigned)unit62_handle);
			stub = InstallDiskClassicNW();
		}
	} else {
		stub = InstallDiskClassicNW();
	}
	g_ii_installed = (stub != 0);
	if (g_ii_installed && g_ii_startlib_stub)
		ns_ii_disk_startlib_identity();
	fprintf(stderr, "[II-DISK] seam RETURNED stub=0x%08x refnum=%d installed=%d "
	        "BootDrive[0x210]=%04x\n", (unsigned)stub, (int)DiskDrvrRefNum,
	        (int)g_ii_installed, (unsigned)ReadMacInt16(0x210));
	DiskDumpVolumeQueues("ii-boot-seam");
}

// Is `addr` a plausible guest RAM address for a `size`-byte read?  Reading a garbage
// pointer through ReadMacInt32 could fault the host, so the receipt refuses instead.
static bool ns_ii_ram_ptr(uint32 addr, uint32 size)
{
	return addr != 0 && addr >= RAMBase && addr + size <= RAMBase + RAMSize;
}

/* #1621 S3 / B-prime (#2847 E1): with NS_M18_XLATE armed the receipt also says how many Primes
 * were staged per page (review gap 3).  Unarmed it is empty, so D's receipt is unchanged. */
extern "C" volatile uint32_t ns_xlate_armed;
static const char *ns_ii_xlate_suffix(void)
{
	static char buf[64];
	if (!ns_xlate_armed)
		return "";
	snprintf(buf, sizeof buf, " xlate-span-staged=%llu", (unsigned long long)DiskPrimeSpanStaged());
	return buf;
}

void NsIiBootDiskReceiptTick(bool ready)
{
	static bool printed = false;
	if (printed || !ready || !g_ii_seam_patched)
		return;
	printed = true;
	// The boot volume, read the way the File Manager itself knows it: the System resource
	// file (SysMap, LM 0xA58) is open; its FCB (FCBSPtr LM 0x34E + refnum) names its VCB
	// (fcbVPtr +0x14); that VCB's vcbDRefNum (+0x4A) is the driver serving the volume.
	const int16 sys_ref = (int16)ReadMacInt16(0xa58);
	const uint32 fcbs = ReadMacInt32(0x34e);
	uint32 vcb = 0;
	if (sys_ref > 0 && ns_ii_ram_ptr(fcbs, (uint32)sys_ref + 0x18))
		vcb = ReadMacInt32(fcbs + sys_ref + 0x14);
	uint64 reads = 0, writes = 0, bytes = 0;
	DiskPrimeTotals(&reads, &writes, &bytes);
	if (!ns_ii_ram_ptr(vcb, 0x50)) {
		fprintf(stderr, "[II-DISK] boot-volume CANNOT MEASURE: SysMap=%d FCBSPtr=%08x vcb=%08x "
		        "(hle installed=%d refnum=%d prime reads=%llu writes=%llu bytes=%llu)\n",
		        (int)sys_ref, (unsigned)fcbs, (unsigned)vcb, (int)g_ii_installed,
		        (int)DiskDrvrRefNum, (unsigned long long)reads, (unsigned long long)writes,
		        (unsigned long long)bytes);
		return;
	}
	char name[32];
	unsigned len = ReadMacInt8(vcb + 0x2c);
	if (len > 27) len = 27;
	for (unsigned i = 0; i < len; i++)
		name[i] = (char)ReadMacInt8(vcb + 0x2d + i);
	name[len] = 0;
	const int16 drv_ref = (int16)ReadMacInt16(vcb + 0x4a);
	const int16 drv_num = (int16)ReadMacInt16(vcb + 0x48);
	const int16 vref = (int16)ReadMacInt16(vcb + 0x4e);
	const bool served = g_ii_installed && drv_ref == DiskDrvrRefNum;
	fprintf(stderr, "[II-DISK] boot-volume served-by=%s name='%s' vcb=%08x vcbDrvNum=%d "
	        "vcbDRefNum=%d vcbVRefNum=%d hle-refnum=%d BootDrive[0x210]=%04x SysMap=%d "
	        "prime reads=%llu writes=%llu bytes=%llu%s\n",
	        served ? ".Disk-HLE" : "OTHER", name, (unsigned)vcb, (int)drv_num, (int)drv_ref,
	        (int)vref, (int)DiskDrvrRefNum, (unsigned)ReadMacInt16(0x210), (int)sys_ref,
	        (unsigned long long)reads, (unsigned long long)writes, (unsigned long long)bytes,
	        ns_ii_xlate_suffix());
	/* #2847 E1 harness token (sizing report §1.8), printed only when XLATE is armed. */
	if (ns_xlate_armed)
		fprintf(stderr, "[II-DISK] served-by=%s xlate-span-staged=%llu\n",
		        served ? ".Disk-HLE" : "OTHER",
		        (unsigned long long)DiskPrimeSpanStaged());
	DiskDumpVolumeQueues("ii-ready");
}


// ============================================================================
// #1650 - restore upstream's invariant: unit 62 (DiskRefNum, -63) has a live .Disk
//         whenever ExtFS has mounted its drive  (NS_EXTFS_DISK_UNIT62, NewWorld default ON)
// ============================================================================
//
// ROOT CAUSE (#1650, VERIFIED from the #1639 RAM dump and source):
//   ExtFS _AddDrive()s its drive with dQRefNum = DiskRefNum (-63) (shared/extfs.cpp).  Upstream
//   SheepShaver's InstallDrivers() always installs and opens .Disk at that refnum, so upstream
//   never has a drive-queue element naming an empty Unit Table slot.  NewSheep skips the classic
//   InstallDrivers() on NewWorld (#42) and the #1010 supplementary install deliberately avoids
//   unit 62, so on NewWorld UTableBase[62] = 0 while ExtFS's drive says -63.  Mac OS walks the
//   drive queue and dereferences the unit entry with NO nil check (System gpch 16 at 002d517c,
//   looking for .EDisk; File Manager flush helper 001e1ece via vcbDRefNum): for our drive that
//   reads through address 0, whose contents are live heap data.  Benign or not depends on heap
//   layout; with NS_ROM_RUN_DIAGS the host SIGSEGVs at shutdown (ea 0x4400c08df9e1, #1639).
//   Plain terms: an address book entry pointing at a house that was never built; most visitors
//   happen to get lost harmlessly, one layout sends them off a cliff.
//
// THE FIX: when ExtFS has mounted and unit 62 is empty, install and open .Disk at -63 with the
//   #1010 relocate-and-install mechanics (ns_disk_classic_install_at), from the Process Manager
//   idle seam, a few seconds after the mount - never at boot, where #42's nested-install hang
//   lives.  Admission is ns_unit62_decide() (extfs_unit62_state.h, unit-tested).
//
// WHY IT IS SAFE (the limit that makes it so, keep it): the install is refused unless the host
//   .Disk backend holds NO drives and no other .Disk instance is open.  A backend with no drives
//   answers every drive-specific Prime/Control/Status with nsDrvErr (disk.cpp get_drive_info), so
//   a request routed by ExtFS's -63 label can reach no data and eject nothing.  The only calls it
//   answers noErr are drive-independent: Control 1 (KillIO), Control 65 (accRun, which walks an
//   empty drive list) and Status 43 (driver gestalt).  Static scan of the dumped System + ROM
//   (#1650 PR) found Control 7/23/43 and Status 43/120 sites keyed by a drive or VCB refnum; none
//   gets a noErr for a drive .Disk does not own.  Widening admission to a non-empty backend would
//   _AddDrive those images a second time - do not.
//
// WHAT THIS DOES NOT ESTABLISH: that a volume attached later over the #1012 RPC and served from
//   unit 62 is safe (unmeasured with this gate on); OldWorld (unchanged, never reaches this);
//   PPC-native callers (the static scan was 68k only).
//
// DEFAULT (#1858, 2026-09-26): a graduated NewWorld-default selector (MachineFrontierGate,
//   docs/newworld-boot/GRADUATED-SELECTORS.md).  Why it became the default: the empty unit is
//   only survivable while the word at guest $0 happens to point at readable memory; #1858 puts
//   hardware's 0xFFC10000 there (NS_LOWMEM_ZERO_CANONICAL), and with unit 62 empty the Shut Down
//   .EDisk walk then SIGSEGVs 3/3 (PR #2062).  On the #1909 Photoshop arm with VM OFF the default
//   path already crashes in the same walk, so installing cannot make THAT arm worse; with it on,
//   that arm's next wall is #1882's (NK window), which this gate does not address.
//   ⚠ VM ON is different (draft PR #2071): on ROM 9.0.1 v02.27 x VM on x photoshop701 the
//   install's .Disk Open crashed or hung in 2/2 runs that reached it (SUSPECTED: the relocated
//   stub/DCE are written through flat addresses the VM-on guest does not map the same way,
//   #1621).  That is why this default has not shipped.
//   Plain terms: build the house the address book already points at, instead of hoping visitors
//   get lost harmlessly.
//
// DELAY DEFAULT 0 (was 3): the walk that dereferences the empty unit can run within ~2 s of the
//   ExtFS mount (#1909 phase 2c, VERIFIED 2/2 on the vmOffErr arm), so a 3 s grace period left a
//   window in which the fix had not yet acted.  0 still acts from this idle seam, one tick after
//   the mount is first seen -- never at boot, where #42's nested-install hang lives.  The
//   measured runs behind the default used 0 (#1882 phase 2d 2/2; #1858 X1/X2 2/2).
//
// ROLLBACK: NS_EXTFS_DISK_UNIT62=0 (explicit; absence is ON for NewWorld).  Gate off, this
//   function reads the configuration once and returns; the disk.cpp census wrappers cost one
//   bool test per call.  Turning it off also disarms NS_LOWMEM_ZERO_CANONICAL (its reader
//   requires this gate), so the off arm is the historical behaviour, not a known crash.
//
// GATES:
//   NS_EXTFS_DISK_UNIT62          install (NewWorld default 1; =0 off).  Also arms the .Disk
//                                 call census.
//   NS_EXTFS_DISK_UNIT62_DELAY    seconds after the ExtFS mount before acting (default 0)
//   NS_EXTFS_DISK_UNIT62_PROBE    1 = ExtFS write probe after the decision; 2 = also a trap-level
//                                 Put Away equivalent (_Eject then _UnmountVol on the ExtFS
//                                 volume).  Independent of the install gate so a control arm can
//                                 run the same probe with the fix OFF.
static void ns_extfs_unit62_put_away(void)
{
	const char *volume = GetString(STR_EXTFS_VOLUME_NAME);
	if (volume == NULL || volume[0] == 0) {
		fprintf(stderr, "[EXTFS-UNIT62] put-away: CANNOT MEASURE - no ExtFS volume name\n");
		return;
	}
	char path[64];
	const int len = snprintf(path + 1, sizeof(path) - 1, "%s:", volume);
	if (len <= 0 || (size_t)len >= sizeof(path) - 1) {
		fprintf(stderr, "[EXTFS-UNIT62] put-away: CANNOT MEASURE - name too long\n");
		return;
	}
	path[0] = (char)len;
	SheepArray<SIZEOF_IOParam> pb_var;
	SheepString path_var(path);
	const uint32 pb = pb_var.addr();
	M68kRegisters r;

	// Finder's Put Away on a volume ejects then unmounts it.  _Eject is the call that can route
	// a Control(7) through the drive's refnum (-63), which is what this probe exists to exercise.
	for (uint32 i = 0; i < SIZEOF_IOParam; i += 2)
		WriteMacInt16(pb + i, 0);
	WriteMacInt32(pb + ioNamePtr, path_var.addr());
	r.a[0] = pb;
	fprintf(stderr, "[EXTFS-UNIT62] put-away: _Eject('%s') begin\n", path + 1);
	fflush(stderr);
	Execute68kTrap(0xa017, &r);		// PBEjectSync()
	const int16 eject_err = (int16)ReadMacInt16(pb + ioResult);

	for (uint32 i = 0; i < SIZEOF_IOParam; i += 2)
		WriteMacInt16(pb + i, 0);
	WriteMacInt32(pb + ioNamePtr, path_var.addr());
	r.a[0] = pb;
	Execute68kTrap(0xa00e, &r);		// PBUnmountVolSync()
	const int16 unmount_err = (int16)ReadMacInt16(pb + ioResult);
	fprintf(stderr, "[EXTFS-UNIT62] put-away: eject=%d unmount=%d\n", (int)eject_err, (int)unmount_err);
	DiskDumpVolumeQueues("unit62-after-put-away");
}

extern "C" volatile uint32_t ns_lowmem_zero_suspended;       // sheepshaver_glue.cpp: #1858 $0 seam

// #3360: file-scope per-generation state for ns_extfs_disk_unit62_tick() so same-PID Restart
// (EmulOpResetGuestServices -> ns_extfs_disk_unit62_reset) re-arms unit-62 .Disk backing after
// Gen-2 re-mounts ExtFS. Without this reset, state stays ST_DONE across generations and leaves
// ExtFS drive -63 without a unit-62 DCE on Gen-2 Shut Down.
enum ExtfsUnit62TickState {
	EXTFS_UNIT62_ST_UNREAD = -1,
	EXTFS_UNIT62_ST_OFF = 0,
	EXTFS_UNIT62_ST_WAIT = 1,
	EXTFS_UNIT62_ST_DONE = 2
};
static int g_extfs_unit62_state = EXTFS_UNIT62_ST_UNREAD;
static time_t g_extfs_unit62_mounted_at = 0;

void ns_extfs_disk_unit62_reset(void)
{
	++g_shared_owner_generation;
	g_shared_owner_requested = -1;
	g_shared_owner_sysv = 0;
	if (ns_shared_disk_owner_requested())
		fprintf(stderr, "[EXTFS-SINGLE-OWNER] RESET generation=%u\n", (unsigned)g_shared_owner_generation);
	g_shared_owner = { NS_SHARED_OWNER_WAIT, g_shared_owner_generation, 0, 0, 0, 0 };

	g_extfs_unit62_state = EXTFS_UNIT62_ST_UNREAD;
	g_extfs_unit62_mounted_at = 0;
	g_disk_classic_restore_pending = false;
	// A same-PID Restart wipes the guest the bind described; the retained host
	// volume is registered anew by the normal install.
	g_disk_classic_restore_preattached = false;
	g_disk_classic_restore_bind_result = 0;
	g_disk_classic_nw_state = DISK_CLASSIC_NW_UNREAD;
	g_disk_classic_nw_installed_at = 0;
	g_disk_classic_nw_ready_at = 0;
	// NewWorld (sony_offset == 0) allocates DiskIconAddr in guest RAM via DiskRelocateIcon(),
	// which ns_newworld_reset_machine() wipes; OldWorld (sony_offset != 0) keeps DiskIconAddr
	// in ROM (set by PatchROM() before OP_RESET) and must preserve it.
	DiskResetGuestDriverState(sony_offset == 0);
}

void ns_extfs_disk_unit62_tick(bool extfs_mounted)
{
	const int owner_status = ns_shared_disk_owner_status(g_shared_owner_sysv);
	// #38: a FAILED owner now lets Unix publish on the classic path with the -63 label,
	// so it needs the same #2298 [$0] hand-back the classic path gets when unit 62 is
	// empty (Shut Down's .EDisk walk otherwise faults through [$0]).  It therefore runs
	// the legacy DECISION below, but never the legacy install or probes: the failed
	// owner's DCE may still be open on the backend.  By admission order that decision
	// cannot reach INSTALL anyway (single-owner scope requires the classic path armed,
	// which refuses first); the explicit check below keeps that true if the order moves.
	// FALLBACK reports OFF and takes the ordinary legacy path.
	const bool owner_failed = owner_status == NS_SHARED_OWNER_FAILED;
	if (owner_status != NS_SHARED_OWNER_OFF && !owner_failed) {
		// One owner already serves the backend; the legacy empty-backend installer
		// must never install or probe while Unix is still withheld.
		static uint32 probed_generation = 0;
		if (extfs_mounted && g_shared_owner.phase == NS_SHARED_OWNER_VERIFIED &&
			probed_generation != g_shared_owner_generation) {
			probed_generation = g_shared_owner_generation;
			const char *probe = getenv("NS_M18_DISK_CLASSIC_EXTFS_PROBE");
			if (probe && atoi(probe) != 0) ns_disk_classic_extfs_probe("single-owner");
		}
		return;
	}

	static bool gate = false;
	static int probe = 0;
	static int delay_s = 0;

	if (g_extfs_unit62_state == EXTFS_UNIT62_ST_UNREAD) {
		g_extfs_unit62_state = EXTFS_UNIT62_ST_OFF;
		gate = MachineFrontierGate("NS_EXTFS_DISK_UNIT62");
		probe = ns_disk_classic_env_int("NS_EXTFS_DISK_UNIT62_PROBE", 0);
		delay_s = ns_disk_classic_env_int("NS_EXTFS_DISK_UNIT62_DELAY", 0);
		if (delay_s < 0)
			delay_s = 0;
		if (!gate && probe == 0)
			return;				// the default: silent, nothing read from the guest
		fprintf(stderr, "[EXTFS-UNIT62] ARMED fix=%d probe=%d delay=%ds newworld=%d newclassic=%d (#1650)\n",
		        (int)gate, probe, delay_s, (int)MachineProfileIsNewWorld(),
		        (int)MachineProfileIsNewClassic());
		g_extfs_unit62_state = EXTFS_UNIT62_ST_WAIT;
	}
	if (g_extfs_unit62_state != EXTFS_UNIT62_ST_WAIT || !extfs_mounted)
		return;

	const time_t now = time(NULL);
	if (g_extfs_unit62_mounted_at == 0) {
		g_extfs_unit62_mounted_at = now;
		return;
	}
	if (now - g_extfs_unit62_mounted_at < delay_s)
		return;
	// One-shot BEFORE any trap: the probe and the install nest guest execution, and a nested
	// idle must not start a second install into a half-installed unit.
	g_extfs_unit62_state = EXTFS_UNIT62_ST_DONE;

	if (gate) {
		NsUnit62Inputs in = {};
		in.gate_on = true;
		in.newworld = MachineProfileIsNewWorld();
		in.newclassic = MachineProfileIsNewClassic();
		in.extfs_mounted = extfs_mounted;
		const uint32 utable = ReadMacInt32(0x11c);
		in.unit_count = ReadMacInt16(0x1d2);
		in.utable_readable = utable != 0 && in.unit_count != 0 && in.unit_count <= 512;
		in.unit62_handle = (in.utable_readable && in.unit_count > 62)
		                       ? ReadMacInt32(utable + (uint32)(~DiskRefNum) * 4) : 0;
		int16 extfs_drive = 0;
		in.extfs_dqe_found = DiskFindDriveQueueRefNum(DiskRefNum, &extfs_drive);
		in.disk_driver_open = DiskDriverIsOpen();
		in.disk_volume_count = DiskVolumeCount();
		{
			// Mirror ns_disk_classic_nw_install_tick()'s arming exactly.
			const char *arm_env = getenv("NS_M18_DISK_CLASSIC");
			const bool explicit_arm = arm_env != NULL && arm_env[0] != 0;
			const char *image = getenv("NS_M18_DISK_CLASSIC_IMAGE");
			const bool has_image = image != NULL && image[0] != 0;
			in.classic_path_armed = ns_disk_classic_env_int("NS_M18_DISK_CLASSIC", 1) != 0
			                        && (has_image || explicit_arm);
		}
		in.coherent_vmon_active = ns_coherent_vmon_active;
		NsUnit62Verdict v = ns_unit62_decide(in);
		/* #2298: a refusal that leaves ExtFS's -63 drive unbacked gets the #1858 $0 hand-back
		 * (ns_lowmem_zero_suspended = 1), or Shut Down's .EDisk walk reads "Entr" through [$0]
		 * and faults (measured with the #1010 classic .Disk armed and with VM-on active).
		 * New Classic uses PseudoKernel rather than SheepExcProgramShim, so never mutate
		 * NewWorld's ns_lowmem_zero_suspended latch on New Classic (#3737). */
		if (!MachineProfileIsNewClassic() &&
		    ns_unit62_verdict_leaves_extfs_unbacked(v) && ns_lowmem_zero_suspended == 0) {
			ns_lowmem_zero_suspended = 1;
			fprintf(stderr, "[EXTFS-UNIT62] %s leaves ExtFS drive -63 without unit 62; the #1858 $0 "
			        "word returned to the historical reseed (#2298)\n", ns_unit62_verdict_name(v));
		}
		fprintf(stderr, "[EXTFS-UNIT62] decision=%s UTableBase=0x%08x UnitNtryCnt=%u UT[62]=0x%08x "
		        "extfs_dqe=%d extfs_drive=%d disk_open=%d disk_volumes=%d classic_armed=%d\n",
		        ns_unit62_verdict_name(v), (unsigned)utable, (unsigned)in.unit_count,
		        (unsigned)in.unit62_handle, (int)in.extfs_dqe_found, (int)extfs_drive,
		        (int)in.disk_driver_open, in.disk_volume_count, (int)in.classic_path_armed);
		if (v == NS_UNIT62_INSTALL && owner_failed) {
			fprintf(stderr, "[EXTFS-UNIT62] INSTALL withheld: the single owner failed this "
			        "generation and may still hold the .Disk backend (#38)\n");
		} else if (v == NS_UNIT62_INSTALL) {
			DiskCallCensusArm(extfs_drive);
			DiskDumpVolumeQueues("unit62-pre-install");
			const uint32 stub = ns_disk_classic_install_at((int16)DiskRefNum);
			const uint32 ut62 = ReadMacInt32(ReadMacInt32(0x11c) + (uint32)(~DiskRefNum) * 4);
			const uint32 dce = ut62 ? ReadMacInt32(ut62) : 0;
			if (stub != 0 && dce != 0) {
				fprintf(stderr, "[EXTFS-UNIT62] INSTALLED refnum=%d unit=%u handle=0x%08x dce=0x%08x "
				        "driver=0x%08x flags=0x%04x extfs_drive=%d DiskDrvrRefNum=%d\n",
				        (int)DiskRefNum, (unsigned)~DiskRefNum, (unsigned)ut62, (unsigned)dce,
				        (unsigned)ReadMacInt32(dce + dCtlDriver),
				        (unsigned)ReadMacInt16(dce + dCtlFlags), (int)extfs_drive, (int)DiskDrvrRefNum);
			} else {
				fprintf(stderr, "[EXTFS-UNIT62] install FAILED stub=0x%08x UT[62]=0x%08x "
				        "(see [DISK-CLASSIC] lines above)\n", (unsigned)stub, (unsigned)ut62);
			}
			DiskDumpVolumeQueues("unit62-post-install");
		}
	}

	if (probe >= 1 && !owner_failed)
		ns_disk_classic_extfs_probe(gate ? "unit62-fix-on" : "unit62-fix-off");
	if (probe >= 2 && !owner_failed)
		ns_extfs_unit62_put_away();
	fflush(stderr);
}


// ============================================================================
// #1012 - runtime writable volumes: attach, detach, and the coherence window
// ============================================================================
//
// THE MECHANISM, AND WHY IT IS THE ONLY ONE.
//
//   PBUnmountVol  ->  the host writes  ->  DiskRepresentDrive()
//                                      ->  RPC-owner PBMountVol
//                                      ->  #332 diskEvt fallback only if no VCB appears
//
// DiskRepresentDrive() re-asserts dsDiskInPlace and retires its old exact
// (drive, refnum) fallback budget; it neither posts diskEvt nor mounts a volume.
// ns_vol_execute_window_close() is the RPC owner that then calls ns_vol_mount_drive().
// Other standalone DiskRepresentDrive() callers do not thereby invoke PBMountVol. This
// division leaves guest File Manager as the VCB creator and keeps any retry bounded.
//
// Measured (commit de9ff3733 "feat(disk): writable volumes for a running Mac"):
// a host write to a volume the guest has MOUNTED is unconditionally unsafe. From
// a volume verified structurally clean, the host adding one file left it clean,
// a guest _FlushVol left it clean, and then ONE 4 KB guest file create produced
// 141 violations - 131 in-use allocation blocks marked FREE in the bitmap, then
// two cross-linked blocks, one of them shared between a file and the catalog
// B-tree itself.  Every call returned err=0 throughout.  Reads went wrong even
// EARLIER: on a volume the checker still called clean, reading a file returned a
// different file's bytes with err=0.  So "write anyway and verify afterwards" is
// not a fallback, and _FlushVol is the wrong direction - it pushes the guest's
// stale cache OUT, which is exactly how it reaches the disk.
//
// The unmount/re-present cycle costs 0.213 s of guest-visible unavailability,
// dominated by the host's own write, and leaves the volume clean in both
// directions.  Two boundaries constrain the code below:
//
//   B1  PBUnmountVol returns -47 (fBsyErr) while any application holds a file
//       open.  The host write is then REFUSED - never forced, never queued
//       behind a force-unmount, because forcing IS the 141-violation scenario.
//       NS_VOL_BUSY is its own outcome so the UI can say why.
//   B5  PBEject is a one-way door on this driver: after it, every PBMountVol
//       answers -65 for the rest of the boot, because nothing re-asserts
//       dsDiskInPlace.  Re-present is DiskRepresentDrive(), never an eject.
//
// WHY A MAILBOX.  The RPC handlers run on the video refresh thread.  Every
// operation here enters 68k traps, which only the Process Manager idle seam may
// do, so a request is posted and the seam executes it.  The requesting thread
// waits with its own deadline and gets NS_VOL_TIMEOUT rather than hanging.

enum {
	ns_vol_fBsyErr = -47,		// "File is busy" - B1
	ns_vol_ioVolIndex = 28,		// HVolumeParam.ioVolIndex (i16)
	ns_vol_ioVAtrb = 38,		// HVolumeParam.ioVAtrb
	ns_vol_ioFCBVRefNum = 52,	// FCBPBRec.ioFCBVRefNum
	ns_vol_ioVDrvInfo = 66,		// HVolumeParam.ioVDrvInfo (u16, drive number)
	ns_vol_SIZEOF_HVolumeParam = 122
};

enum NsVolumeRequestKind {
	NS_VOL_REQ_ATTACH = 1,
	NS_VOL_REQ_DETACH,
	NS_VOL_REQ_WINDOW_OPEN,
	NS_VOL_REQ_WINDOW_CLOSE
};

struct NsVolumeRequest {
	bool in_use;			// claimed by a caller
	bool ready;				// filled in, waiting for the seam
	bool done;				// the seam has finished it
	bool abandoned;			// the caller timed out; the seam frees the slot
	NsVolumeRequestKind kind;
	bool read_only;
	char path[1024];
	NsVolumeResult result;
	uint64 request_id;
	uint64 enqueue_idle;
	uint64 dequeue_idle;
	uint32 boot_generation;
};

static const int NS_VOL_SLOTS = 4;
static NsVolumeRequest ns_vol_slots[NS_VOL_SLOTS];
static pthread_mutex_t ns_vol_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ns_vol_cond = PTHREAD_COND_INITIALIZER;
static uint64 ns_vol_idle_generation = 0;
// CPU-thread-owned continuation; the mailbox remains owned across host timeouts.
// A boot reset invalidates its tokens before the old guest execution is discarded.
static bool ns_vol_servicing = false;
static uint32 ns_vol_boot_generation = 1;
static int ns_vol_mount_slot = -1;
static int16 ns_vol_pending_mount = 0;
static uint32 ns_vol_eject_generation = 0;
static M68kRegisters ns_vol_mount_saved;
static NsVolumeResult ns_vol_mount_result;
static uint64 ns_vol_mount_started = 0;
static uint32 ns_vol_mount_phase = 0;

static bool ns_vol_mount_continuation_available(void)
{
#if EMULATED_PPC
	if (!MachineProfileIsNewWorld() || !RomCompatIsV0228()) return false;
	static const std::vector<uint8_t> stub = VolumeMountStubBytes(
		M68K_EMUL_OPCODE_BASE + M68K_EMUL_SELECTOR_VOLUME_MOUNT);
	return memcmp(ROMBaseHost + kVolumeMountStubOffset, &stub[0], stub.size()) == 0;
#else
	return false;
#endif
}

static void ns_vol_lifecycle(const NsVolumeRequest &req, int slot, const char *phase)
{
	fprintf(stderr, "[DISK-VOL-RPC] request=%llu slot=%d phase=%s enqueue_idle=%llu "
	        "dequeue_idle=%llu ready=%d done=%d abandoned=%d\n",
	        (unsigned long long)req.request_id, slot, phase,
	        (unsigned long long)req.enqueue_idle,
	        (unsigned long long)req.dequeue_idle, (int)req.ready, (int)req.done,
	        (int)req.abandoned);
	fflush(stderr);
}

const char *NsVolumeOutcomeName(NsVolumeOutcome outcome)
{
	switch (outcome) {
		case NS_VOL_OK:				return "ok";
		case NS_VOL_ALREADY:		return "already";
		case NS_VOL_NOT_ATTACHED:	return "not-attached";
		case NS_VOL_OPEN_FAILED:	return "open-failed";
		case NS_VOL_BAD_PATH:		return "bad-path";
		case NS_VOL_NOT_INSTALLED:	return "driver-not-installed";
		case NS_VOL_BUSY:			return "refused-busy";
		case NS_VOL_UNMOUNT_FAILED:	return "unmount-failed";
		case NS_VOL_NO_DRIVE:		return "no-drive";
		case NS_VOL_WINDOW_NOT_OPEN:return "window-not-open";
		case NS_VOL_TIMEOUT:		return "timeout";
		case NS_VOL_QUEUE_FULL:		return "queue-full";
	}
	return "unknown";
}

static uint64 ns_vol_now_ns(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (uint64)ts.tv_sec * 1000000000ULL + (uint64)ts.tv_nsec;
}

// --- guest-side primitives (idle seam only) --------------------------------

// Resolve the vRefNum of the mounted volume sitting on `drive`.
//
// BY DRIVE, NOT BY NAME, and never with ioVolIndex = -1: that form silently
// answers for the BOOT volume (measured in the coherence spike's discarded run
// 1 - err=0, but drive=8 refnum=-54, so an unmount targeted Apple's ATA disk and
// came back -47 because the boot volume has files open).  Enumerating with
// ioVolIndex = 1..N and comparing ioVDrvInfo can only ever answer for a volume
// that really is on our drive.  Returns 0 - never a guess - when none is.
// Positive synchronous PB result sentinel: unchanged means no measured receipt,
// never noErr. The setup CD check and diagnostic probes opt in.
static const int16 ns_probe_pending_result = 32767;

static int16 ns_vol_vrefnum_for_drive(int16 drive, char *name, unsigned name_size,
                                     uint32 expected_generation = 0, bool *locked = NULL)
{
	if (name != NULL && name_size > 0)
		name[0] = 0;
	SheepVar pb_var(ns_vol_SIZEOF_HVolumeParam);
	SheepVar name_var(64);
	const uint32 pb = pb_var.addr();
	M68kRegisters r;
	for (int index = 1; index <= 32; index++) {
		for (unsigned i = 0; i < ns_vol_SIZEOF_HVolumeParam; i += 2)
			WriteMacInt16(pb + i, 0);
		WriteMacInt32(pb + ioNamePtr, name_var.addr());
		WriteMacInt16(pb + ioVRefNum, 0);
		WriteMacInt16(pb + ns_vol_ioVolIndex, (uint16)index);
		r.a[0] = pb;
        if (expected_generation) WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
		Execute68kTrap(0xa207, &r);		// PBHGetVInfo()
        // Optional probe ownership only; ordinary product callers retain their
        // existing resolver contract. Never inspect a discarded probe PB.
        if (expected_generation && expected_generation != ns_vol_boot_generation)
            return 0;
        const int16 result = (int16)ReadMacInt16(pb + ioResult);
        if (expected_generation && result == ns_probe_pending_result) return 0;
		if (result != noErr)
			break;
		if ((int16)ReadMacInt16(pb + ns_vol_ioVDrvInfo) != drive)
			continue;
		if (locked)
			*locked = (ReadMacInt16(pb + ns_vol_ioVAtrb) & 0x8080) != 0;
		if (name != NULL && name_size > 0) {
			unsigned len = ReadMacInt8(name_var.addr());
			if (len > name_size - 1)
				len = name_size - 1;
			unsigned i;
			for (i = 0; i < len; i++)
				name[i] = (char)ReadMacInt8(name_var.addr() + 1 + i);
			name[i] = 0;
		}
		return (int16)ReadMacInt16(pb + ioVRefNum);
	}
	return 0;
}

// PBUnmountVol on a vRefNum resolved above.  Returns the File Manager's error.
static int16 ns_vol_unmount(int16 vrefnum, uint32 expected_generation = 0)
{
	SheepVar pb_var(ns_vol_SIZEOF_HVolumeParam);
	const uint32 pb = pb_var.addr();
	for (unsigned i = 0; i < ns_vol_SIZEOF_HVolumeParam; i += 2)
		WriteMacInt16(pb + i, 0);
	WriteMacInt32(pb + ioNamePtr, 0);
	WriteMacInt16(pb + ioVRefNum, (uint16)vrefnum);
	if (expected_generation)
		WriteMacInt16(pb + ioResult, ns_probe_pending_result);
	M68kRegisters r;
	r.a[0] = pb;
	Execute68kTrap(0xa00e, &r);		// PBUnmountVol()
	if (expected_generation && expected_generation != ns_vol_boot_generation)
		return ns_probe_pending_result;
	return (int16)ReadMacInt16(pb + ioResult);
}

// Ask the guest File Manager to consume one host-authorized arrival now. The
// former RPC path posted diskEvt and then hoped the foreground event loop would
// consume it; live parallel runs measured three successful PostEvent returns
// with the DQE in-place but no VCB. PBMountVol is still the public guest API and
// remains the sole creator/validator of the VCB, so this fixes notification
// delivery without manufacturing mount state or accepting damaged media.
static int16 ns_vol_mount_drive(int16 drive)
{
	if (ns_vol_mount_continuation_available()) {
		// The owning idle request stages just the drive. The guest allocates its
		// PB after this EmulOp returns; no SheepVar pointer escapes its scope.
		ns_vol_pending_mount = drive;
		return noErr; // staged, not a PBMountVol result (no completion claim)
	}
	SheepVar pb_var(ns_vol_SIZEOF_HVolumeParam);
	const uint32 pb = pb_var.addr();
	for (unsigned i = 0; i < ns_vol_SIZEOF_HVolumeParam; i += 2)
		WriteMacInt16(pb + i, 0);
	WriteMacInt32(pb + ioNamePtr, 0);
	WriteMacInt16(pb + ioVRefNum, (uint16)drive);
	M68kRegisters r;
	r.a[0] = pb;
	Execute68kTrap(0xa00f, &r); // PBMountVol()
	return (int16)ReadMacInt16(pb + ioResult);
}

// --- request execution (idle seam only) ------------------------------------

static void ns_vol_result_from_state(const DiskVolumeState &state, NsVolumeResult *out)
{
	out->drive = state.drive;
	out->num_blocks = state.num_blocks;
}

static void ns_vol_execute_attach(const char *path, bool read_only, NsVolumeResult *out)
{
	if (path[0] == 0) {
		out->outcome = NS_VOL_BAD_PATH;
		return;
	}
	if (!DiskDriverIsOpen()) {
		// Attaching now would leave a drive nothing ever announces: DiskOpen()
		// enumerates the list once, and it has not run.  Refuse rather than
		// leave behind a volume the guest will never see.
		out->outcome = NS_VOL_NOT_INSTALLED;
		return;
	}

	DiskVolumeState state;
	if (DiskVolumeStateForPath(path, &state)) {
		// Idempotent: the same image attached twice is the same volume, and a
		// second Sys_open would hand the guest two drive queue entries for one
		// set of bytes.
		out->outcome = NS_VOL_ALREADY;
		ns_vol_result_from_state(state, out);
		if (state.drive != 0)
			DiskFindVolumeForDrive(state.drive, out->volume_name,
			                       sizeof(out->volume_name));
		return;
	}
	// Restoring an empty driver loses the process-local icon pointer. Defer
	// relocation until a real attach so idle resumes allocate no guest memory.
	if (!DiskIconAddr && g_disk_classic_nw_state == DISK_CLASSIC_NW_RESTORED) {
		if (!ns_disk_classic_allocate_icon(g_shared_owner_generation) || !DiskDriverIsOpen()) {
			out->outcome = NS_VOL_NOT_INSTALLED;
			return;
		}
	}
	if (!DiskAttachHostVolume(path, read_only)) {
		out->outcome = NS_VOL_OPEN_FAILED;
		return;
	}
	DiskInstallPendingDrives();
	if (!DiskVolumeStateForPath(path, &state) || state.drive == 0) {
		out->outcome = NS_VOL_NO_DRIVE;
		return;
	}
	out->outcome = NS_VOL_OK;
	ns_vol_result_from_state(state, out);
	const int16 mount_err = ns_vol_mount_drive(state.drive);
	if (ns_vol_pending_mount == 0)
		fprintf(stderr, "[DISK-VOL] PBMountVol drive=%d result=%d after attach\n",
		        (int)state.drive, (int)mount_err);
	// Report only the attach here. The caller still polls the independently read
	// VCB queue and never turns PBMountVol's return into an invented mount claim.
}

extern bool ns_os93_initial_cd_present();
extern "C" volatile uint32_t g_ns_boot_generation;

// OP_RESET can invalidate the volume mailbox even during startup. The
// machine generation advances only on a real same-process Restart. The
// same reset clears the [READY] latch before guest execution resumes.
static uint32 ns_os93_desktop_generation()
{
	const uint32 boot = __atomic_load_n(&g_ns_boot_generation, __ATOMIC_ACQUIRE);
	return EmulOpGuestDesktopReady() ? boot : 0;
}

// OS 9.2.2 reports drive 8 for the sole writable setup target and drive 4
// for the CD. Verify the System resource file's actual volume via SysMap and
// PBGetFCBInfo. A boot-device preference alone cannot prove it was used.
static int16 ns_os93_system_drive(uint32 generation)
{
	const int16 system_file = (int16)ReadMacInt16(0xa58);
	if (system_file <= 0)
		return 0;
	SheepVar pb_var(ns_vol_SIZEOF_HVolumeParam);
	const uint32 pb = pb_var.addr();
	for (unsigned i = 0; i < ns_vol_SIZEOF_HVolumeParam; i += 2)
		WriteMacInt16(pb + i, 0);
	WriteMacInt16(pb + ioResult, ns_probe_pending_result);
	WriteMacInt16(pb + ioRefNum, (uint16)system_file);
	M68kRegisters r = {};
	r.a[0] = pb;
	r.d[0] = 8; // PBGetFCBInfoSync
	Execute68kTrap(0xa260, &r);
	if (generation != ns_vol_boot_generation || ReadMacInt16(pb + ioResult) != noErr)
		return 0;
	const int16 system = (int16)ReadMacInt16(pb + ns_vol_ioFCBVRefNum);
	if (!system) return 0;
	if (system == ns_vol_vrefnum_for_drive(8, NULL, 0, generation)) return 8;
	if (generation == ns_vol_boot_generation &&
	    system == ns_vol_vrefnum_for_drive(4, NULL, 0, generation)) return 4;
	return 0;
}

// Run at the same non-reentrant idle seam as detach, but before the host
// commits the boot role or asks for any media changes. A busy companion
// must not veto an otherwise verified hard-disk boot.
static void ns_os93_report_system_drive()
{
	static const bool setup = [] {
		const char *mode = getenv("NS_OS93_STARTUP");
		return mode && !strcmp(mode, "installer");
	}();
	if (!setup) return;
	const uint32 boot = ns_os93_desktop_generation();
	static uint32 reported = 0;
	if (!boot || reported == boot || !ns_vol_mount_continuation_available()) return;

	// A transient File Manager failure gets a bounded retry. Never carry
	// the result of a trap across a reset, even if the drive number matches.
	static uint32 probing = 0;
	static unsigned attempts = 0;
	static uint64 retry_at = 0;
	if (probing != boot) {
		probing = boot;
		attempts = 0;
		retry_at = 0;
	}
	const uint64 now = ns_vol_now_ns();
	if (now < retry_at) return;
	const uint32 generation = ns_vol_boot_generation;
	const int16 drive = ns_os93_system_drive(generation);
	if (generation != ns_vol_boot_generation || boot != ns_os93_desktop_generation()) return;
	if (!drive && ++attempts < 5) {
		retry_at = now + 250000000ULL;
		return;
	}
	reported = boot;
	fprintf(stderr, "[OS93] System file drive=%d generation=%u\n", (int)drive, boot);
}

// The launcher requests the staged companion's detach after seeing hard-disk
// Finder on Restart. Only that detach may also retire the original Apple CD.
// This runs on the File Manager idle seam. A raw ATAPI swap would pull the
// medium from a still-mounted volume and leave a stale icon or a read error.
static void ns_os93_eject_setup_cd(uint32 generation, uint32 boot_generation)
{
	if (generation != ns_vol_boot_generation || !ns_vol_mount_continuation_available() ||
	    !NsOs93SetupMedia::same_desktop(boot_generation, ns_os93_desktop_generation()) ||
	    !ns_os93_initial_cd_present())
		return;
	const int16 drive = 4;
	bool locked = false;
	char name[32];
	const int16 cd = ns_vol_vrefnum_for_drive(drive, name, sizeof(name), generation, &locked);
	if (!cd || !locked || strcmp(name, "Mac OS 9.2.2") || !ns_os93_initial_cd_present()) {
		fprintf(stderr, "[OS93] Apple CD retained: installer volume unconfirmed\n");
		return;
	}
	// Refuse a busy CD before asking the driver to eject. The companion
	// has already detached, independently of this optional cleanup.
	const int16 err = ns_vol_unmount(cd, generation);
	if (err != noErr || generation != ns_vol_boot_generation || !ns_os93_initial_cd_present()) {
		fprintf(stderr, "[OS93] Apple CD eject skipped after unmount result=%d\n", (int)err);
		return;
	}
	// PBEjectSync stalled inside nested Execute68kTrap on 9.2.2. Return
	// to the guest before entering its driver, just as for PBMountVol.
	ns_vol_pending_mount = drive;
	ns_vol_eject_generation = boot_generation;
}

static void ns_vol_execute_detach(const char *path, uint32 boot_generation, NsVolumeResult *out)
{
	const uint32 generation = ns_vol_boot_generation;
	DiskVolumeState state;
	if (!DiskVolumeStateForPath(path, &state)) {
		// A later warm Restart can confirm the same installation again.
		// Only the absent setup medium we already detached is idempotent.
		out->outcome = ns_os93_media.retired(path) ? NS_VOL_ALREADY : NS_VOL_NOT_ATTACHED;
		return;
	}
	ns_vol_result_from_state(state, out);

	const char *setup = getenv("NS_OS93_STARTUP");
	const char *image = getenv("NS_M18_DISK_CLASSIC_IMAGE");
	const bool companion = setup && !strcmp(setup, "installer") && state.read_only &&
	                       image && image[0] && !strcmp(image, state.path);
	// No unmount until the actual System file is on the target. An earlier
	// request may arrive during a restart back to the Apple installer.
	if (companion && (!ns_os93_media.can_detach(state.path, state.installed, state.drive,
	                                           boot_generation, ns_os93_desktop_generation()) ||
	                  ns_os93_system_drive(generation) != 8)) {
		out->outcome = NS_VOL_BUSY;
		return;
	}

	if (state.drive != 0) {
		const uint32 expected = companion ? generation : 0;
		const int16 vrefnum = ns_vol_vrefnum_for_drive(state.drive, out->volume_name,
		                                               sizeof(out->volume_name), expected);
		if (companion && generation != ns_vol_boot_generation) {
			out->outcome = NS_VOL_BUSY;
			return;
		}
		if (vrefnum != 0) {
			const int16 err = ns_vol_unmount(vrefnum, expected);
			out->os_err = err;
			if (err == ns_vol_fBsyErr) {
				// B1 again, and for the same reason: an open file.  Detaching
				// anyway would pull the drive queue element out from under a
				// live VCB.
				out->outcome = NS_VOL_BUSY;
				return;
			}
			if (err != noErr) {
				out->outcome = NS_VOL_UNMOUNT_FAILED;
				return;
			}
			out->was_mounted = true;
		}
	}
	bool live_vcb = false;
	if (!DiskDetachHostVolume(path, &live_vcb)) {
		out->outcome = live_vcb ? NS_VOL_BUSY : NS_VOL_NOT_ATTACHED;
		return;
	}
	out->outcome = NS_VOL_OK;
	if (companion) {
		ns_os93_media.retire(state.path);
		ns_os93_eject_setup_cd(generation, boot_generation);
	}
}

static void ns_vol_execute_window_open(const char *path, NsVolumeResult *out)
{
	DiskVolumeState state;
	if (!DiskVolumeStateForPath(path, &state)) {
		out->outcome = NS_VOL_NOT_ATTACHED;
		return;
	}
	ns_vol_result_from_state(state, out);
	if (state.host_window) {
		out->outcome = NS_VOL_ALREADY;
		return;
	}
	if (state.drive == 0) {
		// Attached but never added to the drive queue, so the guest cannot be
		// holding it: there is nothing to unmount and the host may write.
		out->outcome = NS_VOL_OK;
		return;
	}

	const int16 vrefnum = ns_vol_vrefnum_for_drive(state.drive, out->volume_name,
	                                               sizeof(out->volume_name));
	if (vrefnum == 0) {
		// No VCB names this drive - the guest does not have it mounted, so a
		// host write cannot make its cache stale.  Grant the window, and record
		// that no unmount was needed rather than inventing a mount.
		DiskSetHostWriteWindow(state.drive, true);
		out->was_mounted = false;
		out->outcome = NS_VOL_OK;
		return;
	}

	const int16 err = ns_vol_unmount(vrefnum);
	out->os_err = err;
	if (err == ns_vol_fBsyErr) {
		// B1.  The host write is refused, and this is a normal, expected state -
		// the Finder's own Desktop Manager writes to the volume constantly, so
		// it fires at moments no user controls.  Nothing is forced here.
		out->outcome = NS_VOL_BUSY;
		fprintf(stderr, "[DISK-VOL] window REFUSED on drive=%d '%s': PBUnmountVol err=-47 "
		        "(fBsyErr) - a file is open on the volume. The host write is refused; "
		        "forcing the unmount is the measured corruption path.\n",
		        (int)state.drive, out->volume_name);
		return;
	}
	if (err != noErr) {
		out->outcome = NS_VOL_UNMOUNT_FAILED;
		return;
	}
	out->was_mounted = true;
	DiskSetHostWriteWindow(state.drive, true);
	out->outcome = NS_VOL_OK;
}

static void ns_vol_execute_window_close(const char *path, NsVolumeResult *out)
{
	DiskVolumeState state;
	if (!DiskVolumeStateForPath(path, &state)) {
		out->outcome = NS_VOL_NOT_ATTACHED;
		return;
	}
	ns_vol_result_from_state(state, out);
	if (!state.host_window) {
		out->outcome = NS_VOL_WINDOW_NOT_OPEN;
		return;
	}
	if (!DiskSetHostWriteWindow(state.drive, false)) {
		out->outcome = NS_VOL_BUSY;
		if (DiskVolumeStateForPath(path, &state))
			ns_vol_result_from_state(state, out);
		return;
	}
	if (state.drive != 0)
		DiskRepresentDrive(state.drive);
	if (state.drive != 0) {
		const int16 mount_err = ns_vol_mount_drive(state.drive);
		if (ns_vol_pending_mount == 0)
			fprintf(stderr, "[DISK-VOL] PBMountVol drive=%d result=%d after window close\n",
			        (int)state.drive, (int)mount_err);
	}
	// Re-presenting RE-READS; it never repairs (B4).  A successful re-present is
	// not evidence the volume is healthy, and nothing here claims it is.
	if (DiskVolumeStateForPath(path, &state))
		ns_vol_result_from_state(state, out);
	out->outcome = NS_VOL_OK;
}

// --- mailbox ---------------------------------------------------------------

static void ns_vol_request(uint64 request_id, NsVolumeRequestKind kind, const char *path, bool read_only,
                           unsigned timeout_ms, NsVolumeResult *out)
{
	memset(out, 0, sizeof(*out));
	out->outcome = NS_VOL_TIMEOUT;
	out->request_id = request_id;
	out->mailbox_slot = -1;
	out->loss_boundary = "not-serviced";
	// Public callers promise a positive transport identity.  Keep that invariant
	// here too so a future non-RPC caller cannot publish an uncorrelatable request
	// or turn a signed wire error into disk work through integer widening.
	if (request_id == 0)
		return;

	pthread_mutex_lock(&ns_vol_mutex);
	int slot = -1;
	for (int i = 0; i < NS_VOL_SLOTS; i++)
		if (!ns_vol_slots[i].in_use) { slot = i; break; }
	if (slot < 0) {
		pthread_mutex_unlock(&ns_vol_mutex);
		out->outcome = NS_VOL_QUEUE_FULL;
		return;
	}
	NsVolumeRequest &req = ns_vol_slots[slot];
	memset(&req, 0, sizeof(req));
	req.in_use = true;
	req.ready = true;
	req.request_id = request_id;
	req.enqueue_idle = ns_vol_idle_generation;
	req.kind = kind;
	req.boot_generation = kind == NS_VOL_REQ_DETACH ? ns_os93_desktop_generation() : 0;
	req.read_only = read_only;
	snprintf(req.path, sizeof(req.path), "%s", path ? path : "");
	out->enqueue_idle = req.enqueue_idle;
	out->mailbox_slot = (int16)slot;
	ns_vol_lifecycle(req, slot, "enqueued");

	struct timespec deadline;
	clock_gettime(CLOCK_REALTIME, &deadline);
	deadline.tv_sec += (time_t)(timeout_ms / 1000);
	deadline.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
	if (deadline.tv_nsec >= 1000000000L) {
		deadline.tv_sec++;
		deadline.tv_nsec -= 1000000000L;
	}
	while (!req.done) {
		if (pthread_cond_timedwait(&ns_vol_cond, &ns_vol_mutex, &deadline) != 0)
			break;
	}
	if (req.done) {
		*out = req.result;
		req.in_use = false;
		out->mailbox_cleaned = true;
		ns_vol_lifecycle(req, slot, "caller-cleanup");
	} else {
		out->request_id = req.request_id;
		out->enqueue_idle = req.enqueue_idle;
		out->dequeue_idle = req.dequeue_idle;
		out->mailbox_slot = (int16)slot;
		// A request the seam has not taken can be cancelled exactly: suppressing
		// that one ready bit prevents a timed-out disk operation from running late.
		// Once ownership transferred, leave the slot claimed until completion so
		// late execution cannot write into a reused request.
		if (req.ready) {
			req.ready = false;
			req.in_use = false;
			out->mailbox_cleaned = true;
			out->loss_boundary = "not-serviced";
			ns_vol_lifecycle(req, slot, "cancelled-before-service");
		} else {
			req.abandoned = true;
			out->loss_boundary = "serviced-without-framed-reply";
			ns_vol_lifecycle(req, slot, "caller-abandoned-owned");
		}
		out->outcome = NS_VOL_TIMEOUT;
		fprintf(stderr, "[DISK-VOL] request kind=%d path='%s' TIMED OUT after %ums "
		        "boundary=%s - this is an RPC lifecycle result, NOT a verdict about "
		        "the volume.\n", (int)kind, req.path, timeout_ms, out->loss_boundary);
	}
	pthread_mutex_unlock(&ns_vol_mutex);
}

void NsVolumeRequestAttach(uint64 request_id, const char *path, bool read_only, unsigned timeout_ms,
                           NsVolumeResult *out)
{
	ns_vol_request(request_id, NS_VOL_REQ_ATTACH, path, read_only, timeout_ms, out);
}

void NsVolumeRequestDetach(uint64 request_id, const char *path, unsigned timeout_ms, NsVolumeResult *out)
{
	ns_vol_request(request_id, NS_VOL_REQ_DETACH, path, false, timeout_ms, out);
}

void NsVolumeRequestWindowOpen(uint64 request_id, const char *path, unsigned timeout_ms, NsVolumeResult *out)
{
	ns_vol_request(request_id, NS_VOL_REQ_WINDOW_OPEN, path, false, timeout_ms, out);
}

void NsVolumeRequestWindowClose(uint64 request_id, const char *path, unsigned timeout_ms, NsVolumeResult *out)
{
	ns_vol_request(request_id, NS_VOL_REQ_WINDOW_CLOSE, path, false, timeout_ms, out);
}

static void ns_vol_complete(int slot, const NsVolumeResult &result)
{
	pthread_mutex_lock(&ns_vol_mutex);
	ns_vol_slots[slot].result = result;
	ns_vol_slots[slot].done = true;
	ns_vol_slots[slot].result.mailbox_completed = true;
	ns_vol_lifecycle(ns_vol_slots[slot], slot, "completed");
	if (ns_vol_slots[slot].abandoned) {
		ns_vol_slots[slot].in_use = false;	// its caller gave up; free it here
		ns_vol_slots[slot].result.mailbox_cleaned = true;
		ns_vol_lifecycle(ns_vol_slots[slot], slot, "late-cleanup");
	}
	pthread_cond_broadcast(&ns_vol_cond);
	pthread_mutex_unlock(&ns_vol_mutex);
}

void ns_disk_volume_service_tick(M68kRegisters *r)
{
	// Set before attach/driver registration, which can itself reenter idle.
	if (ns_vol_servicing || ns_vol_mount_slot >= 0) return;
#if EMULATED_PPC
	// A nested Execute68k can reach idle without being our own reentry. Leave
	// requests queued until an authentic depth-1 idle can own the continuation.
	if (ns_vol_mount_continuation_available() && ns_m18_cpu_execute_depth() != 1)
		return;
#endif
	ns_vol_servicing = true;
	struct Guard { ~Guard() { ns_vol_servicing = false; } } guard;
	ns_os93_report_system_drive();
	for (;;) {
		// Take one request out under the lock, then run it WITHOUT holding it:
		// the guest traps below can take arbitrarily long, and an RPC thread
		// must not be blocked behind them by the mailbox lock as well.
		pthread_mutex_lock(&ns_vol_mutex);
		int slot = -1;
		for (int i = 0; i < NS_VOL_SLOTS; i++)
			if (ns_vol_slots[i].in_use && ns_vol_slots[i].ready
			    && !ns_vol_slots[i].done) { slot = i; break; }
		if (slot < 0) {
			pthread_mutex_unlock(&ns_vol_mutex);
			return;
		}
		ns_vol_slots[slot].ready = false;
		// Advance at ownership, under the same lock that published enqueue_idle.
		// Advancing once at tick entry left a race where a request enqueued while
		// this idle turn was scanning recorded the same generation at dequeue;
		// that made a real idle-seam service look like missing liveness.
		ns_vol_slots[slot].dequeue_idle = ++ns_vol_idle_generation;
		ns_vol_lifecycle(ns_vol_slots[slot], slot, "idle-owned");
		const NsVolumeRequestKind kind = ns_vol_slots[slot].kind;
		const uint32 boot_generation = ns_vol_slots[slot].boot_generation;
		const bool read_only = ns_vol_slots[slot].read_only;
		char path[1024];
		snprintf(path, sizeof(path), "%s", ns_vol_slots[slot].path);
		pthread_mutex_unlock(&ns_vol_mutex);

		NsVolumeResult result;
		memset(&result, 0, sizeof(result));
		result.outcome = NS_VOL_TIMEOUT;
		result.request_id = ns_vol_slots[slot].request_id;
		result.enqueue_idle = ns_vol_slots[slot].enqueue_idle;
		result.dequeue_idle = ns_vol_slots[slot].dequeue_idle;
		result.mailbox_slot = (int16)slot;
		result.loss_boundary = "none";
		const uint64 t0 = ns_vol_now_ns();
		ns_vol_pending_mount = 0;
		ns_vol_eject_generation = 0;
		const int owner_status = ns_shared_disk_owner_status(g_shared_owner_sysv);
		if (owner_status != NS_SHARED_OWNER_OFF && owner_status != NS_SHARED_OWNER_VERIFIED) {
			result.outcome = NS_VOL_NOT_INSTALLED;
		} else switch (kind) {
			case NS_VOL_REQ_ATTACH:       ns_vol_execute_attach(path, read_only, &result); break;
			case NS_VOL_REQ_DETACH:       ns_vol_execute_detach(path, boot_generation, &result); break;
			case NS_VOL_REQ_WINDOW_OPEN:  ns_vol_execute_window_open(path, &result); break;
			case NS_VOL_REQ_WINDOW_CLOSE: ns_vol_execute_window_close(path, &result); break;
		}
		if (ns_vol_pending_mount != 0) {
			ns_vol_mount_slot = slot;
			ns_vol_mount_saved = *r;
			ns_vol_mount_result = result;
			ns_vol_mount_started = t0;
			ns_vol_mount_phase = kVolumeMountFill;
			r->d[3] = (uint32)(result.request_id >> 32);
			r->d[4] = (uint32)result.request_id;
			r->d[5] = ns_vol_boot_generation;
			r->pc = ROMBase + kVolumeMountStubOffset;
			fprintf(stderr, "[DISK-VOL] mount staged request=%llu generation=%u drive=%d continuation=%08x depth=1\n",
			        (unsigned long long)result.request_id, ns_vol_boot_generation,
			        (int)ns_vol_pending_mount, ns_vol_mount_saved.pc);
			return;
		}
		const uint64 t1 = ns_vol_now_ns();
		result.elapsed_ms = (uint32)((t1 > t0 ? t1 - t0 : 0) / 1000000ULL);

		fprintf(stderr, "[DISK-VOL] kind=%d path='%s' outcome=%s drive=%d os_err=%d "
		        "was_mounted=%d blocks=%u name='%s' elapsed_ms=%u\n",
		        (int)kind, path, NsVolumeOutcomeName(result.outcome), (int)result.drive,
		        (int)result.os_err, (int)result.was_mounted, (unsigned)result.num_blocks,
		        result.volume_name, (unsigned)result.elapsed_ms);
		fflush(stderr);

		ns_vol_complete(slot, result);
	}
}


// ============================================================================
// #1012 gate instrument - ask the GUEST what it can see on one of our volumes
// ============================================================================
//
// DEFAULT OFF (NS_M18_DISK_VOLUME_PROBE_DIR unset). This is a measurement
// surface for the e2e gate, not a product path, and it is deliberately narrow:
// it can inspect a volume root and measure file/fork operations with at most
// two retained references. It accepts no guest addresses or injected FS state.
//
// WHY IT HAS TO EXIST. Two of the acceptance criteria are statements about the
// GUEST's view and cannot be measured from the host:
//   - "the guest sees the host's write" - a host-side read of the image proves
//     the bytes landed, not that Mac OS's File Manager can reach them. The
//     coherence spike measured a guest listing that never showed the host's file
//     and a read that returned a DIFFERENT file's bytes with err=0.
//   - B1 needs a file genuinely open inside Mac OS. `hold` is the only way to
//     arrange that on demand; without it the busy path can only be waited for.
//
// The volume is addressed by DRIVE NUMBER, resolved through the same
// ns_vol_vrefnum_for_drive() enumeration the product path uses, so the probe
// cannot answer for the boot volume the way an ioVolIndex = -1 call would.
//
// Safe at this seam for the same reason the ExtFS probe above is: this driver's
// backend is a host pread/pwrite inside DiskPrime(), so no interrupt has to be
// delivered for a File Manager call on it to complete.
//
// Protocol: the host writes "<seq> <verb> [args]" to <dir>/cmd via rename; the
// reply "<seq> <verb> <body>" is published to <dir>/ack the same way, and echoed
// to stderr as [DISK-PROBE]. Every verb answers CANNOT-MEASURE with a reason
// rather than a zero it did not measure.

enum { ns_probe_ioFDirIndex = 28, ns_probe_ioDirID = 48, ns_probe_ioFlLgLen = 54,
       ns_probe_SIZEOF_HFileParam = 80 };

static char ns_probe_dir[512];
static bool ns_probe_armed = false;
static bool ns_probe_read_env = false;
static long ns_probe_last_seq = -1;
// Both oracle forks and legacy hold share these two slots. A reset discards
// refs without a trap; an old numeric ref must never close a new boot's FCB.
struct NsProbeHeldFork {
    int16 ref = 0, drive = 0, vref = 0;
    uint32 generation = 0;
    bool close_failed = false;
    char path[32] = {}, volume[32] = {};
};
static NsProbeHeldFork ns_probe_held[2];
static bool ns_probe_servicing = false;
static bool ns_probe_uncertain_ref = false;

static void ns_probe_pstr(uint32 addr, const char *name)
{
	size_t len = strlen(name);
	if (len > 31)
		len = 31;
	WriteMacInt8(addr, (uint8)len);
	for (size_t i = 0; i < len; i++)
		WriteMacInt8(addr + 1 + i, (uint8)name[i]);
}

static void ns_probe_zero_pb(uint32 pb, unsigned size)
{
	for (unsigned i = 0; i < size; i += 2)
		WriteMacInt16(pb + i, 0);
}

// Diagnostic commands share this reset token; definitions follow stat below.
static bool ns_probe_epoch(uint32 generation, char *out, unsigned size);
static bool ns_probe_completed(int16 result, bool mutating, char *out, unsigned size);

// list <drive>: indexed enumeration of the volume root, through the guest's own
// File Manager. This is what answers "does Mac OS see the host's file?".
static void ns_probe_list(int drive, char *out, unsigned out_size)
{
    const uint32 generation = ns_vol_boot_generation;
    if (!ns_probe_epoch(generation, out, out_size)) return;

	char volume_name[32];
	const int16 vrefnum = ns_vol_vrefnum_for_drive((int16)drive, volume_name,
	                                               sizeof(volume_name), generation);
    if (!ns_probe_epoch(generation, out, out_size)) return;
	if (vrefnum == 0) {
		snprintf(out, out_size, "CANNOT-MEASURE volume-resolution-unavailable-drive-%d", drive);
		return;
	}
	SheepVar pb_var(ns_probe_SIZEOF_HFileParam);
	SheepVar name_var(64);
	const uint32 pb = pb_var.addr();
	M68kRegisters r;
	// `names=` is emitted LAST and holds the rest of the line, because HFS file
	// names contain spaces ('Desktop DB'). A key=value field in the middle of
	// the line would be truncated at the first space by any reader that
	// tokenises on whitespace - which is exactly how a listing that DID contain
	// the host's file first read as one that did not.
	char names[320];
	unsigned used = 0;
	names[0] = 0;
	int found = 0;
	for (int index = 1; index <= 64 && used + 40 < sizeof(names); index++) {
		ns_probe_zero_pb(pb, ns_probe_SIZEOF_HFileParam);
		WriteMacInt32(pb + ioNamePtr, name_var.addr());
		WriteMacInt16(pb + ioVRefNum, (uint16)vrefnum);
		WriteMacInt32(pb + ns_probe_ioDirID, 2);		// volume root
		WriteMacInt16(pb + ns_probe_ioFDirIndex, (uint16)index);
		r.a[0] = pb;
		WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
		Execute68kTrap(0xa20c, &r);		// PBHGetFInfo()
		if (!ns_probe_epoch(generation, out, out_size)) return;
        const int16 info_err = (int16)ReadMacInt16(pb + ioResult);
        if (!ns_probe_completed(info_err, false, out, out_size)) return;
		if (info_err != noErr)
			break;
		unsigned len = ReadMacInt8(name_var.addr());
		if (len > 31) len = 31;
		char nm[32];
		unsigned i;
		for (i = 0; i < len; i++)
			nm[i] = (char)ReadMacInt8(name_var.addr() + 1 + i);
		nm[i] = 0;
		used += (unsigned)snprintf(names + used, sizeof(names) - used, "%s%s",
		                           found ? "," : "", nm);
		found++;
	}
	snprintf(out, out_size, "vrefnum=%d volume='%s' count=%d names=%s",
	         (int)vrefnum, volume_name, found, names);
}

// stat <drive> <name>: does the guest see this root-level file, and how big?
static void ns_probe_stat(int drive, const char *name, char *out, unsigned out_size)
{
    const uint32 generation = ns_vol_boot_generation;
    if (!ns_probe_epoch(generation, out, out_size)) return;

	char volume_name[32];
	const int16 vrefnum = ns_vol_vrefnum_for_drive((int16)drive, volume_name,
	                                               sizeof(volume_name), generation);
    if (!ns_probe_epoch(generation, out, out_size)) return;
	if (vrefnum == 0) {
		snprintf(out, out_size, "CANNOT-MEASURE volume-resolution-unavailable-drive-%d", drive);
		return;
	}
	SheepVar pb_var(ns_probe_SIZEOF_HFileParam);
	SheepVar name_var(64);
	const uint32 pb = pb_var.addr();
	ns_probe_pstr(name_var.addr(), name);
	ns_probe_zero_pb(pb, ns_probe_SIZEOF_HFileParam);
	WriteMacInt32(pb + ioNamePtr, name_var.addr());
	WriteMacInt16(pb + ioVRefNum, (uint16)vrefnum);
	WriteMacInt32(pb + ns_probe_ioDirID, 2);
	WriteMacInt16(pb + ns_probe_ioFDirIndex, 0);
	M68kRegisters r;
	r.a[0] = pb;
	WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
	Execute68kTrap(0xa20c, &r);		// PBHGetFInfo()
    if (!ns_probe_epoch(generation, out, out_size)) return;
    const int16 info_err = (int16)ReadMacInt16(pb + ioResult);
    if (!ns_probe_completed(info_err, false, out, out_size)) return;
	snprintf(out, out_size, "err=%d lglen=%u volume='%s'",
	         (int)info_err,
	         (unsigned)ReadMacInt32(pb + ns_probe_ioFlLgLen), volume_name);
}

// New oracle verbs accept only representable root-leaf/full-path tokens. The
// existing channel has no quoting, so spaces require a leaf plus explicit vRef.
static bool ns_probe_name_ok(int drive, const char *name)
{
    const size_t n = strlen(name);
    if (drive <= 0 || drive > 32767 || !n || n > 31) return false;
    for (size_t i = 0; i < n; ++i)
        if ((unsigned char)name[i] <= 32 || (unsigned char)name[i] > 126) return false;
    return true;
}
// A root leaf is sufficient with the resolved vRef. If an absolute spelling is
// supplied, it must name that same volume, never override the drive binding.
static bool ns_probe_root_name(const char *name, const char *volume)
{
    const char *leaf = name;
    const char *colon = strchr(name, ':');
    if (colon) {
        if ((size_t)(colon - name) != strlen(volume) || strncmp(name, volume, colon - name) ||
            !colon[1] || strchr(colon + 1, ':')) return false;
        leaf = colon + 1;
    }
    return strcmp(leaf, ".") && strcmp(leaf, "..") && !strchr(leaf, '/') && !strchr(leaf, '\\');
}
static bool ns_probe_epoch(uint32 generation, char *out, unsigned size)
{
    if (generation && generation == ns_vol_boot_generation) return true;
    snprintf(out, size, "CANNOT-MEASURE generation-changed expected=%u current=%u",
             (unsigned)generation, (unsigned)ns_vol_boot_generation);
    return false;
}
static bool ns_probe_completed(int16 result, bool mutating, char *out, unsigned size)
{
    if (result != ns_probe_pending_result) return true;
    if (mutating) ns_probe_uncertain_ref = true;
    snprintf(out, size, "CANNOT-MEASURE unreturned-trap-result pending=%d", (int)result);
    return false;
}
static bool ns_probe_slots_current(uint32 generation, char *out, unsigned size)
{
    if (ns_probe_uncertain_ref) {
        snprintf(out, size, "CANNOT-MEASURE uncertain-probe-ref-until-reset"); return false;
    }
    for (const auto &held : ns_probe_held) {
        if (held.ref && held.generation != generation) {
            ns_probe_held[0] = {}; ns_probe_held[1] = {};
            snprintf(out, size, "CANNOT-MEASURE stale-held-refs-discarded");
            return false;
        }
        if (held.close_failed) {
            snprintf(out, size, "CANNOT-MEASURE prior-close-failed-ref-%d", (int)held.ref);
            return false;
        }
    }
    return true;
}

// create/delete <drive> <name>: actual HFS File Manager operations, no fallback
// volume, synthetic lookup result, supplied guest pointer, or implicit open.
static void ns_probe_file_op(int drive, const char *name, bool create, char *out, unsigned size)
{
    const uint32 generation = ns_vol_boot_generation;
    if (!ns_probe_name_ok(drive, name)) {
        snprintf(out, size, "CANNOT-MEASURE invalid-target"); return;
    }
    if (!ns_probe_epoch(generation, out, size) || !ns_probe_slots_current(generation, out, size)) return;
    char volume[32];
    const int16 vref = ns_vol_vrefnum_for_drive((int16)drive, volume, sizeof(volume), generation);
    if (!ns_probe_epoch(generation, out, size)) return;
    if (!vref) { snprintf(out, size, "CANNOT-MEASURE volume-resolution-unavailable-drive-%d", drive); return; }
    if (!ns_probe_root_name(name, volume)) { snprintf(out, size, "CANNOT-MEASURE root-name-volume-mismatch"); return; }
    SheepVar pb_var(ns_probe_SIZEOF_HFileParam), name_var(64);
    const uint32 pb = pb_var.addr();
    ns_probe_pstr(name_var.addr(), name);
    ns_probe_zero_pb(pb, ns_probe_SIZEOF_HFileParam);
    WriteMacInt32(pb + ioNamePtr, name_var.addr());
    WriteMacInt16(pb + ioVRefNum, (uint16)vref);
    WriteMacInt32(pb + ns_probe_ioDirID, 2);
    M68kRegisters r = {};
    r.a[0] = pb;
    WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
    Execute68kTrap(create ? 0xa208 : 0xa209, &r); // PBHCreate / PBHDelete
    if (!ns_probe_epoch(generation, out, size)) return;
    const int16 result = (int16)ReadMacInt16(pb + ioResult);
    if (!ns_probe_completed(result, true, out, size)) return;
    snprintf(out, size, "%s_err=%d vrefnum=%d generation=%u volume='%s'",
             create ? "create" : "delete", (int)result, (int)vref, (unsigned)generation, volume);
}

// holdfork opens an existing file only. Legacy hold retains create+DF-open and
// its reply shape, but shares the DF slot so no third owned FCB can be retained.
static void ns_probe_hold_fork(int drive, const char *name, int fork, bool legacy,
                               char *out, unsigned size)
{
    const uint32 generation = ns_vol_boot_generation;
    if (fork < 0 || fork > 1 || !ns_probe_name_ok(drive, name)) {
        snprintf(out, size, "CANNOT-MEASURE invalid-target-or-fork"); return;
    }
    if (!ns_probe_epoch(generation, out, size) || !ns_probe_slots_current(generation, out, size)) return;
    if (ns_probe_held[fork].ref) {
        snprintf(out, size, "CANNOT-MEASURE already-holding-fileref-%d", (int)ns_probe_held[fork].ref); return;
    }
    char volume[32];
    const int16 vref = ns_vol_vrefnum_for_drive((int16)drive, volume, sizeof(volume), generation);
    if (!ns_probe_epoch(generation, out, size)) return;
    if (!vref) { snprintf(out, size, "CANNOT-MEASURE volume-resolution-unavailable-drive-%d", drive); return; }
    if (!ns_probe_root_name(name, volume)) { snprintf(out, size, "CANNOT-MEASURE root-name-volume-mismatch"); return; }
    const auto &other = ns_probe_held[1 - fork];
    if (other.ref && (other.drive != drive || other.vref != vref || strcmp(other.path, name))) {
        snprintf(out, size, "CANNOT-MEASURE held-forks-target-differs"); return;
    }
    SheepVar pb_var(ns_probe_SIZEOF_HFileParam), name_var(64);
    const uint32 pb = pb_var.addr();
    ns_probe_pstr(name_var.addr(), name);
    M68kRegisters r = {};
    int16 create_err = noErr;
    if (legacy) {
        ns_probe_zero_pb(pb, ns_probe_SIZEOF_HFileParam);
        WriteMacInt32(pb + ioNamePtr, name_var.addr());
        WriteMacInt16(pb + ioVRefNum, (uint16)vref);
        r.a[0] = pb;
        WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
        Execute68kTrap(0xa008, &r); // legacy PBCreate, including dupFNErr behavior
        if (!ns_probe_epoch(generation, out, size)) return;
        create_err = (int16)ReadMacInt16(pb + ioResult);
        if (!ns_probe_completed(create_err, true, out, size)) return;
    }
    ns_probe_zero_pb(pb, ns_probe_SIZEOF_HFileParam);
    WriteMacInt32(pb + ioNamePtr, name_var.addr());
    WriteMacInt16(pb + ioVRefNum, (uint16)vref);
    WriteMacInt32(pb + ns_probe_ioDirID, 2);
    WriteMacInt8(pb + ioPermssn, 3); // fsRdWrPerm, no fabricated fork contents
    r.a[0] = pb;
    WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
    Execute68kTrap(legacy ? 0xa000 : fork ? 0xa20a : 0xa200, &r);
    if (!ns_probe_epoch(generation, out, size)) return;
    const int16 open_err = (int16)ReadMacInt16(pb + ioResult);
    if (!ns_probe_completed(open_err, true, out, size)) return;
    if (open_err == noErr) {
        const int16 ref = (int16)ReadMacInt16(pb + ioRefNum);
        if (ref <= 0) {
            ns_probe_uncertain_ref = true;
            snprintf(out, size, "CANNOT-MEASURE nonpositive-success-refnum open_err=0 fileref=%d", (int)ref); return;
        }
        if (ref == ns_probe_held[1 - fork].ref) {
            ns_probe_uncertain_ref = true;
            snprintf(out, size, "CANNOT-MEASURE duplicate-success-refnum open_err=0 fileref=%d", (int)ref); return;
        }
        auto &held = ns_probe_held[fork];
        held.ref = ref; held.drive = (int16)drive; held.vref = vref; held.generation = generation;
        snprintf(held.path, sizeof(held.path), "%s", name);
        snprintf(held.volume, sizeof(held.volume), "%s", volume);
    }
    if (legacy)
        snprintf(out, size, "create_err=%d open_err=%d fileref=%d volume='%s'",
                 (int)create_err, (int)open_err, (int)ns_probe_held[0].ref, volume);
    else if (open_err != noErr)
        snprintf(out, size, "open_err=%d fileref=NA fork=%s vrefnum=%d generation=%u volume='%s'",
                 (int)open_err, fork ? "rf" : "df", (int)vref, (unsigned)generation, volume);
    else
        snprintf(out, size, "open_err=%d fileref=%d fork=%s vrefnum=%d generation=%u volume='%s'",
                 (int)open_err, (int)ns_probe_held[fork].ref, fork ? "rf" : "df", (int)vref, (unsigned)generation, volume);
}
static void ns_probe_hold(int drive, const char *name, char *out, unsigned size)
{
    ns_probe_hold_fork(drive, name, 0, true, out, size);
}

// write <drive> <name> <payload>: create/open/write/close a tiny ASCII file through
// the guest File Manager. This is measurement-only: `hold` proves an open-file B1
// refusal, but deliberately leaves no completed I/O transaction and cannot prove
// that ExtFS still routes guest writes correctly after a runtime volume cycle.
static void ns_probe_write(int drive, const char *name, const char *payload,
	                       char *out, unsigned out_size)
{
    const uint32 generation = ns_vol_boot_generation;
    if (!ns_probe_epoch(generation, out, out_size) || !ns_probe_slots_current(generation, out, out_size)) return;
    if (ns_probe_held[0].ref && ns_probe_held[1].ref) {
        snprintf(out, out_size, "CANNOT-MEASURE held-ref-capacity"); return;
    }

	char volume_name[32];
	const int16 vrefnum = ns_vol_vrefnum_for_drive((int16)drive, volume_name,
	                                               sizeof(volume_name), generation);
	const size_t payload_len = strlen(payload);
    if (!ns_probe_epoch(generation, out, out_size)) return;
	if (vrefnum == 0 || payload_len == 0 || payload_len > 63) {
		snprintf(out, out_size, "CANNOT-MEASURE invalid-write-target-or-payload");
		return;
	}
	SheepArray<SIZEOF_IOParam> pb_var;
	SheepVar name_var(64);
	SheepString payload_var(payload);
	const uint32 pb = pb_var.addr();
	ns_probe_pstr(name_var.addr(), name);
	M68kRegisters r;

	ns_probe_zero_pb(pb, SIZEOF_IOParam);
	WriteMacInt32(pb + ioNamePtr, name_var.addr());
	WriteMacInt16(pb + ioVRefNum, (uint16)vrefnum);
	WriteMacInt8(pb + ioVersNum, 0);
	r.a[0] = pb;
	WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
	Execute68kTrap(0xa008, &r); // PBCreate(); fresh roots normally return noErr.
    if (!ns_probe_epoch(generation, out, out_size)) return;
	const int16 create_err = (int16)ReadMacInt16(pb + ioResult);
	if (!ns_probe_completed(create_err, true, out, out_size)) return;
	if (create_err != noErr && create_err != dupFNErr) {
		snprintf(out, out_size, "create_err=%d open_err=NA write_err=NA close_err=NA wrote=0",
		         (int)create_err);
		return;
	}

	ns_probe_zero_pb(pb, SIZEOF_IOParam);
	WriteMacInt32(pb + ioNamePtr, name_var.addr());
	WriteMacInt16(pb + ioVRefNum, (uint16)vrefnum);
	WriteMacInt8(pb + ioPermssn, 3); // fsRdWrPerm
	r.a[0] = pb;
	WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
	Execute68kTrap(0xa000, &r); // PBOpen()
    if (!ns_probe_epoch(generation, out, out_size)) return;
	const int16 open_err = (int16)ReadMacInt16(pb + ioResult);
	if (!ns_probe_completed(open_err, true, out, out_size)) return;
	if (open_err != noErr) {
		snprintf(out, out_size, "create_err=%d open_err=%d write_err=NA close_err=NA wrote=0",
		         (int)create_err, (int)open_err);
		return;
	}
	const int16 file_ref = (int16)ReadMacInt16(pb + ioRefNum);
    if (file_ref <= 0) {
        ns_probe_uncertain_ref = true;
        snprintf(out, out_size, "CANNOT-MEASURE nonpositive-success-refnum open_err=0 fileref=%d", (int)file_ref); return;
    }

    // A malformed Open result must not transfer ownership of a retained hold
    // to this transient write or cause its eventual Close to consume that ref.
    if (file_ref == ns_probe_held[0].ref || file_ref == ns_probe_held[1].ref) {
        ns_probe_uncertain_ref = true;
        snprintf(out, out_size, "CANNOT-MEASURE duplicate-success-refnum create_err=%d open_err=0 fileref=%d",
                 (int)create_err, (int)file_ref);
        return;
    }

	ns_probe_zero_pb(pb, SIZEOF_IOParam);
	WriteMacInt16(pb + ioRefNum, (uint16)file_ref);
	WriteMacInt32(pb + ioBuffer, payload_var.addr());
	WriteMacInt32(pb + ioReqCount, (uint32)payload_len);
	WriteMacInt16(pb + ioPosMode, 1); // fsFromStart
	WriteMacInt32(pb + ioPosOffset, 0);
	r.a[0] = pb;
	WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
	Execute68kTrap(0xa003, &r); // PBWrite()
    if (!ns_probe_epoch(generation, out, out_size)) return;
	const int16 write_err = (int16)ReadMacInt16(pb + ioResult);
	if (!ns_probe_completed(write_err, true, out, out_size)) return;
	const uint32 written = ReadMacInt32(pb + ioActCount);

	ns_probe_zero_pb(pb, SIZEOF_IOParam);
	WriteMacInt16(pb + ioRefNum, (uint16)file_ref);
	r.a[0] = pb;
	WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
	Execute68kTrap(0xa001, &r); // PBClose()
    if (!ns_probe_epoch(generation, out, out_size)) return;
	const int16 close_err = (int16)ReadMacInt16(pb + ioResult);
	if (!ns_probe_completed(close_err, true, out, out_size)) return;
    if (close_err != noErr) ns_probe_uncertain_ref = true;
	snprintf(out, out_size, "create_err=%d open_err=%d write_err=%d close_err=%d wrote=%u "
	         "expected=%u volume='%s'", (int)create_err, (int)open_err, (int)write_err,
	         (int)close_err, (unsigned)written, (unsigned)payload_len, volume_name);
}

static void ns_probe_release_fork(int fork, bool legacy, char *out, unsigned size)
{
    const uint32 generation = ns_vol_boot_generation;
    if (fork < 0 || fork > 1) { snprintf(out, size, "CANNOT-MEASURE invalid-fork"); return; }
    if (!ns_probe_epoch(generation, out, size) || !ns_probe_slots_current(generation, out, size)) return;
    const NsProbeHeldFork held = ns_probe_held[fork];
    if (!held.ref) { snprintf(out, size, "CANNOT-MEASURE no-held-file"); return; }
    SheepArray<SIZEOF_IOParam> pb_var;
    const uint32 pb = pb_var.addr();
    ns_probe_zero_pb(pb, SIZEOF_IOParam);
    WriteMacInt16(pb + ioRefNum, (uint16)held.ref);
    M68kRegisters r = {};
    r.a[0] = pb;
    WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);
    Execute68kTrap(0xa001, &r); // only this slot's current-epoch owned ref
    if (!ns_probe_epoch(generation, out, size)) return;
    const int16 result = (int16)ReadMacInt16(pb + ioResult);
    if (!ns_probe_completed(result, true, out, size)) return;
    if (legacy)
        snprintf(out, size, "close_err=%d fileref=%d", (int)result, (int)held.ref);
    else
        snprintf(out, size, "close_err=%d fileref=%d fork=%s vrefnum=%d generation=%u volume='%s'",
                 (int)result, (int)held.ref, fork ? "rf" : "df", (int)held.vref, (unsigned)generation, held.volume);
    // A failed close can leave ownership ambiguous. Do not retry its numeric
    // ref or reuse either slot until reset; the coordinator must abandon the run.
    if (result == noErr) ns_probe_held[fork] = {};
    else ns_probe_held[fork].close_failed = true;
}
static void ns_probe_release(char *out, unsigned size)
{
    ns_probe_release_fork(0, true, out, size);
}

static void ns_probe_publish(const char *body)
{
	char tmp[640], final_path[640];
	snprintf(tmp, sizeof(tmp), "%s/ack.tmp", ns_probe_dir);
	snprintf(final_path, sizeof(final_path), "%s/ack", ns_probe_dir);
	FILE *f = fopen(tmp, "w");
	if (f == NULL) {
		fprintf(stderr, "[DISK-PROBE] CANNOT PUBLISH ack (fopen '%s' failed)\n", tmp);
		return;
	}
	fprintf(f, "%s\n", body);
	fclose(f);
	rename(tmp, final_path);
}

void ns_disk_volume_probe_tick(void)
{
	if (!ns_probe_read_env) {
		ns_probe_read_env = true;
		const char *d = getenv("NS_M18_DISK_VOLUME_PROBE_DIR");
		if (d != NULL && d[0] != 0) {
			snprintf(ns_probe_dir, sizeof(ns_probe_dir), "%s", d);
			ns_probe_armed = true;
			fprintf(stderr, "[DISK-PROBE] guest volume probe armed, channel dir '%s' "
			        "(gate instrument, #1012)\n", ns_probe_dir);
		}
	}
	if (!ns_probe_armed || ns_probe_servicing)
		return;
    // Keep ownership even across nested Reset; only this outer destructor may
    // release it. Otherwise a reset could admit a second command mid-trap.
    ns_probe_servicing = true;
    struct ProbeGuard { ~ProbeGuard() { ns_probe_servicing = false; } } probe_guard;

	// ~20 Hz: fine enough to sequence against a host write without turning the
	// idle seam into a stat() storm.
	static uint64 last_poll_ns = 0;
	const uint64 now_ns = ns_vol_now_ns();
	if (now_ns && last_poll_ns && now_ns - last_poll_ns < 50000000ULL)
		return;
	last_poll_ns = now_ns;

	char path[640];
	snprintf(path, sizeof(path), "%s/cmd", ns_probe_dir);
	FILE *f = fopen(path, "r");
	if (f == NULL)
		return;
	char line[512];
	line[0] = 0;
    const size_t line_bytes = fread(line, 1, sizeof(line) - 1, f);
    const bool complete_file = fgetc(f) == EOF && !ferror(f);
    line[line_bytes] = 0;
    const bool single_line = complete_file && line_bytes > 0 && line[line_bytes - 1] == '\n' &&
        !memchr(line, 0, line_bytes) && !memchr(line, '\n', line_bytes - 1);
	fclose(f);

	long seq = -1;
	char verb[32], a1[64], a2[64], a3[64], extra[2];
	verb[0] = a1[0] = a2[0] = a3[0] = extra[0] = 0;
	const int n = sscanf(line, "%ld %31s %63s %63s %63s %1s", &seq, verb, a1, a2, a3, extra);
	if (n < 2 || seq <= ns_probe_last_seq)
		return;
	ns_probe_last_seq = seq;

	char body[512];
	body[0] = 0;
    if (!single_line)
        snprintf(body, sizeof(body), "CANNOT-MEASURE invalid-command-line");
    else if (!strcmp(verb, "create") || !strcmp(verb, "delete") || !strcmp(verb, "holdfork") || !strcmp(verb, "releasefork")) {
        char *end = NULL;
        const long drive = strtol(a1, &end, 10);
        const bool fork_hold = !strcmp(verb, "holdfork");
        const bool fork_release = !strcmp(verb, "releasefork");
        const int fork = !strcmp(fork_release ? a1 : a3, "df") ? 0 :
                         !strcmp(fork_release ? a1 : a3, "rf") ? 1 : -1;
        if ((fork_release && (n != 3 || fork < 0)) ||
            (!fork_release && (n != (fork_hold ? 5 : 4) || !a1[0] || *end || drive <= 0 || drive > 32767 || (fork_hold && fork < 0))))
            snprintf(body, sizeof(body), "CANNOT-MEASURE invalid-arguments");
        else if (fork_release) ns_probe_release_fork(fork, false, body, sizeof(body));
        else if (fork_hold) ns_probe_hold_fork((int)drive, a2, fork, false, body, sizeof(body));
        else ns_probe_file_op((int)drive, a2, !strcmp(verb, "create"), body, sizeof(body));
    }
    else if (strcmp(verb, "list") == 0)
		ns_probe_list(atoi(a1), body, sizeof(body));
	else if (strcmp(verb, "stat") == 0)
		ns_probe_stat(atoi(a1), a2, body, sizeof(body));
	else if (strcmp(verb, "hold") == 0)
		ns_probe_hold(atoi(a1), a2, body, sizeof(body));
	else if (strcmp(verb, "write") == 0)
		ns_probe_write(atoi(a1), a2, a3, body, sizeof(body));
	else if (strcmp(verb, "release") == 0)
		ns_probe_release(body, sizeof(body));
	else if (strcmp(verb, "queues") == 0) {
		DiskDumpVolumeQueues(a1[0] ? a1 : "probe");
		snprintf(body, sizeof(body), "dumped");
	} else if (strcmp(verb, "ping") == 0)
		snprintf(body, sizeof(body), "pong");
	else
		snprintf(body, sizeof(body), "CANNOT-MEASURE unknown-verb");

	char ack[640];
	snprintf(ack, sizeof(ack), "%ld %s %s", seq, verb, body);
	fprintf(stderr, "[DISK-PROBE] %s\n", ack);
	fflush(stderr);
	ns_probe_publish(ack);
}

// Host-only steps from the ROM mount stub. The request, generation, phase,
// exact callback PC and stack position must all name the active continuation.
// A stale callback may never complete or release a newer mailbox owner.
void ns_disk_volume_mount_step(M68kRegisters *r)
{
	const uint32 step = r->d[1];
	const uint64 request = ((uint64)r->d[3] << 32) | r->d[4];
	const bool valid =
#if EMULATED_PPC
		ns_m18_cpu_execute_depth() == 1 &&
#endif
		VolumeMountOwnsStep(ns_vol_mount_slot >= 0,
		ns_vol_mount_phase, step, r->d[2], ns_vol_mount_result.request_id,
		request, ns_vol_boot_generation, r->d[5], ROMBase, r->pc,
		ns_vol_mount_saved.a[7], r->a[7]);
	if (!valid) {
		fprintf(stderr, "[DISK-VOL] refused mount continuation step=%u request=%llu generation=%u pc=%08x\n",
		        step, (unsigned long long)request, r->d[5], r->pc);
		// A2 may name a prior heap generation. Merely returning D0=0 would
		// run the stub's DisposePtr path with that unowned pointer.
		VolumeMountRedirectRefusal(ROMBase, r->pc);
		return;
	}
	if (step == kVolumeMountFill) {
		// NewPtrSysClear authored the PB's zero fields. Only ioVRefNum is
		// supplied here; the guest File Manager alone authors completion/VCB.
		uint8 *drive = r->a[0] && r->a[0] <= UINT32_MAX - ns_vol_SIZEOF_HVolumeParam
			? vm_guest_buffer_host_access_ex(r->a[0] + ioVRefNum, 2,
			    VMGB_ACCESS_WRITE, NULL, NULL, NULL) : NULL;
		const bool ok = drive != NULL && r->a[0] == r->a[2] &&
			(!ns_vol_eject_generation ||
			 (NsOs93SetupMedia::same_desktop(ns_vol_eject_generation, ns_os93_desktop_generation()) &&
			  ns_os93_initial_cd_present()));
		if (ok) {
			drive[0] = (uint16)ns_vol_pending_mount >> 8;
			drive[1] = (uint16)ns_vol_pending_mount;
		}
		fprintf(stderr, "[DISK-VOL] mount fill request=%llu generation=%u pc=%08x pb=%08x drive=%d copied=%d depth=1\n",
		        (unsigned long long)request, ns_vol_boot_generation, r->pc,
		        r->a[0], (int)ns_vol_pending_mount, (int)ok);
		if (ns_vol_eject_generation) {
			// The RPC reports the companion's detach. An optional eject
			// failure must leave that independently measured result intact.
			if (ok) {
				r->pc = ROMBase + kVolumeMountStubOffset + kVolumeEjectOffset;
				fprintf(stderr, "[OS93] Apple CD PBEject staged depth=1\n");
			} else {
				fprintf(stderr, "[OS93] Apple CD eject skipped before driver entry\n");
			}
		} else
			ns_vol_mount_result.os_err = ok ? 0 : (r->a[0] ? -50 : -108);
		r->d[0] = ok ? 1 : 0;
		ns_vol_mount_phase = ok ? kVolumeMountDone : kVolumeMountFinish;
	} else if (step == kVolumeMountDone) {
		if (ns_vol_eject_generation)
			fprintf(stderr, "[OS93] Apple CD eject drive=%d result=%d\n",
			        (int)ns_vol_pending_mount, (int)(int16)r->d[0]);
		else
			ns_vol_mount_result.os_err = (int16)r->d[0]; // authentic PBMountVol return
		ns_vol_mount_phase = kVolumeMountFinish;
	} else {
		const int slot = ns_vol_mount_slot;
		const uint64 now = ns_vol_now_ns();
		ns_vol_mount_result.elapsed_ms = (uint32)((now > ns_vol_mount_started ?
			now - ns_vol_mount_started : 0) / 1000000ULL);
		fprintf(stderr, "[DISK-VOL] mount finished request=%llu drive=%d result=%d\n",
		        (unsigned long long)request, (int)ns_vol_pending_mount,
		        (int)ns_vol_mount_result.os_err);
		*r = ns_vol_mount_saved;
		ns_vol_complete(slot, ns_vol_mount_result);
		ns_vol_mount_slot = -1;
		ns_vol_pending_mount = 0;
		ns_vol_eject_generation = 0;
	}
}

void ns_disk_volume_mount_reset(void)
{
	++ns_vol_boot_generation;
	if (ns_vol_boot_generation == 0) ++ns_vol_boot_generation;
    // Guest reset invalidates FCB numbers; deliberately do not PBClose them.
    ns_probe_held[0] = {}; ns_probe_held[1] = {};
    ns_probe_uncertain_ref = false;
	if (ns_vol_mount_slot >= 0) {
		// Restart discards the old guest heap and continuation. Wake a live
		// caller or clean an abandoned owner; do not dispose an old-heap PB.
		if (!ns_vol_eject_generation) {
			ns_vol_mount_result.outcome = NS_VOL_TIMEOUT;
			ns_vol_mount_result.loss_boundary = "guest-restarted";
		}
		ns_vol_complete(ns_vol_mount_slot, ns_vol_mount_result);
	}
	ns_vol_mount_slot = -1;
	ns_vol_pending_mount = 0;
	ns_vol_eject_generation = 0;
	ns_vol_servicing = false;
}

/*
 * Opt-in NewWorld 9.2.2 .AppleSoundInput install & SPBSignInDevice (#11).
 * On Universal 9.2.2 (v02.28), CheckLoad patches DRVR id=4 when loaded, but
 * Apple Audio Extension leaves Sound Input Manager unpopulated without a real
 * hardware OF 'sound' node (`SPBOpenDevice` returns -228 / `OpenDriver` -21).
 * When SoundInFeatureEnabled() is true on NewWorld, claim one free positive
 * Unit Table slot (never unit 62), install sound_input_driver into System Heap,
 * open it, and register it via SPBSignInDevice(refnum, "\pBuilt-in").
 */
enum {
	NS_SOUNDIN_NW_UNTRIED = 0,
	NS_SOUNDIN_NW_INSTALLING,
	NS_SOUNDIN_NW_SIGNIN_PENDING,
	NS_SOUNDIN_NW_INSTALLED,
	NS_SOUNDIN_NW_FAILED
};
static int g_soundin_nw_state = NS_SOUNDIN_NW_UNTRIED;
static uint32 g_soundin_nw_generation = 1;
static uint32 g_soundin_nw_err_addr = 0;
static int16 g_soundin_nw_refnum = 0;
static uint32 g_soundin_nw_unit = 0;
static const int16 kSoundInSignInPending = (int16)0x7fff;

static int16 ns_soundin_pick_free_unit(uint32 unit_cnt, const uint32 *utable_entries)
{
	if (!utable_entries || unit_cnt < 48u || unit_cnt > 512u)
		return 0;
	const uint32 hi = unit_cnt < 64u ? (unit_cnt - 1u) : 63u;
	for (uint32 unit = hi; unit >= 32u; --unit) {
		if (unit == 62u)
			continue;	/* Reserved for ExtFS (#38 / #1010) */
		if (utable_entries[unit] == 0u)
			return (int16)(~unit);
	}
	return 0;
}

/* Depth-1 SPBSignInDevice trampoline (#11, #3752): saves CCR/regs, invokes
 * _SoundDispatch (0x030c0014), writes OSErr to err_addr, restores regs/CCR,
 * and jumps to saved_pc so Sound Input Manager runs with NewWorld IRQs enabled. */
static void ns_soundin_build_signin_stub(uint16 out[23], int16 refnum, uint32 disp_name_addr,
                                         uint32 err_addr, uint32 saved_pc)
{
	out[0]  = 0x42e7;						/* move.w  ccr,-(sp) */
	out[1]  = 0x48e7; out[2]  = 0xfffe;				/* movem.l d0-d7/a0-a6,-(sp) */
	out[3]  = 0x554f;						/* subq.w  #2,sp */
	out[4]  = 0x3f3c; out[5]  = (uint16)refnum;			/* move.w  #refnum,-(sp) */
	out[6]  = 0x2f3c;						/* move.l  #disp_name_addr,-(sp) */
	out[7]  = (uint16)(disp_name_addr >> 16);
	out[8]  = (uint16)disp_name_addr;
	out[9]  = 0x203c; out[10] = 0x030c; out[11] = 0x0014;		/* move.l  #$030c0014,d0 */
	out[12] = 0xa800;						/* _SoundDispatch */
	out[13] = 0x301f;						/* move.w  (sp)+,d0 */
	out[14] = 0x33c0;						/* move.w  d0,(err_addr).l */
	out[15] = (uint16)(err_addr >> 16);
	out[16] = (uint16)err_addr;
	out[17] = 0x4cdf; out[18] = 0x7fff;				/* movem.l (sp)+,d0-d7/a0-a6 */
	out[19] = 0x44df;						/* move.w  (sp)+,ccr */
	out[20] = 0x4ef9;						/* jmp     (saved_pc).l */
	out[21] = (uint16)(saved_pc >> 16);
	out[22] = (uint16)saved_pc;
}

void ns_soundin_newworld_install_reset(void)
{
	++g_soundin_nw_generation;
	if (g_soundin_nw_generation == 0u)
		++g_soundin_nw_generation;
	g_soundin_nw_state = NS_SOUNDIN_NW_UNTRIED;
	g_soundin_nw_err_addr = 0;
	g_soundin_nw_refnum = 0;
	g_soundin_nw_unit = 0;
}

void ns_soundin_newworld_install_tick(M68kRegisters *r)
{
	if (!r || r->pc == 0u || r->a[5] == 0u)
		return;
#if EMULATED_PPC
	if (ns_m18_cpu_execute_depth() != 1)
		return;
#endif
	if (g_soundin_nw_state == NS_SOUNDIN_NW_SIGNIN_PENDING) {
		if (g_soundin_nw_err_addr == 0u ||
		    !ns_hle_guest_fields_ok_access(NS_HLE_SITE_SOUNDIN_PB, g_soundin_nw_err_addr,
		                                   2u, VMGB_ACCESS_READ))
			return;
		const int16 signin_err = (int16)ReadMacInt16(g_soundin_nw_err_addr);
		if (signin_err == kSoundInSignInPending)
			return;
		if (signin_err == noErr) {
			g_soundin_nw_state = NS_SOUNDIN_NW_INSTALLED;
			fprintf(stderr, "[SOUNDIN] NewWorld signed in .AppleSoundInput (refnum=%d unit=%u name='Built-in')\n",
			        (int)g_soundin_nw_refnum, (unsigned)g_soundin_nw_unit);
		} else {
			g_soundin_nw_state = NS_SOUNDIN_NW_FAILED;
			fprintf(stderr, "[SOUNDIN] NewWorld SPBSignInDevice failed err=%d refnum=%d\n",
			        (int)signin_err, (int)g_soundin_nw_refnum);
		}
		fflush(stderr);
		return;
	}
	if (g_soundin_nw_state != NS_SOUNDIN_NW_UNTRIED)
		return;
	if (!SoundInFeatureEnabled() || !MachineProfileIsNewWorld())
		return;

	const uint32 utable_base = ReadMacInt32(0x11c);
	const uint32 unit_cnt = ReadMacInt16(0x1d2);
	const uint16 boot_drive = ReadMacInt16(0x210);
	if (boot_drive == 0u || utable_base == 0u || unit_cnt < 48u || unit_cnt > 512u)
		return;
	if (!ns_hle_guest_fields_ok_access(NS_HLE_SITE_SOUNDIN_PB, utable_base,
	                                   unit_cnt * 4u, VMGB_ACCESS_READ))
		return;

	uint32 entries[64] = {};
	const uint32 scan_cnt = unit_cnt < 64u ? unit_cnt : 64u;
	for (uint32 i = 0; i < scan_cnt; ++i)
		entries[i] = ReadMacInt32(utable_base + i * 4u);

	const int16 refnum = ns_soundin_pick_free_unit(unit_cnt, entries);
	if (refnum == 0) {
		g_soundin_nw_state = NS_SOUNDIN_NW_FAILED;
		fprintf(stderr, "[SOUNDIN] NewWorld install skipped: no free unit slot\n");
		return;
	}
	const uint32 unit = (uint32)(~refnum & 0xffff);
	const uint32 generation = g_soundin_nw_generation;
	const uint32 caller_a5 = r->a[5];
	g_soundin_nw_state = NS_SOUNDIN_NW_INSTALLING;

	/* Resident block: [sound_input_driver] + "\020.AppleSoundInput\0" + "\010Built-in\0" + [err(4)] + [stub(46)]. */
	static const uint8 kDrvName[] = "\020.AppleSoundInput";
	static const uint8 kDispName[] = "\010Built-in";
	const uint32 drv_off = 0u;
	uint32_t sound_input_driver_size = 0;
	const void *sound_input_driver = ns_sound_input_driver_bytes(&sound_input_driver_size);
	const uint32 drv_name_off = (sound_input_driver_size + 3u) & ~3u;
	const uint32 disp_name_off = drv_name_off + (((uint32)sizeof(kDrvName) + 3u) & ~3u);
	const uint32 err_off = disp_name_off + (((uint32)sizeof(kDispName) + 3u) & ~3u);
	const uint32 stub_off = err_off + 4u;
	const uint32 res_sz = stub_off + 46u;

	M68kRegisters tr = {};
	tr.a[5] = caller_a5;
	tr.d[0] = res_sz;
	Execute68kTrap(0xa71e, &tr);	/* NewPtrSysClear() */
	const uint32 res_ptr = tr.a[0];
	if (g_soundin_nw_generation != generation || (int16)tr.d[0] != noErr || res_ptr == 0u ||
	    !ns_hle_guest_fields_ok_access(NS_HLE_SITE_SOUNDIN_PB, res_ptr, res_sz, VMGB_ACCESS_READWRITE)) {
		g_soundin_nw_state = NS_SOUNDIN_NW_FAILED;
		return;
	}
	Host2Mac_memcpy(res_ptr + drv_off, sound_input_driver, sound_input_driver_size);
	Host2Mac_memcpy(res_ptr + drv_name_off, kDrvName, sizeof(kDrvName));
	Host2Mac_memcpy(res_ptr + disp_name_off, kDispName, sizeof(kDispName));

	/* Temporary block: [IOParam]. */
	const uint32 pb_off = 0u;
	const uint32 tmp_sz = SIZEOF_IOParam;
	memset(&tr, 0, sizeof(tr));
	tr.a[5] = caller_a5;
	tr.d[0] = tmp_sz;
	Execute68kTrap(0xa71e, &tr);	/* NewPtrSysClear() */
	const uint32 tmp_ptr = tr.a[0];
	if (g_soundin_nw_generation != generation || (int16)tr.d[0] != noErr || tmp_ptr == 0u ||
	    !ns_hle_guest_fields_ok_access(NS_HLE_SITE_SOUNDIN_PB, tmp_ptr, tmp_sz, VMGB_ACCESS_READWRITE)) {
		memset(&tr, 0, sizeof(tr));
		tr.a[5] = caller_a5;
		tr.a[0] = res_ptr;
		Execute68kTrap(0xa01f, &tr);	/* DisposePtr() */
		g_soundin_nw_state = NS_SOUNDIN_NW_FAILED;
		return;
	}

	auto dispose_tmp = [&](void) {
		M68kRegisters dr = {};
		dr.a[5] = caller_a5;
		dr.a[0] = tmp_ptr;
		Execute68kTrap(0xa01f, &dr);
	};

	if (ReadMacInt32(utable_base + unit * 4u) != 0u) {
		dispose_tmp();
		g_soundin_nw_state = NS_SOUNDIN_NW_FAILED;
		return;
	}

	memset(&tr, 0, sizeof(tr));
	tr.a[5] = caller_a5;
	tr.a[0] = res_ptr + drv_off;
	tr.d[0] = (uint32)(uint16)refnum;
	Execute68kTrap(0xa43d, &tr);	/* DrvrInstallRsrvMem() */
	const uint32 unit_handle = ReadMacInt32(utable_base + unit * 4u);
	if (g_soundin_nw_generation != generation || (int16)tr.d[0] != noErr || unit_handle == 0u) {
		dispose_tmp();
		g_soundin_nw_state = NS_SOUNDIN_NW_FAILED;
		return;
	}

	memset(&tr, 0, sizeof(tr));
	tr.a[5] = caller_a5;
	tr.a[0] = unit_handle;
	Execute68kTrap(0xa029, &tr);	/* HLock() */
	const uint32 dce = ReadMacInt32(unit_handle);
	if (dce == 0u || !ns_hle_guest_fields_ok_access(NS_HLE_SITE_SOUNDIN_PB, dce, dCtlFlags + 2, VMGB_ACCESS_READWRITE)) {
		dispose_tmp();
		g_soundin_nw_state = NS_SOUNDIN_NW_FAILED;
		return;
	}
	WriteMacInt32(dce + dCtlDriver, res_ptr + drv_off);
	WriteMacInt16(dce + dCtlFlags, 0x4d00);

	WriteMacInt32(tmp_ptr + pb_off + ioNamePtr, res_ptr + drv_name_off);
	WriteMacInt8(tmp_ptr + pb_off + ioPermssn, 0);
	memset(&tr, 0, sizeof(tr));
	tr.a[5] = caller_a5;
	tr.a[0] = tmp_ptr + pb_off;
	Execute68kTrap(0xa000, &tr);	/* Open() */
	const int16 open_d0 = (int16)tr.d[0];
	const int16 io_res = (int16)ReadMacInt16(tmp_ptr + pb_off + ioResult);
	const int16 opened_ref = (int16)ReadMacInt16(tmp_ptr + pb_off + ioRefNum);
	dispose_tmp();
	if (g_soundin_nw_generation != generation || open_d0 != noErr ||
	    io_res != noErr || opened_ref != refnum) {
		fprintf(stderr, "[SOUNDIN] NewWorld Open(.AppleSoundInput) failed d0=%d ioRes=%d opened=%d expected=%d\n",
		        (int)open_d0, (int)io_res, (int)opened_ref, (int)refnum);
		g_soundin_nw_state = NS_SOUNDIN_NW_FAILED;
		return;
	}

	WriteMacInt16(res_ptr + err_off, (uint16)kSoundInSignInPending);
	uint16 stub[23];
	ns_soundin_build_signin_stub(stub, refnum, res_ptr + disp_name_off, res_ptr + err_off, r->pc);
	for (size_t i = 0; i < sizeof(stub) / sizeof(stub[0]); ++i)
		WriteMacInt16(res_ptr + stub_off + (uint32)(i * 2u), stub[i]);

	memset(&tr, 0, sizeof(tr));
	tr.a[5] = caller_a5;
	Execute68kTrap(0xa0bd, &tr);	/* _FlushCodeCache() */
	if (g_soundin_nw_generation != generation) {
		g_soundin_nw_state = NS_SOUNDIN_NW_FAILED;
		return;
	}

	g_soundin_nw_err_addr = res_ptr + err_off;
	g_soundin_nw_refnum = refnum;
	g_soundin_nw_unit = unit;
	g_soundin_nw_state = NS_SOUNDIN_NW_SIGNIN_PENDING;
	r->pc = res_ptr + stub_off;
}
