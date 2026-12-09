/*
 * rom_compat_plan.hpp - NewWorld ROM compatibility planning and private apply
 *
 * Stage-2 slices 1-10 for issue #391.  The planner resolves and validates
 * drift classes observed across the v02.24/v02.27/v02.28 NanoKernels:
 *
 *   - the paired CreateAreasFromPageMap calls (callee moves),
 *   - the PPC-to-68k dispatch tail (KDP displacement changes), and
 *   - the native ADB completion veneer plus active ROM patch space,
 *   - the ROM-contained Trampoline ELF launch schema, and
 *   - whole-plan reservation/write overlap, and
 *   - the active NewWorld patch_nanokernel() mutation phase, and
 *   - the active parcels/NewWorld patch_nanokernel_boot() phase, and
 *   - the patch_68k_emul() entry vector, host-op bridge, entry stubs, and
 *     NewWorld DR-return relationship, and
 *   - the complete current default-NewWorld patch_68k() mutation/no-write
 *     transaction for the admitted v02.24/v02.27/v02.28 family.
 *
 * A complete result means all sites MODELLED BY THIS SLICE are valid.  Slice 7
 * can apply that accepted plan to an isolated private image after rechecking
 * every decoded-ROM validation span and write preimage.  Slice 8 can compare
 * that complete private image with the real production mutators' complete
 * 4 MiB output.  Slice 9 also seals the non-ROM runtime values produced by
 * those mutators and compares them at the same boundary.  Slice 10 publishes
 * that complete image and runtime state for the pinned production path.  The
 * identity guard remains unchanged; this is not yet a multi-ROM boot verdict.
 */

#ifndef ROM_COMPAT_PLAN_HPP
#define ROM_COMPAT_PLAN_HPP

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "emul_op_catalog.h"
#include "adb_hle_callback_bytes.hpp"
#include "scrap_import_stub_bytes.hpp"
#include "volume_mount_stub_bytes.hpp"
#include "trampoline_loader.h"
#include "newworld_ram_capacity.h"

enum RomCompatErrorCode {
	ROM_COMPAT_INPUT_RANGE,
	ROM_COMPAT_MISSING,
	ROM_COMPAT_AMBIGUOUS,
	ROM_COMPAT_SCHEMA_UNKNOWN,
	ROM_COMPAT_PREIMAGE,
	ROM_COMPAT_BRANCH_REACH,
	ROM_COMPAT_OVERLAP,
	ROM_COMPAT_CHECKSUM
};

static inline const char *rom_compat_error_name(RomCompatErrorCode code)
{
	switch (code) {
	case ROM_COMPAT_INPUT_RANGE:   return "input-range";
	case ROM_COMPAT_MISSING:       return "missing";
	case ROM_COMPAT_AMBIGUOUS:     return "ambiguous";
	case ROM_COMPAT_SCHEMA_UNKNOWN:return "schema-unknown";
	case ROM_COMPAT_PREIMAGE:      return "preimage";
	case ROM_COMPAT_BRANCH_REACH:  return "branch-reach";
	case ROM_COMPAT_OVERLAP:       return "overlap";
	case ROM_COMPAT_CHECKSUM:      return "checksum";
	}
	return "unknown";
}

static inline uint64_t rom_compat_fnv1a64(const uint8_t *p, size_t n)
{
	uint64_t hash = 14695981039346656037ULL;
	for (size_t i = 0; i < n; ++i) {
		hash ^= (uint64_t)p[i];
		hash *= 1099511628211ULL;
	}
	return hash;
}

struct RomCompatError {
	std::string site;
	RomCompatErrorCode code;
	std::string detail;
};

struct RomCompatFact {
	std::string name;
	std::string value;
};

struct RomCompatWrite {
	uint32_t offset;
	std::vector<uint8_t> preimage;
	std::vector<uint8_t> postimage;
};

struct RomCompatPublication {
	std::string name;
	uint32_t value;
};

struct RomCompatSite {
	std::string name;
	std::string derivation;
	std::string consumer;
	uint32_t offset;
	std::vector<uint8_t> expected_preimage;
	std::vector<RomCompatWrite> writes;
	std::vector<RomCompatFact> facts;
	std::vector<RomCompatPublication> publications;
	std::string address_space;
	uint32_t reservation_size;

	RomCompatSite() : offset(0), address_space("decoded-rom"), reservation_size(0) {}
};

struct RomCompatAllocationRecipe {
	std::string name;
	std::string consumer;
	uint32_t offset;
	uint32_t validation_size;
	uint32_t reservation_size;
};

/* The current allocation recipe is an explicit input, not hidden identity. */
struct RomCompatProfile {
	uint32_t nanokernel_begin;
	uint32_t nanokernel_end;
	uint32_t nanokernel_patch_end;
	uint32_t cafpm_redirect_offset;
	uint32_t adb_callback_offset;
	uint32_t adb_callback_reservation;
	uint32_t guest_ram_aperture_top;
	uint32_t ofci_shim_reservation;
	uint32_t ee_riser_reservation;
	uint32_t kernel_data_addr;
	uint32_t rom_guest_base;
	uint32_t ram_base;
	uint32_t ram_size;
	uint32_t reset_offset;
	uint32_t cafpm_stub_reservation;
	/* #1665: the NK top-of-RAM reserve the patch68k-run-diags lea subtracts.  It was a
	 * literal 0x00400000 here, a second copy of NEWWORLD_NK_RESERVE_BYTES; the runtime
	 * now passes NewWorldNkReserveBytes() so the 68k BootGlobs pointer cannot drift from
	 * main.cpp's frame and the glue's forge Bank0.  The struct default is the fixed
	 * 4 MiB (pinned fixtures); the runtime profile is 0x5dd000 at 256 MiB by default. */
	uint32_t newworld_nk_reserve_bytes;
	bool irq_post_required;
	bool ee_riser_enabled;
	bool emulated_ppc;
	bool heavy_newworld_identity;
	bool newworld_memory_carve;
	bool native_display;
	bool adb_hle_bridge;
	bool cuda_active_receive; // sealed active versus passive callback buffer ABI
	bool time_manager_traps;
	bool suppress_classic_via_interrupts;
	bool boot_stack_patch;
	bool diagnostic_rom_pokes;
	bool lenient_patch_search;
	bool trampoline_loader_gate;
	bool nk_supervisor_gate;
	bool dr_r0_invariant;
	bool retain_scsi_var2;
	/* Default-off experimental admission for the exact zero-based 128 MiB
	 * PMDT profile. This is deliberately separate from the RAM tuple: a tuple
	 * alone must never widen the production 256 MiB ROM transaction. */
	bool experimental_128m_pmdt;
	// Guest-owned PageMap compatibility aperture. The separately bounded
	// producer-only flag admits diagnostics, not an ordinary unqualified boot.
	// Only the real Trampoline with Coherent Memory may consume its runtime publications; its separately
	// expanded NK builds the guest PageMap, not this legacy aperture's adapter.
	bool coherent_guest_pagemap;
	bool ram_producer_only;
	std::vector<RomCompatAllocationRecipe> active_allocations;

	RomCompatProfile()
		: nanokernel_begin(0x310000), nanokernel_end(0x320000),
		  nanokernel_patch_end(0x328000),
		  cafpm_redirect_offset(0x30d600), adb_callback_offset(0x2fd750),
		  adb_callback_reservation(0x30), guest_ram_aperture_top(0x01000000),
		  ofci_shim_reservation(4), ee_riser_reservation(0x1c),
		  kernel_data_addr(0x68ffe000),
		  // Match the zero-based NewWorld RAM accepted by slice6 and the runtime;
		  // otherwise the standalone inspector rejects its own default profile.
		  rom_guest_base(0x50000000), ram_base(0),
		  ram_size(0x10000000),
		  reset_offset(0x2a), cafpm_stub_reservation(0x88),
		  newworld_nk_reserve_bytes(0x00400000),
		  irq_post_required(true), ee_riser_enabled(true), emulated_ppc(true),
		  heavy_newworld_identity(true), newworld_memory_carve(true),
		  native_display(true), adb_hle_bridge(true), cuda_active_receive(true),
		  time_manager_traps(true), suppress_classic_via_interrupts(true),
		  boot_stack_patch(false), diagnostic_rom_pokes(false),
		  lenient_patch_search(true), trampoline_loader_gate(false),
		  nk_supervisor_gate(false), dr_r0_invariant(false),
		  retain_scsi_var2(false), experimental_128m_pmdt(false),
		  coherent_guest_pagemap(false), ram_producer_only(false)
	{
		active_allocations.push_back(RomCompatAllocationRecipe{
			"check-load-patch-space", "patch_68k/vCheckLoad stub", 0x2fcf00, 0x40, 0x0c});
		active_allocations.push_back(RomCompatAllocationRecipe{
			"zero-scrap-patch-space", "patch_68k/ZeroScrap stub", 0x2fcf80, 0x40, 0x08});
		active_allocations.push_back(RomCompatAllocationRecipe{
			"put-scrap-patch-space", "patch_68k/PutScrap stub", 0x2fcfc0, 0x40, 0x08});
		/* #3741: the GetScrap stub moved from 0x2fd100 (8 bytes; AddrMap starts
		 * 0x18 bytes later) to its own 0x100 window so it can replay a
		 * host-staged import as depth-1 guest code (scrap_import_stub_bytes.hpp). */
		active_allocations.push_back(RomCompatAllocationRecipe{
			"get-scrap-patch-space", "patch_68k/GetScrap staged-import stub",
			kScrapImportStubOffset, kScrapImportStubValidation, kScrapImportStubSize});
		active_allocations.push_back(RomCompatAllocationRecipe{
			"address-map-patch-space", "patch_68k/NewWorld AddrMap", 0x2fd118, 0x128, 0x128});
		active_allocations.push_back(RomCompatAllocationRecipe{
			"time-manager-patch-space", "patch_68k/NewWorld Time Manager stubs", 0x2fd240, 0x40, 0x40});
		active_allocations.push_back(RomCompatAllocationRecipe{
			"irq-post-patch-space", "patch_nanokernel/from-emulator IRQ post leg", 0x2fd280, 0x40, 0x40});
		active_allocations.push_back(RomCompatAllocationRecipe{
			"volume-mount-patch-space", "runtime PBMountVol continuation",
			kVolumeMountStubOffset, kVolumeMountStubValidation, kVolumeMountStubSize});
	}
};

static inline bool rom_compat_profiles_equal(const RomCompatProfile &a,
	                                          const RomCompatProfile &b)
{
	if (a.nanokernel_begin != b.nanokernel_begin ||
	    a.nanokernel_end != b.nanokernel_end ||
	    a.nanokernel_patch_end != b.nanokernel_patch_end ||
	    a.cafpm_redirect_offset != b.cafpm_redirect_offset ||
	    a.adb_callback_offset != b.adb_callback_offset ||
	    a.adb_callback_reservation != b.adb_callback_reservation ||
	    a.guest_ram_aperture_top != b.guest_ram_aperture_top ||
	    a.ofci_shim_reservation != b.ofci_shim_reservation ||
	    a.ee_riser_reservation != b.ee_riser_reservation ||
	    a.kernel_data_addr != b.kernel_data_addr ||
	    a.rom_guest_base != b.rom_guest_base ||
	    a.ram_base != b.ram_base || a.ram_size != b.ram_size ||
	    a.reset_offset != b.reset_offset ||
	    a.cafpm_stub_reservation != b.cafpm_stub_reservation ||
	    a.newworld_nk_reserve_bytes != b.newworld_nk_reserve_bytes ||
	    a.irq_post_required != b.irq_post_required ||
	    a.ee_riser_enabled != b.ee_riser_enabled ||
	    a.emulated_ppc != b.emulated_ppc ||
	    a.heavy_newworld_identity != b.heavy_newworld_identity ||
	    a.newworld_memory_carve != b.newworld_memory_carve ||
	    a.native_display != b.native_display ||
	    a.adb_hle_bridge != b.adb_hle_bridge ||
	    a.cuda_active_receive != b.cuda_active_receive ||
	    a.time_manager_traps != b.time_manager_traps ||
	    a.suppress_classic_via_interrupts != b.suppress_classic_via_interrupts ||
	    a.boot_stack_patch != b.boot_stack_patch ||
	    a.diagnostic_rom_pokes != b.diagnostic_rom_pokes ||
	    a.lenient_patch_search != b.lenient_patch_search ||
	    a.trampoline_loader_gate != b.trampoline_loader_gate ||
	    a.nk_supervisor_gate != b.nk_supervisor_gate ||
	    a.dr_r0_invariant != b.dr_r0_invariant ||
	    a.retain_scsi_var2 != b.retain_scsi_var2 ||
	    a.experimental_128m_pmdt != b.experimental_128m_pmdt ||
	    a.coherent_guest_pagemap != b.coherent_guest_pagemap ||
	    a.ram_producer_only != b.ram_producer_only ||
	    a.active_allocations.size() != b.active_allocations.size())
		return false;
	for (size_t i = 0; i < a.active_allocations.size(); ++i) {
		const RomCompatAllocationRecipe &x = a.active_allocations[i];
		const RomCompatAllocationRecipe &y = b.active_allocations[i];
		if (x.name != y.name || x.consumer != y.consumer || x.offset != y.offset ||
		    x.validation_size != y.validation_size ||
		    x.reservation_size != y.reservation_size)
			return false;
	}
	return true;
}

/* Physical page zero is a valid NewWorld RAM base, but not a valid classic
 * System-zone placement: low-memory globals and interrupt tables still occupy
 * the bottom of RAM.  Both ROM patch paths must use this one policy. */
constexpr uint32_t rom_compat_system_zone_base(uint32_t ram_base)
{
	return ram_base ? ram_base : 0x40000u;
}
static_assert(rom_compat_system_zone_base(0x10000000u) == 0x10000000u,
	"high-base System-zone placement must remain unchanged");
static_assert(rom_compat_system_zone_base(0u) == 0x40000u,
	"physical-zero RAM must preserve the low-memory reservation");

class RomCompatibilityPlan {
public:
	RomCompatibilityPlan(const std::vector<RomCompatSite> &sites,
	                     const std::vector<RomCompatError> &errors,
	                     const std::string &coverage = "stage2-slice1",
	                     size_t required_site_count = 5,
	                     const std::vector<std::string> &required_site_names =
	                         std::vector<std::string>())
		: sites_(sites), errors_(errors), coverage_(coverage),
		  required_site_count_(required_site_count),
		  required_site_names_(required_site_names),
		  trusted_for_private_apply_(false),
		  expected_high_memory_mirror_fnv1a64_(0)
	{
	}

	bool complete() const {
		if (!errors_.empty() || sites_.size() != required_site_count_)
			return false;
		for (size_t i = 0; i < required_site_names_.size(); ++i) {
			size_t matches = 0;
			for (size_t j = 0; j < sites_.size(); ++j) {
				if (sites_[j].name == required_site_names_[i])
					++matches;
			}
			if (matches != 1)
				return false;
		}
		return true;
	}
	const std::vector<RomCompatSite> &sites() const { return sites_; }
	const std::vector<RomCompatError> &errors() const { return errors_; }
	const char *coverage() const { return coverage_.c_str(); }
	size_t required_site_count() const { return required_site_count_; }
	bool trusted_for_private_apply() const { return trusted_for_private_apply_; }
	const std::vector<uint8_t> &decoded_source_snapshot() const {
		return decoded_source_snapshot_;
	}
	const std::vector<uint8_t> &rom_container_snapshot() const {
		return rom_container_snapshot_;
	}
	const RomCompatProfile &profile_snapshot() const { return profile_snapshot_; }
	uint64_t expected_high_memory_mirror_fnv1a64() const {
		return expected_high_memory_mirror_fnv1a64_;
	}

private:
	struct TrustedPrivateApplyPlan {};

	RomCompatibilityPlan(const std::vector<RomCompatSite> &sites,
	                     const std::vector<RomCompatError> &errors,
	                     const std::string &coverage,
	                     size_t required_site_count,
	                     const std::vector<std::string> &required_site_names,
	                     const uint8_t *decoded_source,
	                     size_t decoded_source_size,
	                     const uint8_t *rom_container,
	                     size_t rom_container_size,
	                     const RomCompatProfile &profile,
	                     uint64_t expected_mirror_fnv,
	                     TrustedPrivateApplyPlan)
		: sites_(sites), errors_(errors), coverage_(coverage),
		  required_site_count_(required_site_count),
		  required_site_names_(required_site_names),
		  trusted_for_private_apply_(true),
		  decoded_source_snapshot_(decoded_source,
		                           decoded_source + decoded_source_size),
		  rom_container_snapshot_(rom_container == NULL ? std::vector<uint8_t>() :
		                          std::vector<uint8_t>(rom_container,
		                                               rom_container + rom_container_size)),
		  profile_snapshot_(profile),
		  expected_high_memory_mirror_fnv1a64_(expected_mirror_fnv)
	{
	}

	friend RomCompatibilityPlan rom_compat_build_stage2_slice6(
		const uint8_t *rom, size_t rom_size,
		const uint8_t *rom_container, size_t rom_container_size,
		const RomCompatProfile &profile);
#ifdef TRAMPOLINE_LOADER_STANDALONE_TEST
	friend RomCompatibilityPlan rom_compat_test_forge_plan_with_expected_mirror_hash(
		const RomCompatibilityPlan &plan, uint64_t forged_hash);
#endif

	const std::vector<RomCompatSite> sites_;
	const std::vector<RomCompatError> errors_;
	const std::string coverage_;
	const size_t required_site_count_;
	const std::vector<std::string> required_site_names_;
	const bool trusted_for_private_apply_;
	const std::vector<uint8_t> decoded_source_snapshot_;
	const std::vector<uint8_t> rom_container_snapshot_;
	const RomCompatProfile profile_snapshot_;
	const uint64_t expected_high_memory_mirror_fnv1a64_;
};

/*
 * The only observable commit of the Slice-7 transaction is a complete private
 * image returned by value.  A refusal carries errors and no partially patched
 * image, so callers cannot accidentally publish a prefix of the write set.
 */
class RomCompatRuntimeValues {
public:
	RomCompatRuntimeValues(uint32_t adb_hle_completion_proc,
	                       uint32_t adb_native_completion_proc,
	                       uint32_t guest_ticks_instruction_r24,
	                       uint32_t exc_riser_armed,
	                       uint32_t exc_riser_stub_base,
	                       uint32_t exc_riser_stub_end,
	                       uint32_t exc_riser_reload_start,
	                       uint32_t exc_riser_reload_end,
	                       uint32_t sony_driver_offset)
		: adb_hle_completion_proc_(adb_hle_completion_proc),
		  adb_native_completion_proc_(adb_native_completion_proc),
		  guest_ticks_instruction_r24_(guest_ticks_instruction_r24),
		  exc_riser_armed_(exc_riser_armed),
		  exc_riser_stub_base_(exc_riser_stub_base),
		  exc_riser_stub_end_(exc_riser_stub_end),
		  exc_riser_reload_start_(exc_riser_reload_start),
		  exc_riser_reload_end_(exc_riser_reload_end),
		  sony_driver_offset_(sony_driver_offset)
	{
	}

	uint32_t adb_hle_completion_proc() const { return adb_hle_completion_proc_; }
	uint32_t adb_native_completion_proc() const { return adb_native_completion_proc_; }
	uint32_t guest_ticks_instruction_r24() const { return guest_ticks_instruction_r24_; }
	uint32_t exc_riser_armed() const { return exc_riser_armed_; }
	uint32_t exc_riser_stub_base() const { return exc_riser_stub_base_; }
	uint32_t exc_riser_stub_end() const { return exc_riser_stub_end_; }
	uint32_t exc_riser_reload_start() const { return exc_riser_reload_start_; }
	uint32_t exc_riser_reload_end() const { return exc_riser_reload_end_; }
	uint32_t sony_driver_offset() const { return sony_driver_offset_; }

	bool equals(const RomCompatRuntimeValues &other) const {
		return adb_hle_completion_proc_ == other.adb_hle_completion_proc_ &&
		       adb_native_completion_proc_ == other.adb_native_completion_proc_ &&
		       guest_ticks_instruction_r24_ == other.guest_ticks_instruction_r24_ &&
		       exc_riser_armed_ == other.exc_riser_armed_ &&
		       exc_riser_stub_base_ == other.exc_riser_stub_base_ &&
		       exc_riser_stub_end_ == other.exc_riser_stub_end_ &&
		       exc_riser_reload_start_ == other.exc_riser_reload_start_ &&
		       exc_riser_reload_end_ == other.exc_riser_reload_end_ &&
		       sony_driver_offset_ == other.sony_driver_offset_;
	}

private:
	uint32_t adb_hle_completion_proc_;
	uint32_t adb_native_completion_proc_;
	uint32_t guest_ticks_instruction_r24_;
	uint32_t exc_riser_armed_;
	uint32_t exc_riser_stub_base_;
	uint32_t exc_riser_stub_end_;
	uint32_t exc_riser_reload_start_;
	uint32_t exc_riser_reload_end_;
	uint32_t sony_driver_offset_;
};

/*
 * Public site-vector validation is deliberately non-authoritative. It lets
 * focused tests attack the publication schema without granting the caller a
 * complete runtime manifest; only a sealed plan may cross that boundary.
 */
class RomCompatRuntimePublicationValidation {
public:
	RomCompatRuntimePublicationValidation()
		: valid_(false), values_(0, 0, 0, 0, 0, 0, 0, 0, 0)
	{
	}

	bool valid() const { return valid_; }
	const RomCompatRuntimeValues &values() const { return values_; }

private:
	explicit RomCompatRuntimePublicationValidation(
		const RomCompatRuntimeValues &values)
		: valid_(true), values_(values)
	{
	}

	friend RomCompatRuntimePublicationValidation
	rom_compat_validate_runtime_publications(
		const std::vector<RomCompatSite> &sites, const RomCompatProfile &profile,
		std::vector<RomCompatError> &errors);

	bool valid_;
	RomCompatRuntimeValues values_;
};

class RomCompatRuntimeManifest {
public:
	RomCompatRuntimeManifest()
		: complete_(false), values_(0, 0, 0, 0, 0, 0, 0, 0, 0)
	{
	}

	bool complete() const { return complete_; }
	uint32_t adb_hle_completion_proc() const { return values_.adb_hle_completion_proc(); }
	uint32_t adb_native_completion_proc() const { return values_.adb_native_completion_proc(); }
	uint32_t guest_ticks_instruction_r24() const { return values_.guest_ticks_instruction_r24(); }
	uint32_t exc_riser_armed() const { return values_.exc_riser_armed(); }
	uint32_t exc_riser_stub_base() const { return values_.exc_riser_stub_base(); }
	uint32_t exc_riser_stub_end() const { return values_.exc_riser_stub_end(); }
	uint32_t exc_riser_reload_start() const { return values_.exc_riser_reload_start(); }
	uint32_t exc_riser_reload_end() const { return values_.exc_riser_reload_end(); }
	uint32_t sony_driver_offset() const { return values_.sony_driver_offset(); }

	bool matches(const RomCompatRuntimeValues &observed) const {
		return complete_ && values_.equals(observed);
	}

private:
	RomCompatRuntimeManifest(uint32_t adb_hle_completion_proc,
	                         uint32_t adb_native_completion_proc,
	                         uint32_t guest_ticks_instruction_r24,
	                         uint32_t exc_riser_armed,
	                         uint32_t exc_riser_stub_base,
	                         uint32_t exc_riser_stub_end,
	                         uint32_t exc_riser_reload_start,
	                         uint32_t exc_riser_reload_end,
	                         uint32_t sony_driver_offset)
		: complete_(true),
		  values_(adb_hle_completion_proc, adb_native_completion_proc,
		          guest_ticks_instruction_r24,
		          exc_riser_armed, exc_riser_stub_base, exc_riser_stub_end,
		          exc_riser_reload_start, exc_riser_reload_end,
		          sony_driver_offset)
	{
	}

	friend RomCompatRuntimeManifest rom_compat_collect_runtime_manifest(
		const RomCompatibilityPlan &plan, const RomCompatProfile &profile,
		std::vector<RomCompatError> &errors);

	bool complete_;
	RomCompatRuntimeValues values_;
};

class RomCompatPrivateImageResult {
public:
	bool committed() const {
		return errors_.empty() && !image_.empty() && runtime_manifest_.complete();
	}
	const std::vector<uint8_t> &image() const { return image_; }
	const std::vector<RomCompatError> &errors() const { return errors_; }
	size_t applied_write_count() const { return applied_write_count_; }
	const RomCompatRuntimeManifest &runtime_manifest() const {
		return runtime_manifest_;
	}
	bool publish_to(uint8_t *destination, size_t destination_size,
	                RomCompatRuntimeValues *runtime_values) const {
		if (!committed() || destination == NULL || runtime_values == NULL ||
		    destination_size != image_.size())
			return false;
		const uintptr_t destination_begin =
			reinterpret_cast<uintptr_t>(destination);
		const uintptr_t values_begin =
			reinterpret_cast<uintptr_t>(runtime_values);
		const uintptr_t source_begin =
			reinterpret_cast<uintptr_t>(&image_[0]);
		if (destination_size > UINTPTR_MAX - destination_begin ||
		    image_.size() > UINTPTR_MAX - source_begin ||
		    sizeof(*runtime_values) > UINTPTR_MAX - values_begin)
			return false;
		const uintptr_t destination_end = destination_begin + destination_size;
		const uintptr_t source_end = source_begin + image_.size();
		const uintptr_t values_end = values_begin + sizeof(*runtime_values);
		if ((values_begin < destination_end && destination_begin < values_end) ||
		    (values_begin < source_end && source_begin < values_end))
			return false;
		const RomCompatRuntimeValues values(
			runtime_manifest_.adb_hle_completion_proc(),
			runtime_manifest_.adb_native_completion_proc(),
			runtime_manifest_.guest_ticks_instruction_r24(),
			runtime_manifest_.exc_riser_armed(),
			runtime_manifest_.exc_riser_stub_base(),
			runtime_manifest_.exc_riser_stub_end(),
			runtime_manifest_.exc_riser_reload_start(),
			runtime_manifest_.exc_riser_reload_end(),
			runtime_manifest_.sony_driver_offset());
		memmove(destination, &image_[0], image_.size());
		*runtime_values = values;
		return true;
	}

private:
	RomCompatPrivateImageResult(std::vector<uint8_t> image,
	                            std::vector<RomCompatError> errors,
	                            size_t applied_write_count,
	                            const RomCompatRuntimeManifest &runtime_manifest =
	                                RomCompatRuntimeManifest())
		: image_(std::move(image)), errors_(std::move(errors)),
		  applied_write_count_(applied_write_count),
		  runtime_manifest_(runtime_manifest)
	{
	}

	friend RomCompatPrivateImageResult rom_compat_apply_private_image(
		const RomCompatibilityPlan &plan, const uint8_t *source, size_t source_size,
		const uint8_t *rom_container, size_t rom_container_size,
		const RomCompatProfile &profile);

	std::vector<uint8_t> image_;
	std::vector<RomCompatError> errors_;
	size_t applied_write_count_;
	RomCompatRuntimeManifest runtime_manifest_;
};

/*
 * Exact whole-image comparison used by Slice 8's production PatchROM oracle.
 * Size differences count as byte mismatches too, so callers cannot obtain a
 * false parity verdict by comparing only a common prefix.
 */
class RomCompatImageParityResult {
public:
	RomCompatImageParityResult(size_t production_size, size_t expected_size,
	                           size_t mismatch_count, size_t first_mismatch_offset,
	                           uint8_t production_byte, uint8_t expected_byte)
		: production_size_(production_size), expected_size_(expected_size),
		  mismatch_count_(mismatch_count),
		  first_mismatch_offset_(first_mismatch_offset),
		  production_byte_(production_byte), expected_byte_(expected_byte)
	{
	}

	bool equal() const {
		return production_size_ == expected_size_ && mismatch_count_ == 0;
	}
	bool has_mismatch() const { return mismatch_count_ != 0; }
	size_t production_size() const { return production_size_; }
	size_t expected_size() const { return expected_size_; }
	size_t mismatch_count() const { return mismatch_count_; }
	size_t first_mismatch_offset() const { return first_mismatch_offset_; }
	uint8_t production_byte() const { return production_byte_; }
	uint8_t expected_byte() const { return expected_byte_; }

private:
	size_t production_size_;
	size_t expected_size_;
	size_t mismatch_count_;
	size_t first_mismatch_offset_;
	uint8_t production_byte_;
	uint8_t expected_byte_;
};

static inline RomCompatImageParityResult rom_compat_compare_images(
	const uint8_t *production, size_t production_size,
	const uint8_t *expected, size_t expected_size)
{
	const size_t common = production_size < expected_size ? production_size : expected_size;
	size_t mismatches = 0;
	size_t first = (size_t)-1;
	uint8_t production_byte = 0;
	uint8_t expected_byte = 0;

	if ((production == NULL && production_size != 0) ||
	    (expected == NULL && expected_size != 0)) {
		const size_t total = production_size > expected_size ? production_size : expected_size;
		return RomCompatImageParityResult(
			production_size, expected_size, total == 0 ? 1 : total, 0, 0, 0);
	}

	for (size_t i = 0; i < common; ++i) {
		if (production[i] == expected[i])
			continue;
		if (first == (size_t)-1) {
			first = i;
			production_byte = production[i];
			expected_byte = expected[i];
		}
		++mismatches;
	}
	if (production_size != expected_size) {
		const size_t extra = production_size > expected_size
			? production_size - expected_size : expected_size - production_size;
		if (first == (size_t)-1) {
			first = common;
			production_byte = production_size > common ? production[common] : 0;
			expected_byte = expected_size > common ? expected[common] : 0;
		}
		mismatches += extra;
	}

	return RomCompatImageParityResult(
		production_size, expected_size, mismatches, first,
		production_byte, expected_byte);
}

/* Slice 10 pre-builder provenance gate: the live decoded image must still be
 * the complete output of the retained container, including bytes outside all
 * modeled sites. */
static inline RomCompatImageParityResult rom_compat_validate_loaded_source(
	const uint8_t *live, size_t live_size,
	const uint8_t *container_decoded, size_t container_decoded_size)
{
	return rom_compat_compare_images(
		live, live_size, container_decoded, container_decoded_size);
}

struct RomCompatAllocationGeometry {
	const char *name;
	uint32_t validation_size;
	uint32_t reservation_size;
};

static inline const RomCompatAllocationGeometry *rom_compat_required_allocation_geometries(
	size_t *count)
{
	static const RomCompatAllocationGeometry geometries[] = {
		{"check-load-patch-space",   0x40,  0x0c},
		{"zero-scrap-patch-space",   0x40,  0x08},
		{"put-scrap-patch-space",    0x40,  0x08},
		{"get-scrap-patch-space",   0x100,  0xa0},
		{"volume-mount-patch-space", kVolumeMountStubValidation, kVolumeMountStubSize},
		{"address-map-patch-space", 0x128, 0x128},
		{"time-manager-patch-space", 0x40,  0x40},
		{"irq-post-patch-space",     0x40,  0x40}
	};
	*count = sizeof(geometries) / sizeof(geometries[0]);
	return geometries;
}

static inline bool rom_compat_required_allocation_geometry(
	const std::string &name, uint32_t *validation_size, uint32_t *reservation_size)
{
	size_t count = 0;
	const RomCompatAllocationGeometry *geometries =
		rom_compat_required_allocation_geometries(&count);
	for (size_t i = 0; i < count; ++i) {
		if (name == geometries[i].name) {
			*validation_size = geometries[i].validation_size;
			*reservation_size = geometries[i].reservation_size;
			return true;
		}
	}
	return false;
}

static inline std::vector<std::string> rom_compat_slice2_required_sites()
{
	static const char *const names[] = {
		"cafpm-call-1",
		"cafpm-call-2",
		"ppc68k-dispatch-tail",
		"adb-native-completion",
		"adb-hle-callback-space",
		"check-load-patch-space",
		"zero-scrap-patch-space",
		"put-scrap-patch-space",
		"get-scrap-patch-space",
		"volume-mount-patch-space",
		"address-map-patch-space",
		"time-manager-patch-space",
		"irq-post-patch-space",
		"trampoline-elf",
		"trampoline-entry",
		"trampoline-data-segment",
		"trampoline-exec-segment",
		"trampoline-ofci-shim"
	};
	return std::vector<std::string>(names, names + sizeof(names) / sizeof(names[0]));
}

static inline std::vector<std::string> rom_compat_slice3_required_sites()
{
	std::vector<std::string> names = rom_compat_slice2_required_sites();
	static const char *const slice3_names[] = {
		"nk-virt2phys",
		"nk-ppc-exception-mode",
		"nk-save-fpu",
		"nk-restore-fpu-caller",
		"nk-68k-exception-mode",
		"nk-restore-fpu-trap",
		"nk-trap-return-tail",
		"nk-ee-riser-space",
		"nk-irq-post-leg",
		"nk-fe0a-selector-0a",
		"nk-fe0a-selector-0x11",
		"nk-fe0a-page-lookup",
		"nk-fe0a-kernel-write"
	};
	names.insert(names.end(), slice3_names,
	             slice3_names + sizeof(slice3_names) / sizeof(slice3_names[0]));
	return names;
}

static inline std::vector<std::string> rom_compat_slice4_required_sites()
{
	std::vector<std::string> names = rom_compat_slice3_required_sites();
	static const char *const slice4_names[] = {
		"nkboot-config-info",
		"nkboot-sr-init",
		"nkboot-pvr-primary",
		"nkboot-sprg3-mq-dec",
		"nkboot-msr",
		"nkboot-sprg3-secondary",
		"nkboot-pvr-secondary",
		"nkboot-sdr1-skip-anchor",
		"nkboot-pgtb-skip-anchor",
		"nkboot-page-desc-skip-anchor",
		"nkboot-cafpm-stub",
		"nkboot-page-desc-cap",
		"nkboot-sr-load2",
		"nkboot-pm-check"
	};
	names.insert(names.end(), slice4_names,
	             slice4_names + sizeof(slice4_names) / sizeof(slice4_names[0]));
	return names;
}

static inline std::vector<std::string> rom_compat_slice5_required_sites()
{
	std::vector<std::string> names = rom_compat_slice4_required_sites();
	static const char *const slice5_names[] = {
		"emul-entry-vector",
		"emul-opcode-bridge",
		"emul-start-routine",
		"emul-mixed-mode-routine",
		"emul-reset-routine",
		"emul-fe0a-routine",
		"emul-fe0f-routine",
		"emul-dr-interrupt-return"
	};
	names.insert(names.end(), slice5_names,
	             slice5_names + sizeof(slice5_names) / sizeof(slice5_names[0]));
	return names;
}

static inline std::vector<std::string> rom_compat_slice6_required_sites()
{
	std::vector<std::string> names = rom_compat_slice5_required_sites();
	static const char *const slice6_names[] = {
		"patch68k-default-profile",
		"patch68k-reset",
		"patch68k-universal-info",
		"patch68k-via-init-policy",
		"patch68k-run-diags",
		"patch68k-nvram-policy",
		"patch68k-mem-top",
		"patch68k-scc-init-policy",
		"patch68k-ext-cache",
		"patch68k-expected-absence",
		"patch68k-jump-tables",
		"patch68k-sys-zone",
		"patch68k-boot-stack-policy",
		"patch68k-newworld-conditionals",
		"patch68k-cuda-adb-init-policy",
		"patch68k-time-task-policy",
		"patch68k-hpchk",
		"patch68k-name-registry-policy",
		"patch68k-scsi-manager",
		"patch68k-scsi-vars",
		"patch68k-init-resources",
		"patch68k-check-load",
		"patch68k-diagnostic-pokes-policy",
		"patch68k-sony-driver-policy",
		"patch68k-driver-install-policy",
		"patch68k-serial-policy",
		"patch68k-adb-op",
		"patch68k-time-manager-traps",
		"patch68k-egret-policy",
		"patch68k-shutdown",
		"patch68k-poweroff",
		"patch68k-via-interrupt-policy",
		"patch68k-scrap-traps",
		"patch68k-idle-time",
		"patch68k-sound-policy"
	};
	names.insert(names.end(), slice6_names,
	             slice6_names + sizeof(slice6_names) / sizeof(slice6_names[0]));
	return names;
}

static inline uint16_t rom_compat_be16(const uint8_t *p)
{
	return ((uint16_t)p[0] << 8) | (uint16_t)p[1];
}

static inline uint32_t rom_compat_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void rom_compat_put_be32(std::vector<uint8_t> &out, uint32_t value)
{
	out.push_back((uint8_t)(value >> 24));
	out.push_back((uint8_t)(value >> 16));
	out.push_back((uint8_t)(value >> 8));
	out.push_back((uint8_t)value);
}

static inline void rom_compat_put_be16(std::vector<uint8_t> &out, uint16_t value)
{
	out.push_back((uint8_t)(value >> 8));
	out.push_back((uint8_t)value);
}

static inline std::string rom_compat_hex(uint32_t value)
{
	std::ostringstream out;
	out << "0x" << std::hex << std::setfill('0') << std::setw(8) << value;
	return out.str();
}

static inline std::string rom_compat_signed_hex(int16_t value)
{
	std::ostringstream out;
	if (value < 0)
		out << "-0x" << std::hex << (unsigned)(-(int32_t)value);
	else
		out << "0x" << std::hex << (unsigned)value;
	return out.str();
}

static inline std::vector<uint8_t> rom_compat_bytes(const uint8_t *rom,
	                                                 uint32_t offset,
	                                                 uint32_t size)
{
	return std::vector<uint8_t>(rom + offset, rom + offset + size);
}

static inline std::vector<uint32_t> rom_compat_find_bytes(
	const uint8_t *rom, uint32_t begin, uint32_t end,
	const uint8_t *pattern, uint32_t pattern_size)
{
	std::vector<uint32_t> matches;
	if (end < begin || pattern_size > end - begin)
		return matches;
	for (uint32_t offset = begin; offset + pattern_size <= end; ++offset) {
		if (memcmp(rom + offset, pattern, pattern_size) == 0)
			matches.push_back(offset);
	}
	return matches;
}

/* Early parcels startup uses two consecutive M68K BRA.L instructions: setup,
 * then combined diagnostics. Match complete instruction boundaries while
 * leaving only their measured displacements variable; searching from the
 * later moveq marker and subtracting eight lands inside a displacement. */
static inline std::vector<uint32_t> rom_compat_find_early_run_diags_calls(
	const uint8_t *rom, uint32_t begin, uint32_t end)
{
	std::vector<uint32_t> matches;
	if (rom == NULL || end < begin || end - begin < 20)
		return matches;
	for (uint32_t offset = begin; offset + 20 <= end; offset += 2) {
		if (rom_compat_be32(rom + offset) == 0x4dfa0008 &&
		    rom_compat_be16(rom + offset + 4) == 0x60ff &&
		    rom_compat_be16(rom + offset + 10) == 0x60ff &&
		    rom_compat_be32(rom + offset + 16) == 0x74002f0e)
			matches.push_back(offset);
	}
	return matches;
}

static inline int32_t rom_compat_sign_extend_branch(uint32_t value)
{
	return (value & 0x02000000) ? (int32_t)(value | 0xfc000000) : (int32_t)value;
}

static inline bool rom_compat_bl_target(uint32_t word, uint32_t pc, uint32_t *target)
{
	/* Relative PPC `bl`: opcode 18, AA=0, LK=1. */
	if ((word & 0xfc000003) != 0x48000001)
		return false;
	*target = pc + (uint32_t)rom_compat_sign_extend_branch(word & 0x03fffffc);
	return true;
}

static inline bool rom_compat_make_bl(uint32_t from, uint32_t to, uint32_t *word)
{
	const int64_t displacement = (int64_t)(uint64_t)to - (int64_t)(uint64_t)from;
	if ((from & 3) || (to & 3) || displacement < -0x02000000LL ||
	    displacement > 0x01fffffcLL)
		return false;
	*word = 0x48000001 | ((uint32_t)displacement & 0x03fffffc);
	return true;
}

static inline bool rom_compat_branch_target(uint32_t word, uint32_t pc, uint32_t *target)
{
	const uint32_t opcode = word >> 26;
	int32_t displacement = 0;
	if (opcode == 18) {
		displacement = rom_compat_sign_extend_branch(word & 0x03fffffc);
	} else if (opcode == 16) {
		displacement = (int32_t)(int16_t)(word & 0xfffc);
	} else {
		return false;
	}
	*target = (word & 2) ? (uint32_t)displacement : pc + (uint32_t)displacement;
	return true;
}

static inline bool rom_compat_make_b(uint32_t from, uint32_t to, uint32_t *word)
{
	if (!rom_compat_make_bl(from, to, word))
		return false;
	*word &= ~1u;
	return true;
}

struct RomCompatEeRiserSpace {
	bool input_valid;
	bool found;
	bool ambiguous;
	uint32_t offset;
	uint32_t run_end;
	uint32_t run_size;
	uint32_t safe_candidate_count;

	RomCompatEeRiserSpace()
		: input_valid(false), found(false), ambiguous(false), offset(0),
		  run_end(0), run_size(0), safe_candidate_count(0) {}
};

/* Legacy paravirtual ROMs predate the branch-skipped NOP topology used by the
 * admitted NanoKernel families: TNT and ROM 1.1 instead carry a zero-filled
 * NanoKernel tail covering the historical 0x318000 patch address. Keep this
 * compatibility witness separate from the production resolver so the caller's
 * ROM-family check plus this exact preimage cannot relax NewWorld admission.
 * The caller must additionally require the paravirtual machine profile. */
static inline bool rom_compat_resolve_legacy_paravirtual_riser_space(
	const uint8_t *rom, size_t rom_size, bool legacy_family,
	uint32_t reservation_size, uint32_t *offset)
{
	const uint32_t legacy_offset = 0x318000;
	if (rom == NULL || offset == NULL || !legacy_family ||
	    reservation_size == 0 || (reservation_size & 3) ||
	    legacy_offset > rom_size || reservation_size > rom_size - legacy_offset)
		return false;
	for (uint32_t i = 0; i < reservation_size; ++i) {
		if (rom[legacy_offset + i] != 0)
			return false;
	}
	*offset = legacy_offset;
	return true;
}

/* Resolve scratch space from a reservation the NanoKernel itself branches
 * around.  A NOP run alone is not evidence that bytes are dead: computed
 * dispatch and ordinary fallthrough made the old 0x318000 allocation unsafe.
 * Requiring the immediately preceding relative `b` to target the exact run
 * end establishes the local no-fallthrough contract; rejecting every run with
 * a direct branch target inside prevents a visible entry from being erased.
 * The unique-largest rule makes the choice stable and refuses ties instead of
 * silently changing allocations when a ROM's filler topology changes. */
static inline RomCompatEeRiserSpace rom_compat_resolve_ee_riser_space(
	const uint8_t *rom, size_t rom_size, uint32_t begin, uint32_t end,
	uint32_t reservation_size)
{
	RomCompatEeRiserSpace result;
	if (rom == NULL || (begin & 3) || (end & 3) || (reservation_size & 3) ||
	    reservation_size == 0 || begin >= end || end > rom_size) {
		return result;
	}
	result.input_valid = true;
	uint32_t largest_size = 0;
	uint32_t largest_count = 0;
	for (uint32_t run_begin = begin; run_begin < end;) {
		if (rom_compat_be32(rom + run_begin) != 0x60000000) {
			run_begin += 4;
			continue;
		}
		uint32_t run_end = run_begin + 4;
		while (run_end < end && rom_compat_be32(rom + run_end) == 0x60000000)
			run_end += 4;
		const uint32_t run_size = run_end - run_begin;
		bool safe = run_size >= reservation_size && run_begin >= begin + 4;
		if (safe) {
			const uint32_t around = rom_compat_be32(rom + run_begin - 4);
			uint32_t target = 0;
			safe = (around & 0xfc000003) == 0x48000000 &&
			       rom_compat_branch_target(around, run_begin - 4, &target) &&
			       target == run_end;
		}
		if (safe) {
			for (uint32_t pc = begin; pc < end; pc += 4) {
				uint32_t target = 0;
				if (rom_compat_branch_target(rom_compat_be32(rom + pc), pc, &target) &&
				    target >= run_begin && target < run_end) {
					safe = false;
					break;
				}
			}
		}
		if (safe) {
			++result.safe_candidate_count;
			if (run_size > largest_size) {
				largest_size = run_size;
				largest_count = 1;
				result.offset = run_begin;
				result.run_end = run_end;
				result.run_size = run_size;
			} else if (run_size == largest_size) {
				++largest_count;
			}
		}
		run_begin = run_end;
	}
	result.found = largest_count == 1;
	result.ambiguous = largest_count > 1;
	return result;
}

static inline void rom_compat_error(std::vector<RomCompatError> &errors,
	                                const char *site,
	                                RomCompatErrorCode code,
	                                const std::string &detail)
{
	RomCompatError error;
	error.site = site;
	error.code = code;
	error.detail = detail;
	errors.push_back(error);
}

static inline RomCompatWrite rom_compat_write(const uint8_t *rom,
	                                           uint32_t offset,
	                                           uint32_t size,
	                                           const std::vector<uint8_t> &postimage)
{
	RomCompatWrite write;
	write.offset = offset;
	write.preimage = rom_compat_bytes(rom, offset, size);
	write.postimage = postimage;
	return write;
}

static inline bool rom_compat_range_fits(size_t size, uint32_t offset, uint32_t length)
{
	return offset <= size && length <= size - offset;
}

static inline bool rom_compat_filler_is_free(const uint8_t *rom, size_t rom_size,
	                                          uint32_t offset, uint32_t size)
{
	if (rom == NULL || (size & 3u) != 0 || !rom_compat_range_fits(rom_size, offset, size))
		return false;
	for (uint32_t i = 0; i < size; i += 4) {
		const uint32_t word = rom_compat_be32(rom + offset + i);
		if (word != 0 && word != 0x6b636b63)
			return false;
	}
	return true;
}

static inline RomCompatibilityPlan rom_compat_build_stage2_slice1(
	const uint8_t *rom, size_t rom_size, const RomCompatProfile &profile = RomCompatProfile())
{
	std::vector<RomCompatSite> sites;
	std::vector<RomCompatError> errors;

	if (rom == NULL || rom_size < 0x400000 ||
	    profile.nanokernel_begin >= profile.nanokernel_end ||
	    profile.nanokernel_end > rom_size) {
		rom_compat_error(errors, "input", ROM_COMPAT_INPUT_RANGE,
		                 "decoded ROM/profile does not cover the required 4 MiB image");
		return RomCompatibilityPlan(sites, errors);
	}

	const uint32_t nk_version_word = rom_compat_be32(rom + 0x310004);
	const bool v0213 = nk_version_word == 0x02130009;
	const bool v0221 = nk_version_word == 0x0221000b;

	/* CAFPM: derive the callee from a bounded family schema, then require exactly
	 * two branch-related callers.  v02.13 predates the diagnostic string used by
	 * the later parcels families, so its independently measured entry body is a
	 * separate schema rather than a relaxed marker search. */
	static const uint8_t cafpm_marker[] = {
		'C','o','n','v','e','r','t','i','n','g',' ','P','M','D','T','s',' ',
		't','o',' ','a','r','e','a','s','^','n',0
	};
	static const uint8_t cafpm_prologue[] = {
		0x7e,0x08,0x02,0xa6, 0x7e,0x20,0x00,0x26,
		0x92,0x01,0xfd,0x88, 0x92,0x21,0xfd,0x8c, 0x48,0x00,0x00,0x25
	};
	static const uint8_t cafpm_v0213_entry[] = {
		0x7e,0x08,0x02,0xa6, 0x7e,0x20,0x00,0x26,
		0x92,0x01,0xfd,0xc8, 0x92,0x21,0xfd,0xcc,
		0x39,0x00,0x00,0x90, 0x48,0x00,0x22,0x89
	};
	const std::vector<uint32_t> markers = rom_compat_find_bytes(
		rom, profile.nanokernel_begin, profile.nanokernel_end,
		cafpm_marker, sizeof(cafpm_marker));
	uint32_t cafpm_target = 0;
	const char *cafpm_derivation = NULL;
	if (markers.size() == 1 && markers[0] >= sizeof(cafpm_prologue) &&
	    memcmp(rom + markers[0] - sizeof(cafpm_prologue), cafpm_prologue,
	           sizeof(cafpm_prologue)) == 0) {
		cafpm_target = markers[0] - (uint32_t)sizeof(cafpm_prologue);
		cafpm_derivation = "diagnostic-signature+branch-relation";
	} else if (markers.size() > 1) {
		rom_compat_error(errors, "cafpm-call-pair", ROM_COMPAT_AMBIGUOUS,
		                 "CAFPM diagnostic marker cardinality=" +
		                 rom_compat_hex((uint32_t)markers.size()));
	} else if (!markers.empty()) {
		rom_compat_error(errors, "cafpm-call-pair", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "CAFPM marker has an unknown function prologue");
	} else if (v0213) {
		const std::vector<uint32_t> entries = rom_compat_find_bytes(
			rom, profile.nanokernel_begin, profile.nanokernel_end,
			cafpm_v0213_entry, sizeof(cafpm_v0213_entry));
		if (entries.empty()) {
			rom_compat_error(errors, "cafpm-call-pair", ROM_COMPAT_MISSING,
			                 "v02.13 CAFPM entry schema not found");
		} else if (entries.size() != 1) {
			rom_compat_error(errors, "cafpm-call-pair", ROM_COMPAT_AMBIGUOUS,
			                 "v02.13 CAFPM entry cardinality=" +
			                 rom_compat_hex((uint32_t)entries.size()));
		} else {
			cafpm_target = entries[0];
			cafpm_derivation = "v02.13-entry-schema+branch-relation";
		}
	} else {
		rom_compat_error(errors, "cafpm-call-pair", ROM_COMPAT_MISSING,
		                 "unique CAFPM diagnostic marker not found");
	}
	if (cafpm_target != 0) {
		std::vector<uint32_t> callers;
		for (uint32_t offset = profile.nanokernel_begin;
		     offset + 4 <= profile.nanokernel_end; offset += 4) {
			uint32_t branch_target = 0;
			if (rom_compat_bl_target(rom_compat_be32(rom + offset), offset, &branch_target) &&
			    branch_target == cafpm_target)
				callers.push_back(offset);
		}
		if (callers.empty()) {
			rom_compat_error(errors, "cafpm-call-pair", ROM_COMPAT_MISSING,
			                 "no NanoKernel callers target derived CAFPM entry " +
			                 rom_compat_hex(cafpm_target));
		} else if (callers.size() != 2) {
			rom_compat_error(errors, "cafpm-call-pair", ROM_COMPAT_AMBIGUOUS,
			                 "derived CAFPM caller cardinality=" + rom_compat_hex((uint32_t)callers.size()));
		} else {
			for (size_t i = 0; i < callers.size(); ++i) {
				uint32_t postword = 0;
				std::ostringstream name;
				name << "cafpm-call-" << (i + 1);
				if (!rom_compat_make_bl(callers[i], profile.cafpm_redirect_offset, &postword)) {
					rom_compat_error(errors, name.str().c_str(), ROM_COMPAT_BRANCH_REACH,
					                 "redirect " + rom_compat_hex(profile.cafpm_redirect_offset) +
					                 " is not reachable by relative bl");
					continue;
				}
				RomCompatSite site;
				site.name = name.str();
				site.derivation = cafpm_derivation;
				site.consumer = "patch_nanokernel/CreateAreasFromPageMap redirect";
				site.offset = callers[i];
				site.expected_preimage = rom_compat_bytes(rom, callers[i], 4);
				/* v02.13's second call is immediately dominated by the older
				 * PPC-to-68k handoff rewrite, whose five-word replacement owns
				 * this byte range.  Keep the relationship as a validated no-write
				 * record so the plan remains non-overlapping. */
				if (!(v0213 && i == 1)) {
					std::vector<uint8_t> postimage;
					rom_compat_put_be32(postimage, postword);
					site.writes.push_back(rom_compat_write(
						rom, callers[i], 4, postimage));
				} else {
					site.facts.push_back(RomCompatFact{
						"operation", "dispatch-dominated-no-write"});
				}
				site.facts.push_back(RomCompatFact{"callee", rom_compat_hex(cafpm_target)});
				site.facts.push_back(RomCompatFact{"redirect", rom_compat_hex(profile.cafpm_redirect_offset)});
				sites.push_back(site);
			}
		}
	}

	/* PPC-to-68k tail: wildcard only the measured KDP structure displacement. */
	std::vector<uint32_t> dispatch_matches;
	for (uint32_t offset = profile.nanokernel_begin;
	     offset + 28 <= profile.nanokernel_end; offset += 4) {
		const uint32_t w0 = rom_compat_be32(rom + offset);
		const uint32_t w1 = rom_compat_be32(rom + offset + 4);
		const uint32_t w2 = rom_compat_be32(rom + offset + 8);
		const uint32_t w3 = rom_compat_be32(rom + offset + 12);
		const uint32_t w4 = rom_compat_be32(rom + offset + 16);
		const uint32_t w5 = rom_compat_be32(rom + offset + 20);
		const uint32_t w6 = rom_compat_be32(rom + offset + 24);
		/* `lwz r9,d(r1)` carries a KDP structure displacement that moves with
		 * the build and is wildcarded; the `addi r8,r8,d` displacement selects
		 * the dispatch vector and stays an enumerated measured value, because
		 * wildcarding it would let v02.13's older body -- which has its own
		 * tail/caller schema below -- match this newer sequence. */
		if (w0 == 0x80810648 && w1 == 0x810105a4 &&
		    (w2 & 0xffff0000) == 0x81210000 &&
		    (w3 == 0x390826e8 || w3 == 0x39082574) &&
		    w4 == 0x7d1a03a6 && w5 == 0x7d3b03a6 && w6 == 0x4c000064)
			dispatch_matches.push_back(offset);
	}
	if (dispatch_matches.empty() && v0213) {
		/* v02.13 uses the older mtsprg2/mtsrr0/mtsrr1 routine and a
		 * branch-related caller.  The sealed plan owns the exact same five-word
		 * redirect as the legacy mutator, derived from two independent unique
		 * signatures rather than from the later KDP displacement. */
		static const uint8_t old_tail[] = {
			0x7d,0x92,0x43,0xa6, 0x7d,0x5a,0x03,0xa6,
			0x7d,0x7b,0x03,0xa6
		};
		static const uint8_t caller_anchor[] = {
			0x85,0x13,0x00,0x08, 0x56,0xbf,0x50,0x3e,
			0x63,0xff,0x0c,0x00
		};
		const std::vector<uint32_t> tails = rom_compat_find_bytes(
			rom, profile.nanokernel_begin, profile.nanokernel_end,
			old_tail, sizeof(old_tail));
		const std::vector<uint32_t> anchors = rom_compat_find_bytes(
			rom, profile.nanokernel_begin, profile.nanokernel_end,
			caller_anchor, sizeof(caller_anchor));
		if (tails.size() != 1 || anchors.size() != 1) {
			rom_compat_error(errors, "ppc68k-dispatch-tail",
			                 tails.empty() || anchors.empty() ? ROM_COMPAT_MISSING :
			                 ROM_COMPAT_AMBIGUOUS,
			                 "v02.13 handoff tail/anchor cardinality is not 1/1");
		} else {
			std::vector<uint32_t> callers;
			for (uint32_t pc = anchors[0] + (uint32_t)sizeof(caller_anchor);
			     pc + 4 <= profile.nanokernel_end; pc += 4) {
				const uint32_t branch = rom_compat_be32(rom + pc);
				uint32_t target = 0;
				if ((branch & 0xfc000003) == 0x48000000 &&
				    rom_compat_branch_target(branch, pc, &target) &&
				    target == tails[0])
					callers.push_back(pc);
			}
			if (callers.size() != 1 ||
			    !rom_compat_range_fits(rom_size, callers.empty() ? 0 : callers[0], 20)) {
				rom_compat_error(errors, "ppc68k-dispatch-tail",
				                 callers.empty() ? ROM_COMPAT_MISSING : ROM_COMPAT_AMBIGUOUS,
				                 "v02.13 handoff caller cardinality is not one");
			} else {
				static const uint32_t postwords[] = {
					0x80610634, 0x8081119c, 0x80011184,
					0x7c0903a6, 0x4e800420
				};
				std::vector<uint8_t> post;
				for (size_t i = 0; i < sizeof(postwords) / sizeof(postwords[0]); ++i)
					rom_compat_put_be32(post, postwords[i]);
				RomCompatSite site;
				site.name = "ppc68k-dispatch-tail";
				site.derivation = "v02.13-tail+caller-branch-relation";
				site.consumer = "patch_nanokernel/PPC-to-68k redirect";
				site.offset = callers[0];
				site.expected_preimage = rom_compat_bytes(rom, callers[0], 20);
				site.writes.push_back(rom_compat_write(rom, callers[0], 20, post));
				site.facts.push_back(RomCompatFact{"legacy-tail", rom_compat_hex(tails[0])});
				sites.push_back(site);
			}
		}
	} else if (dispatch_matches.empty()) {
		rom_compat_error(errors, "ppc68k-dispatch-tail", ROM_COMPAT_MISSING,
		                 "semantic KDP-load/mtsrr0/mtsrr1/rfi sequence not found");
	} else if (dispatch_matches.size() != 1) {
		rom_compat_error(errors, "ppc68k-dispatch-tail", ROM_COMPAT_AMBIGUOUS,
		                 "dispatch-tail cardinality=" + rom_compat_hex((uint32_t)dispatch_matches.size()));
	} else {
		const uint32_t offset = dispatch_matches[0];
		const int16_t kdp_displacement = (int16_t)(rom_compat_be32(rom + offset + 8) & 0xffff);
		/* Keep the admitted v02.24/v02.27/v02.28 displacements closed.
		 * A new displacement requires a complete family identity and schema,
		 * not a literal-only expansion of this shared resolver. */
		if (kdp_displacement != (int16_t)-0x964 &&
		    kdp_displacement != (int16_t)-0x944 &&
		    !(v0221 && kdp_displacement == (int16_t)-0x934)) {
			rom_compat_error(errors, "ppc68k-dispatch-tail", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "unrecognized UserModeMSR KDP displacement " +
			                 rom_compat_signed_hex(kdp_displacement));
		} else {
			RomCompatSite site;
			site.name = "ppc68k-dispatch-tail";
			site.derivation = "semantic-instruction-sequence+versioned-KDP-field";
			site.consumer = "patch_nanokernel/PPC-to-68k redirect";
			site.offset = offset;
			site.expected_preimage = rom_compat_bytes(rom, offset, 28);
			std::vector<uint8_t> postimage;
			rom_compat_put_be32(postimage, 0x7d0903a6);
			rom_compat_put_be32(postimage, 0x4e800420);
			rom_compat_put_be32(postimage, 0x60000000);
			site.writes.push_back(rom_compat_write(rom, offset + 16, 12, postimage));
			site.facts.push_back(RomCompatFact{"UserModeMSR-KDP-displacement",
			                                           rom_compat_signed_hex(kdp_displacement)});
			site.facts.push_back(RomCompatFact{"dispatch-vector-displacement",
				rom_compat_signed_hex((int16_t)(rom_compat_be32(rom + offset + 12) & 0xffff))});
			sites.push_back(site);
		}
	}

	/* ADB completion: resolve once; the runtime consumer will later consume this plan value. */
	static const uint8_t adb_completion[] = {
		0x2f,0x30,0x81,0xe2,0x20,0x10,0x00,0x24,0x4e,0x75
	};
	std::vector<uint32_t> adb_matches = rom_compat_find_bytes(
		rom, 0, (uint32_t)rom_size, adb_completion, sizeof(adb_completion));
	if (adb_matches.empty()) {
		rom_compat_error(errors, "adb-native-completion", ROM_COMPAT_MISSING,
		                 "native completion veneer not found");
	} else if (adb_matches.size() != 1) {
		rom_compat_error(errors, "adb-native-completion", ROM_COMPAT_AMBIGUOUS,
		                 "native completion veneer cardinality=" + rom_compat_hex((uint32_t)adb_matches.size()));
	} else {
		RomCompatSite site;
		site.name = "adb-native-completion";
		site.derivation = "unique-68k-signature";
		site.consumer = "PatchROM publication -> main_unix native request arm";
		site.offset = adb_matches[0];
		site.expected_preimage = rom_compat_bytes(rom, site.offset, sizeof(adb_completion));
		site.facts.push_back(RomCompatFact{"operation", "publish-only"});
		site.publications.push_back(RomCompatPublication{
			"adb-native-completion-proc",
			profile.rom_guest_base + site.offset});
		sites.push_back(site);
	}

	/* ADB HLE callback destination: validate the explicit current allocation recipe. */
	const auto adb_stub = AdbHleCallbackBytes(profile.cuda_active_receive);
	const uint32_t adb_reservation_rounded =
		(profile.adb_callback_reservation + 3u) & ~3u;
	if (profile.adb_callback_reservation > UINT32_MAX - 3u ||
	    profile.adb_callback_offset > rom_size ||
	    adb_reservation_rounded > rom_size - profile.adb_callback_offset ||
	    profile.adb_callback_reservation < adb_stub.size()) {
		rom_compat_error(errors, "adb-hle-callback-space", ROM_COMPAT_INPUT_RANGE,
		                 "callback allocation lies outside the decoded image");
	} else {
		if (!rom_compat_filler_is_free(rom, rom_size, profile.adb_callback_offset,
		                               adb_reservation_rounded)) {
			rom_compat_error(errors, "adb-hle-callback-space", ROM_COMPAT_PREIMAGE,
			                 "reservation is not zero/kckc filler");
		} else {
			RomCompatSite site;
			site.name = "adb-hle-callback-space";
			site.derivation = "profile-allocation+filler-validation";
			site.consumer = "patch_68k/ADB HLE completion adapter";
			site.offset = profile.adb_callback_offset;
			site.reservation_size = adb_reservation_rounded;
			site.expected_preimage = rom_compat_bytes(
				rom, site.offset, adb_reservation_rounded);
			std::vector<uint8_t> postimage = adb_stub;
			site.writes.push_back(rom_compat_write(
				rom, site.offset, adb_stub.size(), postimage));
			site.facts.push_back(RomCompatFact{"reservation-bytes",
			                                           rom_compat_hex(profile.adb_callback_reservation)});
			site.publications.push_back(RomCompatPublication{
				"adb-hle-completion-proc",
				profile.rom_guest_base + profile.adb_callback_offset});
			sites.push_back(site);
		}
	}

	return RomCompatibilityPlan(sites, errors);
}

struct RomCompatPlannedRange {
	std::string name;
	std::string address_space;
	uint32_t begin;
	uint32_t size;
};

static inline void rom_compat_validate_overlaps(const std::vector<RomCompatSite> &sites,
	                                             std::vector<RomCompatError> &errors)
{
	std::vector<RomCompatPlannedRange> ranges;
	for (size_t i = 0; i < sites.size(); ++i) {
		const RomCompatSite &site = sites[i];
		if (site.reservation_size != 0) {
			const uint64_t reservation_end =
				(uint64_t)site.offset + site.reservation_size;
			for (size_t j = 0; j < site.writes.size(); ++j) {
				const uint64_t write_end = (uint64_t)site.writes[j].offset +
				                           site.writes[j].postimage.size();
				if (site.writes[j].offset < site.offset || write_end > reservation_end) {
					rom_compat_error(errors, site.name.c_str(), ROM_COMPAT_INPUT_RANGE,
					                 "attached write escapes its owning reservation");
				}
			}
			ranges.push_back(RomCompatPlannedRange{
				site.name, site.address_space, site.offset, site.reservation_size});
			continue;
		}
		for (size_t j = 0; j < site.writes.size(); ++j) {
			std::ostringstream name;
			name << site.name << "/write-" << (j + 1);
			ranges.push_back(RomCompatPlannedRange{
				name.str(), site.address_space, site.writes[j].offset,
				(uint32_t)site.writes[j].postimage.size()});
		}
	}

	for (size_t i = 0; i < ranges.size(); ++i) {
		const uint64_t i_end = (uint64_t)ranges[i].begin + ranges[i].size;
		for (size_t j = i + 1; j < ranges.size(); ++j) {
			if (ranges[i].address_space != ranges[j].address_space)
				continue;
			const uint64_t j_end = (uint64_t)ranges[j].begin + ranges[j].size;
			if ((uint64_t)ranges[i].begin < j_end && (uint64_t)ranges[j].begin < i_end) {
				rom_compat_error(errors, "whole-plan", ROM_COMPAT_OVERLAP,
				                 ranges[i].address_space + " ranges " + ranges[i].name +
				                 " and " + ranges[j].name + " overlap");
			}
		}
	}
}

/*
 * Collect the complete non-ROM output of the four modeled mutators.  The
 * publications live on the exact sites that derived them, while this seam
 * requires one and only one value for every runtime consumer.  Refusal leaves
 * the manifest incomplete, preserving the private transaction's all-or-nothing
 * contract across both bytes and host-side state.
 */
inline RomCompatRuntimePublicationValidation rom_compat_validate_runtime_publications(
	const std::vector<RomCompatSite> &sites, const RomCompatProfile &profile,
	std::vector<RomCompatError> &errors)
{
	const RomCompatSite *callback = NULL;
	const RomCompatSite *native_completion = NULL;
	const RomCompatSite *tail = NULL;
	const RomCompatSite *riser = NULL;
	for (size_t i = 0; i < sites.size(); ++i) {
		if (sites[i].name == "adb-hle-callback-space")
			callback = &sites[i];
		else if (sites[i].name == "adb-native-completion")
			native_completion = &sites[i];
		else if (sites[i].name == "nk-trap-return-tail")
			tail = &sites[i];
		else if (sites[i].name == "nk-ee-riser-space")
			riser = &sites[i];
	}

	if (callback == NULL || native_completion == NULL || tail == NULL || riser == NULL) {
		rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_MISSING,
		                 "runtime publication source site is absent");
		return RomCompatRuntimePublicationValidation();
	}

	uint32_t via_int2 = 0;
	bool have_via_int2 = false;
	bool via_int2_owner_valid = false;
	for (size_t i = 0; i < sites.size(); ++i) {
		for (size_t j = 0; j < sites[i].publications.size(); ++j) {
			const RomCompatPublication &publication = sites[i].publications[j];
			if (publication.name == "source-via-int2-offset") {
				if (have_via_int2) {
					rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_AMBIGUOUS,
					                 "source-via-int2-offset publication is duplicated");
				} else {
					via_int2 = publication.value;
					have_via_int2 = true;
					via_int2_owner_valid = sites[i].name == "patch68k-via-interrupt-policy";
				}
			}
		}
	}
	if (!have_via_int2) {
		rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_MISSING,
		                 "source-via-int2-offset publication is absent");
		return RomCompatRuntimePublicationValidation();
	}
	if (!via_int2_owner_valid) {
		rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "source-via-int2-offset publication has the wrong owner site");
		return RomCompatRuntimePublicationValidation();
	}

	struct ExpectedPublication {
		const char *name;
		const char *owner;
		uint32_t value;
	};
	const ExpectedPublication expected[] = {
		{"adb-hle-completion-proc", "adb-hle-callback-space",
		 profile.rom_guest_base + callback->offset},
		{"adb-native-completion-proc", "adb-native-completion",
		 profile.rom_guest_base + native_completion->offset},
		{"guest-ticks-instruction-r24", "patch68k-via-interrupt-policy",
		 profile.rom_guest_base + via_int2 + 10},
		{"exc-riser-armed", "nk-ee-riser-space", profile.ee_riser_enabled ? 1u : 0u},
		{"exc-riser-stub-base", "nk-ee-riser-space", profile.rom_guest_base + riser->offset},
		{"exc-riser-stub-end", "nk-ee-riser-space",
		 profile.rom_guest_base + riser->offset + riser->reservation_size},
		{"exc-riser-reload-start", "nk-trap-return-tail",
		 profile.rom_guest_base + tail->offset + 12},
		{"exc-riser-reload-end", "nk-trap-return-tail",
		 profile.rom_guest_base + tail->offset +
		 (uint32_t)tail->expected_preimage.size()},
		{"sony-driver-offset", "patch68k-sony-driver-policy", 0}
	};
	uint32_t values[sizeof(expected) / sizeof(expected[0])] = {0};
	bool owner_valid[sizeof(expected) / sizeof(expected[0])] = {false};
	bool valid = true;
	for (size_t e = 0; e < sizeof(expected) / sizeof(expected[0]); ++e) {
		size_t matches = 0;
		for (size_t i = 0; i < sites.size(); ++i) {
			for (size_t j = 0; j < sites[i].publications.size(); ++j) {
				const RomCompatPublication &publication = sites[i].publications[j];
				if (publication.name != expected[e].name)
					continue;
				++matches;
				values[e] = publication.value;
				owner_valid[e] = sites[i].name == expected[e].owner;
			}
		}
		if (matches == 0) {
			rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_MISSING,
			                 std::string(expected[e].name) + " publication is absent");
			valid = false;
		} else if (matches != 1) {
			rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_AMBIGUOUS,
			                 std::string(expected[e].name) + " publication is duplicated");
			valid = false;
		} else if (!owner_valid[e]) {
			rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 std::string(expected[e].name) + " publication has the wrong owner site");
			valid = false;
		} else if (values[e] != expected[e].value) {
			rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 std::string(expected[e].name) + " disagrees with its source site");
			valid = false;
		}
	}

	size_t publication_count = 0;
	for (size_t i = 0; i < sites.size(); ++i)
		publication_count += sites[i].publications.size();
	if (publication_count != sizeof(expected) / sizeof(expected[0]) + 1) {
		rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "runtime publication set contains an unrecognized or missing entry");
		valid = false;
	}
	if (!valid)
		return RomCompatRuntimePublicationValidation();

	return RomCompatRuntimePublicationValidation(RomCompatRuntimeValues(
		values[0], values[1], values[2], values[3], values[4], values[5],
		values[6], values[7], values[8]));
}

inline RomCompatRuntimeManifest rom_compat_collect_runtime_manifest(
	const RomCompatibilityPlan &plan, const RomCompatProfile &profile,
	std::vector<RomCompatError> &errors)
{
	if (!plan.trusted_for_private_apply() || !plan.complete() ||
	    strcmp(plan.coverage(), "stage2-slice6") != 0) {
		rom_compat_error(errors, "runtime-manifest", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "runtime publications require a complete sealed Slice 6 plan");
		return RomCompatRuntimeManifest();
	}
	const RomCompatRuntimePublicationValidation validation =
		rom_compat_validate_runtime_publications(plan.sites(), profile, errors);
	if (!validation.valid())
		return RomCompatRuntimeManifest();
	const RomCompatRuntimeValues &values = validation.values();
	return RomCompatRuntimeManifest(
		values.adb_hle_completion_proc(), values.adb_native_completion_proc(),
		values.guest_ticks_instruction_r24(),
		values.exc_riser_armed(), values.exc_riser_stub_base(),
		values.exc_riser_stub_end(), values.exc_riser_reload_start(),
		values.exc_riser_reload_end(), values.sony_driver_offset());
}

inline RomCompatPrivateImageResult rom_compat_apply_private_image(
	const RomCompatibilityPlan &plan, const uint8_t *source, size_t source_size,
	const uint8_t *rom_container, size_t rom_container_size,
	const RomCompatProfile &profile)
{
	std::vector<RomCompatError> errors;
	std::vector<RomCompatPlannedRange> writes;
	RomCompatRuntimeManifest runtime_manifest;

	if (source == NULL || source_size != 0x400000) {
		rom_compat_error(errors, "private-apply", ROM_COMPAT_INPUT_RANGE,
		                 "transaction requires one decoded 4 MiB ROM source");
	}
	if (!plan.complete()) {
		rom_compat_error(errors, "private-apply", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "compatibility plan is incomplete");
	}
	if (strcmp(plan.coverage(), "stage2-slice6") != 0 ||
	    plan.required_site_count() != rom_compat_slice6_required_sites().size()) {
		rom_compat_error(errors, "private-apply", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "transaction requires the complete stage2-slice6 plan");
	}
	if (!plan.trusted_for_private_apply()) {
		rom_compat_error(errors, "private-apply", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "plan was not sealed by the stage2-slice6 builder");
	} else if (source != NULL && source_size == 0x400000 &&
	           (plan.decoded_source_snapshot().size() != source_size ||
	            memcmp(source, &plan.decoded_source_snapshot()[0], source_size) != 0)) {
		rom_compat_error(errors, "private-apply", ROM_COMPAT_PREIMAGE,
		                 "decoded ROM differs from the complete planned source image");
	}
	if (plan.trusted_for_private_apply()) {
		if (rom_container == NULL ||
		    plan.rom_container_snapshot().size() != rom_container_size) {
			rom_compat_error(errors, "private-apply-context", ROM_COMPAT_INPUT_RANGE,
			                 "ROM container differs in presence or size from planning");
		} else if (rom_container_size != 0 &&
		           memcmp(rom_container, &plan.rom_container_snapshot()[0],
		                  rom_container_size) != 0) {
			rom_compat_error(errors, "private-apply-context", ROM_COMPAT_PREIMAGE,
			                 "ROM container bytes changed after planning");
		}
		if (!rom_compat_profiles_equal(plan.profile_snapshot(), profile)) {
			rom_compat_error(errors, "private-apply-context", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "compatibility profile changed after planning");
		}
	}

	if (source != NULL) {
		for (size_t i = 0; i < plan.sites().size(); ++i) {
			const RomCompatSite &site = plan.sites()[i];
			if (site.address_space != "decoded-rom" && site.address_space != "high-memory-mirror") {
				if (!site.writes.empty()) {
					rom_compat_error(errors, site.name.c_str(), ROM_COMPAT_SCHEMA_UNKNOWN,
					                 "private decoded-ROM transaction cannot apply writes in " +
					                 site.address_space);
				}
				continue;
			}

			if (site.address_space == "high-memory-mirror" &&
			    (site.offset < 0x400000 || site.offset >= 0x500000)) {
				rom_compat_error(errors, site.name.c_str(), ROM_COMPAT_INPUT_RANGE,
				                 "high-memory-mirror site offset escapes 0x400000..0x500000 allocation");
				continue;
			}

			const size_t check_space_size = (site.address_space == "high-memory-mirror") ? 0x500000 : source_size;

			if (!site.expected_preimage.empty()) {
				const uint8_t *preimage_ptr = (site.address_space == "high-memory-mirror") ?
					(source + (site.offset - 0x100000)) : (source + site.offset);
				if (site.expected_preimage.size() > UINT32_MAX ||
				    !rom_compat_range_fits(check_space_size, site.offset,
				                           (uint32_t)site.expected_preimage.size())) {
					rom_compat_error(errors, site.name.c_str(), ROM_COMPAT_INPUT_RANGE,
					                 "site validation span escapes its address space");
				} else if (memcmp(preimage_ptr, &site.expected_preimage[0],
				                  site.expected_preimage.size()) != 0) {
					rom_compat_error(errors, site.name.c_str(), ROM_COMPAT_PREIMAGE,
					                 "site validation preimage changed after planning");
				}
			}

			const uint64_t reservation_end =
				(uint64_t)site.offset + site.reservation_size;
			for (size_t j = 0; j < site.writes.size(); ++j) {
				const RomCompatWrite &write = site.writes[j];
				std::ostringstream write_name;
				write_name << site.name << "/write-" << (j + 1);
				if (write.preimage.empty() || write.preimage.size() > UINT32_MAX ||
				    write.preimage.size() != write.postimage.size()) {
					rom_compat_error(errors, write_name.str().c_str(),
					                 ROM_COMPAT_SCHEMA_UNKNOWN,
					                 "write requires equal non-empty preimage and postimage");
					continue;
				}
				if (site.address_space == "high-memory-mirror" &&
				    (write.offset < 0x400000 || write.offset >= 0x500000)) {
					rom_compat_error(errors, write_name.str().c_str(), ROM_COMPAT_INPUT_RANGE,
					                 "high-memory-mirror write offset escapes 0x400000..0x500000 allocation");
					continue;
				}
				if (!rom_compat_range_fits(check_space_size, write.offset,
				                           (uint32_t)write.preimage.size())) {
					rom_compat_error(errors, write_name.str().c_str(),
					                 ROM_COMPAT_INPUT_RANGE,
					                 "write escapes its address space");
					continue;
				}
				if (site.reservation_size != 0 &&
				    (write.offset < site.offset ||
				     (uint64_t)write.offset + write.postimage.size() > reservation_end)) {
					rom_compat_error(errors, write_name.str().c_str(),
					                 ROM_COMPAT_INPUT_RANGE,
					                 "write escapes its owning reservation");
				}
				const uint8_t *write_preimage_ptr = (site.address_space == "high-memory-mirror") ?
					(source + (write.offset - 0x100000)) : (source + write.offset);
				if (memcmp(write_preimage_ptr, &write.preimage[0],
				           write.preimage.size()) != 0) {
					rom_compat_error(errors, write_name.str().c_str(), ROM_COMPAT_PREIMAGE,
					                 "write preimage changed after planning");
				}
				writes.push_back(RomCompatPlannedRange{
					write_name.str(), site.address_space, write.offset,
					(uint32_t)write.postimage.size()});
			}
		}
	}

	/* Recheck both reservation ownership and concrete write/write overlap. */
	rom_compat_validate_overlaps(plan.sites(), errors);
	for (size_t i = 0; i < writes.size(); ++i) {
		const uint64_t i_end = (uint64_t)writes[i].begin + writes[i].size;
		for (size_t j = i + 1; j < writes.size(); ++j) {
			const uint64_t j_end = (uint64_t)writes[j].begin + writes[j].size;
			if (writes[i].address_space == writes[j].address_space &&
			    (uint64_t)writes[i].begin < j_end &&
			    (uint64_t)writes[j].begin < i_end) {
				rom_compat_error(errors, "private-apply", ROM_COMPAT_OVERLAP,
				                 "writes " + writes[i].name + " and " +
				                 writes[j].name + " overlap");
			}
		}
	}

	if (plan.trusted_for_private_apply() && plan.complete())
		runtime_manifest = rom_compat_collect_runtime_manifest(plan, profile, errors);

	if (!errors.empty())
		return RomCompatPrivateImageResult(
			std::vector<uint8_t>(), std::move(errors), 0);

	std::vector<uint8_t> image(0x500000, 0); // 5 MiB ROM_AREA_SIZE
	size_t applied_write_count = 0;

	// 1. Populate primary decoded-rom (0..0x400000)
	memcpy(&image[0], source, 0x400000);

	// 2. Apply all decoded-rom plan writes
	for (size_t i = 0; i < plan.sites().size(); ++i) {
		const RomCompatSite &site = plan.sites()[i];
		if (site.address_space == "decoded-rom") {
			for (size_t j = 0; j < site.writes.size(); ++j) {
				const RomCompatWrite &write = site.writes[j];
				memcpy(&image[write.offset], &write.postimage[0], write.postimage.size());
				++applied_write_count;
			}
		}
	}

	// 3. Copy 1 MiB mirror from patched decoded-rom space (0x300000..0x400000 -> 0x400000..0x500000)
	memcpy(&image[0x400000], &image[0x300000], 0x100000);

	// 4. Apply all high-memory-mirror plan writes
	for (size_t i = 0; i < plan.sites().size(); ++i) {
		const RomCompatSite &site = plan.sites()[i];
		if (site.address_space == "high-memory-mirror") {
			for (size_t j = 0; j < site.writes.size(); ++j) {
				const RomCompatWrite &write = site.writes[j];
				memcpy(&image[write.offset], &write.postimage[0], write.postimage.size());
				++applied_write_count;
			}
		}
	}

	// 5. Verify mirror integrity FNV-1a-64 checksum against plan
	if (plan.trusted_for_private_apply()) {
		if (plan.expected_high_memory_mirror_fnv1a64() == 0) {
			rom_compat_error(errors, "high-memory-mirror", ROM_COMPAT_CHECKSUM,
			                 "plan missing required high-memory mirror FNV-1a-64 hash");
			return RomCompatPrivateImageResult(
				std::vector<uint8_t>(), std::move(errors), 0);
		}
		const uint64_t mirror_hash = rom_compat_fnv1a64(&image[0x400000], 0x100000);
		if (mirror_hash != plan.expected_high_memory_mirror_fnv1a64()) {
			rom_compat_error(errors, "high-memory-mirror", ROM_COMPAT_CHECKSUM,
			                 "mirror content FNV-1a-64 hash mismatch against plan");
			return RomCompatPrivateImageResult(
				std::vector<uint8_t>(), std::move(errors), 0);
		}
	}

	return RomCompatPrivateImageResult(
		std::move(image), std::move(errors), applied_write_count, runtime_manifest);
}

struct RomCompatElfCandidate {
	uint32_t container_offset;
	TrampImage image;
};

static inline RomCompatibilityPlan rom_compat_build_stage2_slice2(
	const uint8_t *rom, size_t rom_size,
	const uint8_t *rom_container, size_t rom_container_size,
	const RomCompatProfile &profile = RomCompatProfile())
{
	const RomCompatibilityPlan slice1 =
		rom_compat_build_stage2_slice1(rom, rom_size, profile);
	std::vector<RomCompatSite> sites(slice1.sites().begin(), slice1.sites().end());
	std::vector<RomCompatError> errors(slice1.errors().begin(), slice1.errors().end());

	/* Active acceptance-path scratch allocations.  The validation span can be
	 * larger than the bytes currently written; overlap uses the occupied span. */
	size_t required_allocation_count = 0;
	const RomCompatAllocationGeometry *required_allocations =
		rom_compat_required_allocation_geometries(&required_allocation_count);
	for (size_t i = 0; i < required_allocation_count; ++i) {
		size_t matches = 0;
		for (size_t j = 0; j < profile.active_allocations.size(); ++j) {
			if (profile.active_allocations[j].name == required_allocations[i].name)
				++matches;
		}
		if (matches == 0) {
			rom_compat_error(errors, required_allocations[i].name, ROM_COMPAT_MISSING,
			                 "required allocation recipe is absent from the profile");
		} else if (matches != 1) {
			rom_compat_error(errors, required_allocations[i].name, ROM_COMPAT_AMBIGUOUS,
			                 "required allocation recipe occurs more than once");
		}
	}
	for (size_t i = 0; i < profile.active_allocations.size(); ++i) {
		const RomCompatAllocationRecipe &recipe = profile.active_allocations[i];
		uint32_t expected_validation_size = 0;
		uint32_t expected_reservation_size = 0;
		if (!rom_compat_required_allocation_geometry(
		        recipe.name, &expected_validation_size, &expected_reservation_size)) {
			rom_compat_error(errors, "allocation-manifest", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "unknown active allocation recipe " + recipe.name);
			continue;
		}
		if (recipe.validation_size != expected_validation_size ||
		    recipe.reservation_size != expected_reservation_size) {
			rom_compat_error(errors, recipe.name.c_str(), ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "allocation geometry does not match the measured writer footprint");
			continue;
		}
		if (recipe.validation_size == 0 || (recipe.validation_size & 3u) != 0 ||
		    recipe.reservation_size == 0 ||
		    recipe.reservation_size > recipe.validation_size ||
		    !rom_compat_range_fits(rom_size, recipe.offset, recipe.validation_size)) {
			rom_compat_error(errors, recipe.name.c_str(), ROM_COMPAT_INPUT_RANGE,
			                 "allocation recipe lies outside the decoded ROM");
			continue;
		}
		if (!rom_compat_filler_is_free(rom, rom_size, recipe.offset,
		                               recipe.validation_size)) {
			rom_compat_error(errors, recipe.name.c_str(), ROM_COMPAT_PREIMAGE,
			                 "allocation validation span is not zero/kckc filler");
			continue;
		}
		RomCompatSite site;
		site.name = recipe.name;
		site.derivation = "profile-allocation+filler-validation";
		site.consumer = recipe.consumer;
		site.offset = recipe.offset;
		site.expected_preimage = rom_compat_bytes(
			rom, recipe.offset, recipe.validation_size);
		site.reservation_size = recipe.reservation_size;
		site.facts.push_back(RomCompatFact{
			"validation-bytes", rom_compat_hex(recipe.validation_size)});
		site.facts.push_back(RomCompatFact{
			"reservation-bytes", rom_compat_hex(recipe.reservation_size)});
		sites.push_back(site);
	}

	/* Locate every generically valid ELF in the configured ROM container. */
	std::vector<RomCompatElfCandidate> elf_candidates;
	size_t elf_magic_count = 0;
	if (rom_container != NULL && rom_container_size >= 52) {
		for (size_t offset = 0; offset + 52 <= rom_container_size; ++offset) {
			if (rom_container[offset] != 0x7f || rom_container[offset + 1] != 'E' ||
			    rom_container[offset + 2] != 'L' || rom_container[offset + 3] != 'F')
				continue;
			++elf_magic_count;
			if (offset > UINT32_MAX)
				continue;
			TrampImage image;
			char parse_error[160] = {0};
			if (tramp_parse_elf(rom_container + offset, rom_container_size - offset,
			                    &image, parse_error, sizeof(parse_error)) == 0) {
				RomCompatElfCandidate candidate;
				candidate.container_offset = (uint32_t)offset;
				candidate.image = image;
				elf_candidates.push_back(candidate);
			}
		}
	}

	if (elf_candidates.empty()) {
		rom_compat_error(errors, "trampoline-elf", elf_magic_count == 0 ?
		                 ROM_COMPAT_MISSING : ROM_COMPAT_SCHEMA_UNKNOWN,
		                 elf_magic_count == 0 ? "no ELF candidate in ROM container" :
		                 "ELF magic found, but no valid 32-bit big-endian PPC executable parsed");
	} else if (elf_candidates.size() != 1) {
		rom_compat_error(errors, "trampoline-elf", ROM_COMPAT_AMBIGUOUS,
		                 "valid ELF candidate cardinality=" +
		                 rom_compat_hex((uint32_t)elf_candidates.size()));
	} else {
		const RomCompatElfCandidate &candidate = elf_candidates[0];
		const TrampImage &image = candidate.image;
		const TrampSeg *data = NULL;
		const TrampSeg *exec = NULL;
		for (int i = 0; i < image.n_seg; ++i) {
			if (image.seg[i].flags == 6)
				data = &image.seg[i];
			else if (image.seg[i].flags == 5)
				exec = &image.seg[i];
		}

		const uint32_t nk_version_word =
			rom != NULL && rom_compat_range_fits(rom_size, 0x310004, 4) ?
				rom_compat_be32(rom + 0x310004) : 0;
		const bool current_data_schema = data != NULL && data->off == 0x00010400 &&
			data->vaddr == 0x00100000 &&
			((data->filesz == 0x00006bc0 && data->memsz == 0x00019920) ||
			 (data->filesz == 0x00006c08 && data->memsz == 0x00019968));
		const bool current_exec_schema = exec != NULL && exec->off == 0x00000100 &&
			exec->vaddr == 0x00200000 &&
			exec->filesz == 0x00010260 && exec->memsz == 0x00010260;
		const bool current_nk_schema =
			(data != NULL && data->filesz == 0x00006bc0 &&
			 (nk_version_word == 0x0224000c || nk_version_word == 0x0227000c)) ||
			(data != NULL && data->filesz == 0x00006c08 &&
			 nk_version_word == 0x0228000c);
		const bool current_schema = current_data_schema && current_exec_schema &&
			current_nk_schema && image.entry == 0x0020f078;
		const bool v0213_data_schema = data != NULL && data->off == 0x0000cf00 &&
			data->vaddr == 0x00100000 && data->filesz == 0x00005438 &&
			data->memsz == 0x000164e8;
		const bool v0213_exec_schema = exec != NULL && exec->off == 0x00000100 &&
			exec->vaddr == 0x00200000 && exec->filesz == 0x0000cd78 &&
			exec->memsz == 0x0000cd78;
		/* Unlike the three already-admitted families, this newly modeled geometry
		 * is coupled to the independently decoded NanoKernel word immediately.  A
		 * nearby container or header label cannot borrow the v02.13 schema. */
		const bool v0213_schema = nk_version_word == 0x02130009 &&
			v0213_data_schema && v0213_exec_schema && image.entry == 0x0020bd38;
		/* Mac OS 9.1's Trampoline is its own component build: the segments are
		 * laid out in the opposite file order to the v02.2x cohort (exec first
		 * at 0x100, data after it at 0xe100) and both are a different size, so
		 * no other family's geometry can borrow this row.  Like v02.13 it is
		 * bound to the independently decoded NanoKernel word immediately. */
		const bool v0221_data_schema = data != NULL && data->off == 0x0000e100 &&
			data->vaddr == 0x00100000 && data->filesz == 0x00005bd8 &&
			data->memsz == 0x00017200;
		const bool v0221_exec_schema = exec != NULL && exec->off == 0x00000100 &&
			exec->vaddr == 0x00200000 && exec->filesz == 0x0000dfd8 &&
			exec->memsz == 0x0000dfd8;
		const bool v0221_schema = nk_version_word == 0x0221000b &&
			v0221_data_schema && v0221_exec_schema && image.entry == 0x0020cf6c;
		if (image.n_seg != 2 ||
		    (!current_schema && !v0213_schema && !v0221_schema)) {
			rom_compat_error(errors, "trampoline-elf", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "PT_LOAD geometry, entry, and NanoKernel word do not form a measured v02.13/v02.21/v02.24/v02.27/v02.28 schema");
		} else {
			const uint32_t expected_launch_r2 =
				v0213_schema ? 0x00100194 : TRAMP_LAUNCH_R2;
			const uint32_t entry_delta = image.entry - exec->vaddr;
			const uint64_t entry_file = (uint64_t)candidate.container_offset +
			                            exec->off + entry_delta;
			static const uint32_t entry_words[] = {
				0x7d6802a6, 0x48000009, 0, 0x7c4802a6, 0x80420000, 0x8022fffc
			};
			bool entry_file_backed = entry_delta <= exec->filesz &&
				24 <= exec->filesz - entry_delta &&
				entry_file <= UINT32_MAX && entry_file + 24 <= rom_container_size;
			uint32_t launch_r2 = 0;
			uint32_t initial_r1 = 0;
			bool entry_stub_valid = false;
			bool launch_r2_valid = false;
			const uint32_t r2_backing_delta = expected_launch_r2 - 4u - data->vaddr;
			const uint64_t r2_backing_file = (uint64_t)candidate.container_offset +
			                                 data->off + r2_backing_delta;
			const bool r2_backing_file_backed =
				expected_launch_r2 >= data->vaddr + 4u &&
				r2_backing_delta <= data->filesz &&
				4u <= data->filesz - r2_backing_delta &&
				r2_backing_file <= UINT32_MAX &&
				r2_backing_file + 4u <= rom_container_size;
			if (entry_file_backed) {
				const uint8_t *entry = rom_container + (size_t)entry_file;
				launch_r2 = rom_compat_be32(entry + 8);
				entry_stub_valid = rom_compat_be32(entry + 0) == entry_words[0] &&
				                   rom_compat_be32(entry + 4) == entry_words[1] &&
				                   rom_compat_be32(entry + 12) == entry_words[3] &&
				                   rom_compat_be32(entry + 16) == entry_words[4] &&
				                   rom_compat_be32(entry + 20) == entry_words[5];
				launch_r2_valid = launch_r2 == expected_launch_r2;
			}
			if (r2_backing_file_backed)
				initial_r1 = rom_compat_be32(rom_container + (size_t)r2_backing_file);
			const uint32_t expected_initial_r1 = v0213_schema ? 0x00105448 :
				(v0221_schema ? 0x00105e08 :
				 (data->filesz == 0x6bc0 ? 0x00107030 : 0x00107078));
			const bool initial_r1_valid = r2_backing_file_backed &&
				initial_r1 == expected_initial_r1 &&
				initial_r1 >= data->vaddr && initial_r1 < data->vaddr + data->memsz;
			if (!entry_file_backed || !entry_stub_valid || !launch_r2_valid ||
			    !r2_backing_file_backed || !initial_r1_valid) {
				std::string detail = !entry_file_backed ?
					"ELF entry is not file-backed by the executable PT_LOAD" :
					!entry_stub_valid ? "entry PIC/R2-load instruction schema is not recognized" :
					!launch_r2_valid ? "derived launch R2 " + rom_compat_hex(launch_r2) +
					" does not match measured launch ABI " +
					rom_compat_hex(expected_launch_r2) :
					!r2_backing_file_backed ? "launch R2 backing word is not file-backed" :
					"initial R1 " + rom_compat_hex(initial_r1) +
					" does not match the measured component schema";
				rom_compat_error(errors, "trampoline-entry", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 detail);
			} else {
				/* The relocated 68k emulator is part of this same versioned component.
				 * Resolve the two mid-block EmulOp bridge PCs from exact PPC instruction
				 * schemas instead of leaving the runtime pinned to the v02.27 layout. */
				static const uint8_t raise_schema[] = {
					0x7c,0xa8,0x03,0xa6, 0x38,0xc0,0x00,0x10,
					0x4e,0x80,0x00,0x21, 0x60,0x00,0x00,0x00,
					0x7c,0xa8,0x03,0xa6, 0x38,0xc0,0x00,0x2c,
					0x4e,0x80,0x00,0x21, 0x60,0x00,0x00,0x00,
					0x80,0xbf,0x08,0x04, 0x7c,0xa8,0x03,0xa6,
					0x38,0xc0,0x00,0x28, 0x4e,0x80,0x00,0x21};
				static const uint8_t loop_schema[] = {
					0x7c,0x08,0x01,0x20, 0x7c,0x01,0x03,0xa6,
					0xab,0x78,0x00,0x00, 0x53,0x7d,0x1b,0x78,
					0x7f,0xa9,0x03,0xa6, 0xaf,0x78,0x00,0x02,
					0x4e,0x80,0x04,0x20};
				const std::vector<uint32_t> raise_matches = rom_compat_find_bytes(
					rom, 0x360000, 0x380000, raise_schema, sizeof(raise_schema));
				const std::vector<uint32_t> loop_matches = rom_compat_find_bytes(
					rom, 0x360000, 0x380000, loop_schema, sizeof(loop_schema));
				const bool raise_valid = raise_matches.size() == 1;
				const bool loop_valid = loop_matches.size() == 1;
				if (!raise_valid)
					rom_compat_error(errors, "trampoline-emulop-bridge",
						raise_matches.empty() ? ROM_COMPAT_MISSING : ROM_COMPAT_AMBIGUOUS,
						"F-line vector-11 raise schema cardinality=" +
						rom_compat_hex((uint32_t)raise_matches.size()));
				if (!loop_valid)
					rom_compat_error(errors, "trampoline-emulop-bridge",
						loop_matches.empty() ? ROM_COMPAT_MISSING : ROM_COMPAT_AMBIGUOUS,
						"68k dispatch loop-top schema cardinality=" +
						rom_compat_hex((uint32_t)loop_matches.size()));
				RomCompatSite elf_site;
				elf_site.name = "trampoline-elf";
				elf_site.derivation = "unique-container-ELF+versioned-component-schema";
				elf_site.consumer = "Trampoline loader/component pairing";
				elf_site.address_space = "rom-container";
				elf_site.offset = candidate.container_offset;
				elf_site.expected_preimage = rom_compat_bytes(
					rom_container, candidate.container_offset, 52);
				elf_site.facts.push_back(RomCompatFact{
					"schema", v0213_schema ? "v02.13" :
						(v0221_schema ? "v02.21" :
						 (data->filesz == 0x6bc0 ? "v02.24/v02.27" : "v02.28"))});
				if (raise_valid && loop_valid) {
					elf_site.facts.push_back(RomCompatFact{
						"emulop-raise-decoded", rom_compat_hex(raise_matches[0] + 20)});
					elf_site.facts.push_back(RomCompatFact{
						"emulop-loop-decoded", rom_compat_hex(loop_matches[0] + 8)});
				}
				sites.push_back(elf_site);

				RomCompatSite entry_site;
				entry_site.name = "trampoline-entry";
				entry_site.derivation = "ELF-entry+validated-PIC-stub";
				entry_site.consumer = "Trampoline launch PC/R2";
				entry_site.address_space = "guest-ram";
				entry_site.offset = image.entry;
				entry_site.expected_preimage = rom_compat_bytes(
					rom_container, (uint32_t)entry_file, 24);
				entry_site.facts.push_back(RomCompatFact{"launch-r2", rom_compat_hex(launch_r2)});
				entry_site.facts.push_back(RomCompatFact{"initial-r1", rom_compat_hex(initial_r1)});
				sites.push_back(entry_site);

				const TrampSeg *segments[] = {data, exec};
				const char *segment_names[] = {
					"trampoline-data-segment", "trampoline-exec-segment"};
				uint32_t highest_end = 0;
				for (size_t i = 0; i < 2; ++i) {
					RomCompatSite segment_site;
					segment_site.name = segment_names[i];
					segment_site.derivation = "ELF-PT_LOAD";
					segment_site.consumer = "Trampoline loader guest placement";
					segment_site.address_space = "guest-ram";
					segment_site.offset = segments[i]->vaddr;
					segment_site.reservation_size = segments[i]->memsz;
					segment_site.facts.push_back(RomCompatFact{
						"file-bytes", rom_compat_hex(segments[i]->filesz)});
					segment_site.facts.push_back(RomCompatFact{
						"memory-bytes", rom_compat_hex(segments[i]->memsz)});
					sites.push_back(segment_site);
					const uint32_t end = segments[i]->vaddr + segments[i]->memsz;
					if (end > highest_end)
						highest_end = end;
				}

				const uint64_t shim = ((uint64_t)highest_end + 0xfffu) & ~0xfffULL;
				if (profile.ofci_shim_reservation != 4) {
					rom_compat_error(errors, "trampoline-ofci-shim", ROM_COMPAT_SCHEMA_UNKNOWN,
					                 "shim reservation must cover exactly one PPC instruction");
				} else if (shim > UINT32_MAX ||
				           shim + profile.ofci_shim_reservation > profile.guest_ram_aperture_top) {
					rom_compat_error(errors, "trampoline-ofci-shim", ROM_COMPAT_INPUT_RANGE,
					                 "derived shim reservation lies outside guest aperture");
				} else {
					RomCompatSite shim_site;
					shim_site.name = "trampoline-ofci-shim";
					shim_site.derivation = "page-after-highest-PT_LOAD";
					shim_site.consumer = "guest-callable OF-CI native-operation shim";
					shim_site.address_space = "guest-ram";
					shim_site.offset = (uint32_t)shim;
					shim_site.reservation_size = profile.ofci_shim_reservation;
					sites.push_back(shim_site);
				}
			}
		}
	}

	rom_compat_validate_overlaps(sites, errors);
	return RomCompatibilityPlan(sites, errors, "stage2-slice2",
	                            18, rom_compat_slice2_required_sites());
}

static inline bool rom_compat_find_unique_site_pattern(
	const uint8_t *rom, uint32_t begin, uint32_t end,
	const uint8_t *pattern, uint32_t pattern_size, const char *site,
	std::vector<RomCompatError> &errors, uint32_t *offset)
{
	const std::vector<uint32_t> matches = rom_compat_find_bytes(
		rom, begin, end, pattern, pattern_size);
	if (matches.empty()) {
		rom_compat_error(errors, site, ROM_COMPAT_MISSING,
		                 "semantic NanoKernel signature not found");
		return false;
	}
	if (matches.size() != 1) {
		rom_compat_error(errors, site, ROM_COMPAT_AMBIGUOUS,
		                 "semantic NanoKernel signature cardinality=" +
		                 rom_compat_hex((uint32_t)matches.size()));
		return false;
	}
	*offset = matches[0];
	return true;
}

static inline bool rom_compat_unconditionalized_branch(
	const uint8_t *rom, uint32_t pc, uint32_t expected_target,
	std::vector<RomCompatError> &errors, const char *site, uint32_t *postword)
{
	const uint32_t original = rom_compat_be32(rom + pc);
	uint32_t target = 0;
	/* All three measured callers use the exact `bc 4,2,target` class with LK=1.
	 * Target equality alone must not admit a branch with different BO/BI/AA/LK semantics. */
	if ((original & 0xffff0003) != 0x40820001 ||
	    !rom_compat_branch_target(original, pc, &target) || target != expected_target) {
		rom_compat_error(errors, site, ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "conditional caller does not target the derived FPU routine");
		return false;
	}
	*postword = 0x48000000 | (original & 0xffff);
	uint32_t post_target = 0;
	if (!rom_compat_branch_target(*postword, pc, &post_target) ||
	    post_target != expected_target) {
		rom_compat_error(errors, site, ROM_COMPAT_BRANCH_REACH,
		                 "legacy unconditional branch encoding does not preserve the target");
		return false;
	}
	return true;
}

/* Slice 3 covers the complete mutation set performed by patch_nanokernel()
 * for the IRQ-consume-on NewWorld acceptance profile.  mdec is deliberately
 * absent: its signature exists in none of the three measured parcels
 * NanoKernels, and the NewWorld path is retired even if one appears.  A
 * suspend signature is rejected below because that mutation remains live. */
static inline RomCompatibilityPlan rom_compat_build_stage2_slice3(
	const uint8_t *rom, size_t rom_size,
	const uint8_t *rom_container, size_t rom_container_size,
	const RomCompatProfile &profile = RomCompatProfile())
{
	const RomCompatibilityPlan slice2 = rom_compat_build_stage2_slice2(
		rom, rom_size, rom_container, rom_container_size, profile);
	std::vector<RomCompatSite> sites(slice2.sites().begin(), slice2.sites().end());
	std::vector<RomCompatError> errors(slice2.errors().begin(), slice2.errors().end());
	const uint32_t nop = 0x60000000;

	if (rom == NULL || rom_size < 0x400000 ||
	    profile.nanokernel_patch_end <= profile.nanokernel_begin ||
	    profile.nanokernel_patch_end > rom_size) {
		rom_compat_error(errors, "nk-input", ROM_COMPAT_INPUT_RANGE,
		                 "decoded ROM/profile does not cover the active NanoKernel patch range");
		return RomCompatibilityPlan(sites, errors, "stage2-slice3", 30,
		                            rom_compat_slice3_required_sites());
	}

	const uint32_t nk_begin = profile.nanokernel_begin;
	const uint32_t primary_fpu_end = profile.nanokernel_begin + 0x4000;
	const bool v0213 = rom_compat_be32(rom + 0x310004) == 0x02130009;
	if (!profile.irq_post_required)
		rom_compat_error(errors, "nk-irq-post-leg", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "slice 3 is pinned to the IRQ-consume-on NewWorld acceptance profile");

	/* Mixed Mode virtual-to-physical bypass. */
	{
		static const uint8_t pattern[] = {
			0x7d,0x1b,0x43,0x78, 0x3b,0xa1,0x03,0x20};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(rom, 0, (uint32_t)rom_size,
		        pattern, sizeof(pattern), "nk-virt2phys", errors, &base) &&
		    rom_compat_range_fits(rom_size, base, 20)) {
			const uint32_t branch = rom_compat_be32(rom + base + 8);
			const uint32_t fallthrough = rom_compat_be32(rom + base + 16);
			/* These words are the PREIMAGE of a write, so they stay exact:
			 * a different `bl` displacement is a different callee, and the
			 * mutation controls depend on that being refused.  v02.21 adds one
			 * measured displacement to the admitted set. */
			const bool later_schema =
				(branch == 0x48001029 || branch == 0x48001051 ||
				 branch == 0x48001091) &&
				fallthrough == 0x418200c4;
			const bool v0213_schema = v0213 && branch == 0x48000e65 &&
				fallthrough == 0x418200bc;
			if ((v0213 && !v0213_schema) || (!v0213 && !later_schema)) {
				rom_compat_error(errors, "nk-virt2phys", ROM_COMPAT_PREIMAGE,
				                 "out-of-anchor write words are not a measured NanoKernel schema");
			} else {
				RomCompatSite site;
				site.name = "nk-virt2phys";
				site.derivation = "unique-instruction-signature";
				site.consumer = "patch_nanokernel/Mixed Mode V=P bypass";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, 20);
				std::vector<uint8_t> post;
				rom_compat_put_be32(post, 0x7f7fdb78);
				site.writes.push_back(rom_compat_write(rom, base + 8, 4, post));
				post.clear(); rom_compat_put_be32(post, nop);
				site.writes.push_back(rom_compat_write(rom, base + 16, 4, post));
				sites.push_back(site);
			}
		} else if (base && !rom_compat_range_fits(rom_size, base, 20)) {
			rom_compat_error(errors, "nk-virt2phys", ROM_COMPAT_INPUT_RANGE,
			                 "write span lies outside decoded ROM");
		}
	}

	/* Legacy run-mode publication sites still mutated by the current path. */
	{
		static const uint8_t pattern[] = {
			0x39,0x01,0x04,0x20, 0x7d,0x13,0x43,0xa6};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(rom, 0, (uint32_t)rom_size,
		        pattern, sizeof(pattern), "nk-ppc-exception-mode", errors, &base)) {
			RomCompatSite site;
			site.name = "nk-ppc-exception-mode";
			site.derivation = "unique-instruction-signature";
			site.consumer = "patch_nanokernel/PPC exception run-mode publication";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, 8);
			std::vector<uint8_t> post;
			rom_compat_put_be32(post, 0x39000001);
			rom_compat_put_be32(post, 0x91002810);
			site.writes.push_back(rom_compat_write(rom, base, 8, post));
			sites.push_back(site);
		}
	}

	static const uint8_t save_fpu_pattern[] = {
		0x7d,0x00,0x00,0xa6, 0x61,0x08,0x20,0x00, 0x7d,0x00,0x01,0x24};
	static const uint8_t save_fpu_caller_pattern[] = {
		0x93,0xa6,0x01,0xec, 0x93,0xc6,0x01,0xf4,
		0x93,0xe6,0x01,0xfc, 0x40};
	const std::vector<uint32_t> save_fpu_matches = rom_compat_find_bytes(
		rom, nk_begin, primary_fpu_end, save_fpu_pattern, sizeof(save_fpu_pattern));
	const std::vector<uint32_t> save_fpu_callers = rom_compat_find_bytes(
		rom, nk_begin, primary_fpu_end, save_fpu_caller_pattern,
		sizeof(save_fpu_caller_pattern));
	if (save_fpu_matches.empty() || save_fpu_callers.empty()) {
		rom_compat_error(errors, "nk-save-fpu", ROM_COMPAT_MISSING,
		                 "FPU-save routine or primary caller is absent");
	} else if (save_fpu_matches.size() != 1 || save_fpu_callers.size() != 1) {
		rom_compat_error(errors, "nk-save-fpu", ROM_COMPAT_AMBIGUOUS,
		                 "raw FPU-save routine/caller cardinality is not the measured 1/1 schema");
	} else {
		const uint32_t base = save_fpu_matches[0];
		const uint32_t caller = save_fpu_callers[0] + 12;
		uint32_t caller_post = 0;
		if (!rom_compat_range_fits(rom_size, base, 20) ||
		    rom_compat_be32(rom + base + 16) != 0x556b04e2) {
			rom_compat_error(errors, "nk-save-fpu", ROM_COMPAT_PREIMAGE,
			                 "FPU-save out-of-anchor write word is not the measured schema");
		} else if (rom_compat_unconditionalized_branch(
		        rom, caller, base, errors, "nk-save-fpu", &caller_post)) {
			RomCompatSite site;
			site.name = "nk-save-fpu";
			site.derivation = "caller-target-relation+routine-schema";
			site.consumer = "patch_nanokernel/always-save FPU state";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, 20);
			const uint32_t write_offsets[] = {base, base + 8, base + 16};
			for (size_t i = 0; i < 3; ++i) {
				std::vector<uint8_t> post;
				rom_compat_put_be32(post, nop);
				site.writes.push_back(rom_compat_write(rom, write_offsets[i], 4, post));
			}
			std::vector<uint8_t> post;
			rom_compat_put_be32(post, caller_post);
			site.writes.push_back(rom_compat_write(rom, caller, 4, post));
			site.facts.push_back(RomCompatFact{"caller", rom_compat_hex(caller)});
			sites.push_back(site);
		}
	}

	static const uint8_t restore_fpu_pattern[] = {
		0x55,0x68,0x04,0xa5, 0x4c,0x82,0x00,0x20,
		0x81,0x06,0x00,0xe4};
	uint32_t restore_fpu = 0;
	const bool have_restore_fpu = rom_compat_find_unique_site_pattern(
		rom, 0, (uint32_t)rom_size, restore_fpu_pattern, sizeof(restore_fpu_pattern),
		"nk-restore-fpu-trap", errors, &restore_fpu);

	/* Scheduler return caller: make the conditional restore unconditional. */
	{
		static const uint8_t pattern[] = {
			0x81,0x06,0x00,0xf4, 0x81,0x46,0x00,0xfc,
			0x7d,0x09,0x03,0xa6, 0x40};
		const std::vector<uint32_t> callers = rom_compat_find_bytes(
			rom, nk_begin, primary_fpu_end, pattern, sizeof(pattern));
		if (callers.empty()) {
			rom_compat_error(errors, "nk-restore-fpu-caller", ROM_COMPAT_MISSING,
			                 "FPU-restore scheduler caller is absent");
		} else if (callers.size() != 1) {
			rom_compat_error(errors, "nk-restore-fpu-caller", ROM_COMPAT_AMBIGUOUS,
			                 "raw FPU-restore scheduler caller cardinality is not one");
		} else if (have_restore_fpu) {
			const uint32_t caller = callers[0] + 12;
			uint32_t postword = 0;
			if (rom_compat_unconditionalized_branch(
			        rom, caller, restore_fpu + 8, errors,
			        "nk-restore-fpu-caller", &postword)) {
				RomCompatSite site;
				site.name = "nk-restore-fpu-caller";
				site.derivation = "caller-target-relation";
				site.consumer = "patch_nanokernel/always-restore scheduler FPU state";
				site.offset = callers[0];
				site.expected_preimage = rom_compat_bytes(rom, site.offset, 16);
				std::vector<uint8_t> post;
				rom_compat_put_be32(post, postword);
				site.writes.push_back(rom_compat_write(rom, caller, 4, post));
				site.facts.push_back(RomCompatFact{"target", rom_compat_hex(restore_fpu + 8)});
				sites.push_back(site);
			}
		}
	}

	{
		static const uint8_t pattern[] = {
			0x81,0x21,0x06,0x58, 0x39,0x01,0x03,0x60,
			0x7d,0x13,0x43,0xa6};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(rom, 0, (uint32_t)rom_size,
		        pattern, sizeof(pattern), "nk-68k-exception-mode", errors, &base)) {
			RomCompatSite site;
			site.name = "nk-68k-exception-mode";
			site.derivation = "unique-instruction-signature";
			site.consumer = "patch_nanokernel/68k exception run-mode publication";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, 12);
			std::vector<uint8_t> post;
			rom_compat_put_be32(post, 0x39000000);
			rom_compat_put_be32(post, 0x91002810);
			site.writes.push_back(rom_compat_write(rom, base + 4, 8, post));
			sites.push_back(site);
		}
	}

	/* 68k-emulator trap restore: the caller must target the unique body. */
	if (have_restore_fpu && rom_compat_range_fits(rom_size, restore_fpu, 36)) {
		static const uint8_t restore_schema[] = {
			0x55,0x68,0x04,0xa5, 0x4c,0x82,0x00,0x20,
			0x81,0x06,0x00,0xe4, 0x55,0x08,0x08,0x01,
			0x7d,0x00,0x00,0xa6, 0x61,0x08,0x20,0x00,
			0x4d,0x82,0x00,0x20, 0x7d,0x00,0x01,0x24,
			0x4c,0x00,0x01,0x2c};
		if (memcmp(rom + restore_fpu, restore_schema, sizeof(restore_schema)) != 0) {
			rom_compat_error(errors, "nk-restore-fpu-trap", ROM_COMPAT_PREIMAGE,
			                 "FPU-restore out-of-anchor write words are not the measured schema");
		} else {
		static const uint8_t caller_pattern[] = {
			0x81,0x86,0x00,0x8c, 0x80,0x66,0x00,0x94,
			0x80,0x86,0x00,0x9c, 0x40};
		const std::vector<uint32_t> callers = rom_compat_find_bytes(
			rom, nk_begin, primary_fpu_end, caller_pattern, sizeof(caller_pattern));
		if (callers.empty()) {
			rom_compat_error(errors, "nk-restore-fpu-trap", ROM_COMPAT_MISSING,
			                 "emulator-trap FPU-restore caller is absent");
		} else if (callers.size() != 2 ||
		           rom_compat_be32(rom + callers[1] + 12) != 0x408a0020) {
			rom_compat_error(errors, "nk-restore-fpu-trap", ROM_COMPAT_AMBIGUOUS,
			                 "raw emulator-trap caller set is not the measured two-entry schema");
		} else {
			const uint32_t caller = callers[0] + 12;
			uint32_t caller_post = 0;
			if (rom_compat_unconditionalized_branch(
			        rom, caller, restore_fpu, errors,
			        "nk-restore-fpu-trap", &caller_post)) {
				RomCompatSite site;
				site.name = "nk-restore-fpu-trap";
				site.derivation = "caller-target-relation+routine-schema";
				site.consumer = "patch_nanokernel/68k-emulator FPU restore";
				site.offset = restore_fpu;
				site.expected_preimage = rom_compat_bytes(rom, restore_fpu, 36);
				const uint32_t write_offsets[] = {
					restore_fpu + 4, restore_fpu + 16, restore_fpu + 24,
					restore_fpu + 28, restore_fpu + 32};
				for (size_t i = 0; i < 5; ++i) {
					std::vector<uint8_t> post;
					rom_compat_put_be32(post, nop);
					site.writes.push_back(rom_compat_write(rom, write_offsets[i], 4, post));
				}
				std::vector<uint8_t> post;
				rom_compat_put_be32(post, caller_post);
				site.writes.push_back(rom_compat_write(rom, caller, 4, post));
				site.facts.push_back(RomCompatFact{"caller", rom_compat_hex(caller)});
				sites.push_back(site);
			}
		}
		}
	} else if (have_restore_fpu) {
		rom_compat_error(errors, "nk-restore-fpu-trap", ROM_COMPAT_INPUT_RANGE,
		                 "FPU-restore write span lies outside decoded ROM");
	}

	/* Exact versioned trap-return tail schemas bound the legacy backward scan
	 * and link their displaced words to the default-on EE riser allocation. */
	static const uint8_t trap_tail_later[] = {
		0x7d,0x5a,0x03,0xa6, 0x7d,0x7b,0x03,0xa6,
		0x55,0x08,0x06,0xf7, 0x41,0x82,0x00,0x14,
		0x7d,0x01,0x02,0xa6, 0x55,0x08,0x05,0xea,
		0x50,0xe8,0x9d,0xee, 0x7d,0x01,0x03,0xa6,
		0x7d,0xaf,0xf1,0x20, 0x81,0x46,0x01,0x54,
		0x81,0x66,0x01,0x5c, 0x81,0x86,0x01,0x64,
		0x81,0xa6,0x01,0x6c, 0x80,0xe6,0x01,0x3c,
		0x81,0x06,0x01,0x44, 0x81,0x26,0x01,0x4c,
		0x80,0x06,0x01,0x04, 0x80,0xc1,0x00,0x18,
		0x80,0x21,0x00,0x04, 0x4c,0x00,0x00,0x64};
	static const uint8_t trap_tail_v0213[] = {
		0x7d,0x5a,0x03,0xa6, 0x7d,0x7b,0x03,0xa6,
		0x7d,0xaf,0xf1,0x20, 0x81,0x46,0x01,0x54,
		0x81,0x66,0x01,0x5c, 0x81,0x86,0x01,0x64,
		0x81,0xa6,0x01,0x6c, 0x80,0xe6,0x01,0x3c,
		0x81,0x06,0x01,0x44, 0x81,0x26,0x01,0x4c,
		0x80,0x06,0x01,0x04, 0x80,0xc1,0x00,0x18,
		0x80,0x21,0x00,0x04, 0x4c,0x00,0x00,0x64};
	uint32_t trap_tail = 0;
	const uint8_t *trap_tail_pattern = v0213 ? trap_tail_v0213 : trap_tail_later;
	const uint32_t trap_tail_size = v0213 ? sizeof(trap_tail_v0213) :
		(uint32_t)sizeof(trap_tail_later);
	const std::vector<uint32_t> trap_tail_matches = rom_compat_find_bytes(
		rom, 0, (uint32_t)rom_size, trap_tail_pattern, trap_tail_size);
	bool have_trap_tail = false;
	if (trap_tail_matches.empty()) {
		rom_compat_error(errors, "nk-trap-return-tail", ROM_COMPAT_MISSING,
		                 "versioned trap-return tail schema not found");
	} else if (trap_tail_matches.size() != 1) {
		rom_compat_error(errors, "nk-trap-return-tail", ROM_COMPAT_AMBIGUOUS,
		                 "versioned trap-return tail cardinality=" +
		                 rom_compat_hex((uint32_t)trap_tail_matches.size()));
	} else {
		trap_tail = trap_tail_matches[0];
		have_trap_tail = true;
	}
	const RomCompatEeRiserSpace riser_space = rom_compat_resolve_ee_riser_space(
		rom, rom_size, profile.nanokernel_begin, profile.nanokernel_end,
		profile.ee_riser_reservation);
	bool have_riser_space = false;
	if (profile.ee_riser_reservation != 0x1c || !riser_space.input_valid) {
		rom_compat_error(errors, "nk-ee-riser-space", ROM_COMPAT_INPUT_RANGE,
		                 "EE riser requires a seven-word reservation inside the NanoKernel");
	} else if (riser_space.ambiguous) {
		rom_compat_error(errors, "nk-ee-riser-space", ROM_COMPAT_AMBIGUOUS,
		                 "largest branch-skipped NOP reservation is not unique");
	} else if (!riser_space.found) {
		rom_compat_error(errors, "nk-ee-riser-space", ROM_COMPAT_MISSING,
		                 "no branch-skipped NOP reservation without direct branch targets");
	} else {
		have_riser_space = true;
	}
	/* Both admitted schemas terminate in the RFI displaced by the riser.  Tie
	 * the write and published reload bound to that exact matched preimage so a
	 * future schema cannot accidentally inherit one family's byte offsets. */
	const uint32_t trap_rfi_offset = trap_tail_size - 4;
	const uint32_t trap_reload_end = trap_tail_size;
	uint32_t tail_to_riser = 0;
	if (have_trap_tail && have_riser_space &&
	    rom_compat_make_b(trap_tail + 8, riser_space.offset, &tail_to_riser)) {
		RomCompatSite site;
		site.name = "nk-trap-return-tail";
		site.derivation = v0213 ? "unique-v02.13-bounded-tail-schema" :
			"unique-bounded-tail-schema";
		site.consumer = "patch_nanokernel/trap-return detour and reload window";
		site.offset = trap_tail;
		site.expected_preimage = rom_compat_bytes(
			rom, trap_tail, trap_tail_size);
		std::vector<uint8_t> post;
		rom_compat_put_be32(post, 0x7d4903a6);
		rom_compat_put_be32(post, 0x7daff120);
		rom_compat_put_be32(post, tail_to_riser);
		site.writes.push_back(rom_compat_write(rom, trap_tail, 12, post));
		post.clear(); rom_compat_put_be32(post, 0x4e800420);
		site.writes.push_back(rom_compat_write(rom, trap_tail + trap_rfi_offset, 4, post));
		site.facts.push_back(RomCompatFact{"reload-start", rom_compat_hex(trap_tail + 12)});
		site.facts.push_back(RomCompatFact{"reload-end", rom_compat_hex(trap_tail + trap_reload_end)});
		site.publications.push_back(RomCompatPublication{
			"exc-riser-reload-start", profile.rom_guest_base + trap_tail + 12});
		site.publications.push_back(RomCompatPublication{
			"exc-riser-reload-end", profile.rom_guest_base + trap_tail + trap_reload_end});
		sites.push_back(site);
	} else if (have_trap_tail && have_riser_space) {
		rom_compat_error(errors, "nk-trap-return-tail", ROM_COMPAT_BRANCH_REACH,
		                 "EE riser allocation is not reachable from the trap tail");
	}

	if (have_trap_tail && have_riser_space) {
			uint32_t back = 0;
			if (!rom_compat_make_b(riser_space.offset + 24, trap_tail + 12, &back)) {
				rom_compat_error(errors, "nk-ee-riser-space", ROM_COMPAT_BRANCH_REACH,
				                 "trap reload window is not reachable from the EE riser");
			} else {
				RomCompatSite site;
				site.name = "nk-ee-riser-space";
				site.derivation = "unique-largest-branch-skipped-nop-run+no-direct-targets";
				site.consumer = "patch_nanokernel/default-on EE restore riser";
				site.offset = riser_space.offset;
				site.reservation_size = profile.ee_riser_reservation;
				site.expected_preimage = rom_compat_bytes(
					rom, site.offset, site.reservation_size);
				std::vector<uint8_t> post;
				const uint32_t words[] = {
					0x81402818, 0x394affff, 0x91402818,
					0x7d4000a6, 0x516a0420, 0x7d400124, back};
				for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
					rom_compat_put_be32(post, words[i]);
				site.writes.push_back(rom_compat_write(
					rom, site.offset, site.reservation_size, post));
				site.facts.push_back(RomCompatFact{
					"schema", "branch-skipped-nop-reservation"});
				site.facts.push_back(RomCompatFact{
					"run-end", rom_compat_hex(riser_space.run_end)});
				site.facts.push_back(RomCompatFact{
					"run-size", rom_compat_hex(riser_space.run_size)});
				site.facts.push_back(RomCompatFact{
					"safe-candidates", rom_compat_hex(riser_space.safe_candidate_count)});
				site.publications.push_back(RomCompatPublication{
					"exc-riser-armed", profile.ee_riser_enabled ? 1u : 0u});
				site.publications.push_back(RomCompatPublication{
					"exc-riser-stub-base", profile.rom_guest_base + site.offset});
				site.publications.push_back(RomCompatPublication{
					"exc-riser-stub-end",
					profile.rom_guest_base + site.offset + site.reservation_size});
				sites.push_back(site);
			}
	}

	/* Acceptance-profile IRQ post persistence.  v02.24/v02.27/v02.28 need the
	 * fixed-allocation detour below.  The measured v02.13 kernel has a different,
	 * self-contained protocol: its producer unions the active/allowed masks into
	 * KDP-0x72c, and its restore path captures+clears that slot before a possible
	 * context reload, then ORs the captured mask into the freshly loaded CR image.
	 * Validate both unique halves and their measured relationship; this is an
	 * evidence-bearing no-write, not an inference from the old leg being absent. */
	{
		static const uint8_t legacy_pattern[] = {
			0x54,0xe8,0x02,0x95, 0x41,0x82,0x01,0x10,
			0xb3,0x97,0x00,0x00, 0x7d,0xad,0xfb,0x78,
			0x41,0x9d,0x00,0x08, 0x7d,0xad,0xe8,0x38};
		static const uint8_t v0213_producer[] = {
			0x8a,0x7a,0x00,0x18, 0x82,0x21,0xf8,0xd4,
			0x82,0x01,0x06,0x74, 0x81,0x01,0x06,0x78,
			0x7e,0x10,0x40,0x38, 0x7e,0x31,0x83,0x78,
			0x92,0x21,0xf8,0xd4, 0x2c,0x13,0x00,0x00};
		static const uint8_t v0213_capture[] = {
			0x7c,0xef,0xf1,0x20, 0x39,0x00,0x00,0x00,
			0x7f,0x7b,0xe0,0x78, 0x83,0xa1,0xf8,0xd4,
			0x93,0x7e,0x00,0x64, 0x91,0x01,0xf8,0xd4,
			0x41,0x88,0x00,0x54};
		static const uint8_t v0213_reapply[] = {
			0x83,0x41,0x06,0x74, 0x83,0xc1,0x06,0x78,
			0x7f,0x5a,0xf0,0x38, 0x82,0x26,0x00,0xcc,
			0x62,0x31,0x01,0x00, 0x92,0x26,0x00,0xcc,
			0x2c,0x1d,0x00,0x00, 0x7d,0xad,0xeb,0x78,
			0x40,0x82,0x00,0x14, 0x7f,0x5d,0x68,0x39,
			0x40,0x82,0x00,0x0c, 0x83,0xa1,0x06,0x78,
			0x7d,0xad,0xe8,0x38};
		uint32_t base = 0;
		if (v0213) {
			uint32_t capture = 0, reapply = 0;
			const bool have_producer = rom_compat_find_unique_site_pattern(
				rom, 0, (uint32_t)rom_size, v0213_producer,
				sizeof(v0213_producer), "nk-irq-post-leg", errors, &base);
			const bool have_capture = rom_compat_find_unique_site_pattern(
				rom, 0, (uint32_t)rom_size, v0213_capture,
				sizeof(v0213_capture), "nk-irq-post-leg", errors, &capture);
			const bool have_reapply = rom_compat_find_unique_site_pattern(
				rom, 0, (uint32_t)rom_size, v0213_reapply,
				sizeof(v0213_reapply), "nk-irq-post-leg", errors, &reapply);
			if (have_producer && have_capture && have_reapply) {
				if (reapply != capture + 0x6c) {
					rom_compat_error(errors, "nk-irq-post-leg", ROM_COMPAT_SCHEMA_UNKNOWN,
					                 "v02.13 deferred-mask capture/reapply relationship drifted");
				} else {
					RomCompatSite site;
					site.name = "nk-irq-post-leg";
					site.derivation = "unique-v02.13-producer+restore-consumer";
					site.consumer = "patch_nanokernel/native IRQ persistence";
					site.offset = base;
					site.expected_preimage = rom_compat_bytes(
						rom, base, sizeof(v0213_producer));
					site.facts.push_back(RomCompatFact{"operation", "validated-no-write"});
					site.facts.push_back(RomCompatFact{"schema", "v02.13-native-deferred-mask"});
					site.facts.push_back(RomCompatFact{"producer-store", rom_compat_hex(base + 24)});
					site.facts.push_back(RomCompatFact{"restore-capture", rom_compat_hex(capture + 12)});
					site.facts.push_back(RomCompatFact{"restore-reapply", rom_compat_hex(reapply + 28)});
					sites.push_back(site);
				}
			}
		} else if (rom_compat_find_unique_site_pattern(rom, 0, (uint32_t)rom_size,
		        legacy_pattern, sizeof(legacy_pattern), "nk-irq-post-leg", errors, &base)) {
			if (!profile.irq_post_required) {
				/* Keep the fixed 30-site denominator; the error above is authoritative. */
			} else {
			RomCompatSite *allocation = NULL;
			for (size_t i = 0; i < sites.size(); ++i) {
				if (sites[i].name == "irq-post-patch-space") {
					allocation = &sites[i];
					break;
				}
			}
			if (allocation == NULL || allocation->reservation_size < 48) {
				rom_compat_error(errors, "nk-irq-post-leg", ROM_COMPAT_MISSING,
				                 "validated IRQ post allocation is unavailable");
			} else {
				uint32_t detour = 0, back = 0;
				const uint32_t stub = allocation->offset;
				if (!rom_compat_make_b(base + 12, stub, &detour) ||
				    !rom_compat_make_b(stub + 44, base + 16, &back)) {
					rom_compat_error(errors, "nk-irq-post-leg", ROM_COMPAT_BRANCH_REACH,
					                 "IRQ post stub is outside relative-branch reach");
				} else {
					std::vector<uint8_t> stub_post;
					const uint32_t words[] = {
						0x7dadfb78, 0x8101fbc0, 0x7d08fb78, 0x9101fbc0,
						0xb381fbc4, 0x83e1f710, 0x2c1f0000, 0x41820010,
						0x811f0064, 0x61080010, 0x911f0064, back};
					for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
						rom_compat_put_be32(stub_post, words[i]);
					allocation->writes.push_back(rom_compat_write(
						rom, stub, (uint32_t)stub_post.size(), stub_post));
					allocation->facts.push_back(RomCompatFact{"writer", "nk-irq-post-leg"});

					RomCompatSite site;
					site.name = "nk-irq-post-leg";
					site.derivation = "unique-six-word-leg+validated-allocation";
					site.consumer = "patch_nanokernel/from-emulator IRQ persistence";
					site.offset = base;
					site.expected_preimage = rom_compat_bytes(rom, base, sizeof(legacy_pattern));
					std::vector<uint8_t> post;
					rom_compat_put_be32(post, detour);
					site.writes.push_back(rom_compat_write(rom, base + 12, 4, post));
					site.facts.push_back(RomCompatFact{"stub", rom_compat_hex(stub)});
					sites.push_back(site);
				}
			}
			}
		}
	}

	static const uint8_t fe0a_body_pattern[] = {
		0x7e,0x04,0x48,0x40, 0x81,0xe1,0x06,0xb0,
		0x54,0x88,0x10,0x3a, 0x40,0x90};
	uint32_t fe0a_body = 0;
	const bool have_fe0a_body = rom_compat_find_unique_site_pattern(
		rom, 0, (uint32_t)rom_size, fe0a_body_pattern, sizeof(fe0a_body_pattern),
		"nk-fe0a-body", errors, &fe0a_body);

	{
		static const uint8_t pattern[] = {0x55,0x23,0xa3,0x3e,0x4b};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(rom, 0, (uint32_t)rom_size,
		        pattern, sizeof(pattern), "nk-fe0a-selector-0a", errors, &base) &&
		    base >= 8 && have_fe0a_body) {
			uint32_t target = 0;
			if (!rom_compat_branch_target(rom_compat_be32(rom + base - 8),
			                              base - 8, &target) || target != fe0a_body) {
				rom_compat_error(errors, "nk-fe0a-selector-0a", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 "selector branch does not target the derived FE0A body");
			/* Preimage words of the selector rewrite: exact, one measured
			 * displacement per family (v02.21 adds the third). */
			} else if ((v0213 && rom_compat_be32(rom + base - 4) != 0x409ffbec) ||
			           (!v0213 && rom_compat_be32(rom + base - 4) != 0x409ffaa8 &&
			            rom_compat_be32(rom + base - 4) != 0x409ffaac &&
			            rom_compat_be32(rom + base - 4) != 0x409ffab4)) {
				rom_compat_error(errors, "nk-fe0a-selector-0a", ROM_COMPAT_PREIMAGE,
				                 "selector fallthrough word is not a measured NanoKernel schema");
			} else if ((v0213 && rom_compat_be32(rom + base + 4) != 0x4bfffbf8) ||
			           (!v0213 && rom_compat_be32(rom + base + 4) != 0x4bfffab8 &&
			            rom_compat_be32(rom + base + 4) != 0x4bfffabc &&
			            rom_compat_be32(rom + base + 4) != 0x4bfffac4)) {
				rom_compat_error(errors, "nk-fe0a-selector-0a", ROM_COMPAT_PREIMAGE,
				                 "selector surviving continuation is not a measured NanoKernel schema");
			} else {
				RomCompatSite site;
				site.name = "nk-fe0a-selector-0a";
				site.derivation = "selector-signature+branch-target-relation";
				site.consumer = "patch_nanokernel/V=P page-index translation";
				site.offset = base - 8;
				site.expected_preimage = rom_compat_bytes(rom, site.offset, 16);
				std::vector<uint8_t> post;
				rom_compat_put_be32(post, 0x7c832378);
				rom_compat_put_be32(post, nop);
				rom_compat_put_be32(post, nop);
				site.writes.push_back(rom_compat_write(rom, site.offset, 12, post));
				site.facts.push_back(RomCompatFact{"fe0a-body", rom_compat_hex(fe0a_body)});
				sites.push_back(site);
			}
		}
	}

	{
		static const uint8_t pattern[] = {
			0x56,0x07,0x06,0x74, 0x2c,0x07,0x00,0x60, 0x40};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(rom, 0, (uint32_t)rom_size,
		        pattern, sizeof(pattern), "nk-fe0a-selector-0x11", errors, &base) &&
		    base >= 4 && have_fe0a_body) {
			uint32_t target = 0;
			if (!rom_compat_branch_target(rom_compat_be32(rom + base - 4),
			                              base - 4, &target) || target != fe0a_body) {
				rom_compat_error(errors, "nk-fe0a-selector-0x11", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 "selector branch does not target the derived FE0A body");
			} else if ((v0213 && rom_compat_be32(rom + base + 8) != 0x409ff850) ||
			           (!v0213 && rom_compat_be32(rom + base + 8) != 0x409ff534 &&
			            rom_compat_be32(rom + base + 8) != 0x409ff540 &&
			            rom_compat_be32(rom + base + 8) != 0x409ff548)) {
				rom_compat_error(errors, "nk-fe0a-selector-0x11", ROM_COMPAT_PREIMAGE,
				                 "selector fallthrough branch is not a measured NanoKernel schema");
			} else {
				RomCompatSite site;
				site.name = "nk-fe0a-selector-0x11";
				site.derivation = "selector-signature+branch-target-relation";
				site.consumer = "patch_nanokernel/disable page-table initialization";
				site.offset = base - 4;
				site.expected_preimage = rom_compat_bytes(rom, site.offset, 16);
				std::vector<uint8_t> post;
				rom_compat_put_be32(post, nop);
				rom_compat_put_be32(post, nop);
				rom_compat_put_be32(post, nop);
				rom_compat_put_be32(post, rom_compat_be32(rom + site.offset + 12) |
				                              0x02800000);
				site.writes.push_back(rom_compat_write(rom, site.offset, 16, post));
				site.facts.push_back(RomCompatFact{"fe0a-body", rom_compat_hex(fe0a_body)});
				sites.push_back(site);
			}
		}
	}

	{
		static const uint8_t pattern[] = {
			0x7e,0x0f,0x40,0x6e, 0x81,0xc1,0x06,0xa4,
			0x7e,0x00,0x71,0x20};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(rom, 0, (uint32_t)rom_size,
		        pattern, sizeof(pattern), "nk-fe0a-page-lookup", errors, &base) &&
		    base >= 12) {
			if (!have_fe0a_body || base != fe0a_body + 16) {
				rom_compat_error(errors, "nk-fe0a-page-lookup", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 "page lookup is not the derived FE0A body's adjacent operation");
			} else if (rom_compat_be32(rom + base - 12) != 0x81e106b0) {
				rom_compat_error(errors, "nk-fe0a-page-lookup", ROM_COMPAT_PREIMAGE,
				                 "page-table base load preimage is not the measured instruction");
			} else {
				RomCompatSite site;
				site.name = "nk-fe0a-page-lookup";
				site.derivation = "unique-instruction-signature+adjacent-preimage";
				site.consumer = "patch_nanokernel/fake V=P page-table entry";
				site.offset = base - 12;
				site.expected_preimage = rom_compat_bytes(rom, site.offset, 24);
				std::vector<uint8_t> post;
				rom_compat_put_be32(post, 0x54906026);
				site.writes.push_back(rom_compat_write(rom, base - 12, 4, post));
				post.clear(); rom_compat_put_be32(post, 0x62100121);
				site.writes.push_back(rom_compat_write(rom, base, 4, post));
				sites.push_back(site);
			}
		}
	}

	{
		static const uint8_t pattern[] = {
			0x38,0xe0,0x00,0x01, 0x7e,0x10,0x38,0x78,
			0x92,0x0f,0x00,0x00};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(rom, 0, (uint32_t)rom_size,
		        pattern, sizeof(pattern), "nk-fe0a-kernel-write", errors, &base)) {
			RomCompatSite site;
			site.name = "nk-fe0a-kernel-write";
			site.derivation = "unique-instruction-signature";
			site.consumer = "patch_nanokernel/suppress FE0A kernel write";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
			std::vector<uint8_t> post;
			rom_compat_put_be32(post, nop);
			site.writes.push_back(rom_compat_write(rom, base + 8, 4, post));
			sites.push_back(site);
		}
	}

	/* `suspend` is absent from every admitted parcels schema but would still be
	 * mutated by current PatchROM if it appeared.  Reject that fourth shape
	 * instead of silently returning a 30-site plan that omits a real write. */
	{
		static const uint8_t suspend_pattern[] = {
			0x7c,0x88,0x68,0x39, 0x41,0x9d};
		const std::vector<uint32_t> suspend_matches = rom_compat_find_bytes(
			rom, 0, (uint32_t)rom_size, suspend_pattern, sizeof(suspend_pattern));
		if (!suspend_matches.empty())
			rom_compat_error(errors, "nk-suspend-exclusion", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "suspend mutation is present but not part of an admitted parcels schema");
	}

	rom_compat_validate_overlaps(sites, errors);
	return RomCompatibilityPlan(sites, errors, "stage2-slice3",
	                            31, rom_compat_slice3_required_sites());
}

static inline const RomCompatSite *rom_compat_named_site(
	const std::vector<RomCompatSite> &sites, const char *name)
{
	for (size_t i = 0; i < sites.size(); ++i) {
		if (sites[i].name == name)
			return &sites[i];
	}
	return NULL;
}

static inline RomCompatSite *rom_compat_named_site(
	std::vector<RomCompatSite> &sites, const char *name)
{
	for (size_t i = 0; i < sites.size(); ++i) {
		if (sites[i].name == name)
			return &sites[i];
	}
	return NULL;
}

static inline const char *rom_compat_named_fact(
	const RomCompatSite &site, const char *name)
{
	for (size_t i = 0; i < site.facts.size(); ++i) {
		if (site.facts[i].name == name)
			return site.facts[i].value.c_str();
	}
	return NULL;
}

static inline void rom_compat_add_word_write(
	RomCompatSite &site, const uint8_t *rom, uint32_t offset, uint32_t postword)
{
	std::vector<uint8_t> post;
	rom_compat_put_be32(post, postword);
	site.writes.push_back(rom_compat_write(rom, offset, 4, post));
}

static inline uint16_t rom_compat_emul_opcode(uint32_t selector)
{
	return (uint16_t)(M68K_EMUL_OPCODE_BASE + selector);
}

static inline uint32_t rom_compat_fourcc(char a, char b, char c, char d)
{
	return ((uint32_t)(uint8_t)a << 24) | ((uint32_t)(uint8_t)b << 16) |
	       ((uint32_t)(uint8_t)c << 8) | (uint32_t)(uint8_t)d;
}

static inline void rom_compat_add_bytes_write(
	RomCompatSite &site, const uint8_t *rom, uint32_t offset,
	const uint8_t *postimage, uint32_t size)
{
	const std::vector<uint8_t> post(postimage, postimage + size);
	site.writes.push_back(rom_compat_write(rom, offset, size, post));
}

static inline void rom_compat_add_halfword_write(
	RomCompatSite &site, const uint8_t *rom, uint32_t offset, uint16_t value)
{
	std::vector<uint8_t> post;
	rom_compat_put_be16(post, value);
	site.writes.push_back(rom_compat_write(rom, offset, 2, post));
}

static inline RomCompatSite rom_compat_no_write_site(
	const char *name, const char *consumer, const char *derivation,
	const uint8_t *rom, uint32_t offset, uint32_t size)
{
	RomCompatSite site;
	site.name = name;
	site.consumer = consumer;
	site.derivation = derivation;
	site.offset = offset;
	if (size != 0)
		site.expected_preimage = rom_compat_bytes(rom, offset, size);
	site.facts.push_back(RomCompatFact{"operation", "validated-no-write"});
	return site;
}

struct RomCompatResourceRecord {
	uint32_t record_offset;
	uint32_t data_offset;
	uint32_t type;
	int16_t id;
};

static inline bool rom_compat_resource_records(
	const uint8_t *rom, size_t rom_size,
	std::vector<RomCompatResourceRecord> *records, std::string *detail)
{
	if (!rom_compat_range_fits(rom_size, 0x1a, 4)) {
		*detail = "resource-head pointer lies outside the decoded image";
		return false;
	}
	uint32_t cursor = rom_compat_be32(rom + 0x1a);
	if (!rom_compat_range_fits(rom_size, cursor, 6)) {
		*detail = "resource-head record lies outside the decoded image";
		return false;
	}
	const uint32_t header_size = rom[cursor + 5];
	if (header_size != 8) {
		*detail = "resource record header size is not the admitted parcels value 8";
		return false;
	}
	std::vector<uint32_t> seen;
	for (uint32_t count = 0; count < 512; ++count) {
		if (!rom_compat_range_fits(rom_size, cursor, 4)) {
			*detail = "resource chain link lies outside the decoded image";
			return false;
		}
		const uint32_t next = rom_compat_be32(rom + cursor);
		if (next == 0)
			return true;
		if (next > UINT32_MAX - header_size ||
		    !rom_compat_range_fits(rom_size, next + header_size, 14)) {
			*detail = "resource record lies outside the decoded image";
			return false;
		}
		cursor = next + header_size;
		for (size_t i = 0; i < seen.size(); ++i) {
			if (seen[i] == cursor) {
				*detail = "resource chain contains a cycle";
				return false;
			}
		}
		seen.push_back(cursor);
		RomCompatResourceRecord record;
		record.record_offset = cursor;
		record.data_offset = rom_compat_be32(rom + cursor + 4);
		record.type = rom_compat_be32(rom + cursor + 8);
		record.id = (int16_t)rom_compat_be16(rom + cursor + 12);
		if (record.data_offset >= rom_size) {
			*detail = "resource data offset lies outside the decoded image";
			return false;
		}
		records->push_back(record);
	}
	*detail = "resource chain exceeds the 512-record safety bound";
	return false;
}

static inline std::vector<RomCompatResourceRecord> rom_compat_resources_named(
	const std::vector<RomCompatResourceRecord> &records, uint32_t type, int16_t id,
	bool any_id = false)
{
	std::vector<RomCompatResourceRecord> matches;
	for (size_t i = 0; i < records.size(); ++i) {
		if (records[i].type == type && (any_id || records[i].id == id))
			matches.push_back(records[i]);
	}
	return matches;
}

static inline bool rom_compat_trap_entry(
	const uint8_t *rom, size_t rom_size, uint16_t trap,
	uint32_t *entry_offset, uint32_t *routine_offset)
{
	if (!rom_compat_range_fits(rom_size, 0x22, 4))
		return false;
	const uint32_t table = rom_compat_be32(rom + 0x22);
	const uint32_t index = trap > 0xa800 ? (trap & 0x3ffu) :
	                                          ((trap & 0xffu) + 0x400u);
	if (index > (UINT32_MAX - table) / 4u ||
	    !rom_compat_range_fits(rom_size, table + index * 4u, 4))
		return false;
	*entry_offset = table + index * 4u;
	*routine_offset = rom_compat_be32(rom + *entry_offset);
	return *routine_offset < rom_size;
}

static inline bool rom_compat_trap_span_uniquely_owned(
	const uint8_t *rom, size_t rom_size, uint32_t expected_entry,
	uint32_t routine_begin, uint32_t routine_size)
{
	if (!rom_compat_range_fits(rom_size, 0x22, 4) ||
	    !rom_compat_range_fits(rom_size, routine_begin, routine_size))
		return false;
	const uint32_t table = rom_compat_be32(rom + 0x22);
	if (!rom_compat_range_fits(rom_size, table, 0x500u * 4u))
		return false;
	const uint64_t routine_end = (uint64_t)routine_begin + routine_size;
	for (uint32_t index = 0; index < 0x500; ++index) {
		const uint32_t entry = table + index * 4u;
		const uint32_t target = rom_compat_be32(rom + entry);
		if ((uint64_t)target >= routine_begin && (uint64_t)target < routine_end &&
		    entry != expected_entry)
			return false;
	}
	return true;
}

static inline bool rom_compat_pattern_absent(
	const uint8_t *rom, uint32_t end, const uint8_t *pattern, uint32_t pattern_size,
	const char *site, std::vector<RomCompatError> &errors, const char *detail)
{
	const std::vector<uint32_t> matches =
		rom_compat_find_bytes(rom, 0, end, pattern, pattern_size);
	if (!matches.empty()) {
		rom_compat_error(errors, site, ROM_COMPAT_SCHEMA_UNKNOWN, detail);
		return false;
	}
	return true;
}

/* Reproduce find_rom_data()'s lenient selection rule without mutating the
 * image: first match in the declared window, otherwise first whole-image
 * match.  A semantic resolver may validate a longer body, but a mutating
 * production search must still select that same body. */
static inline bool rom_compat_production_first_match(
	const uint8_t *rom, uint32_t rom_size, uint32_t begin, uint32_t end,
	const uint8_t *pattern, uint32_t pattern_size, uint32_t *offset)
{
	const std::vector<uint32_t> declared = rom_compat_find_bytes(
		rom, begin, end, pattern, pattern_size);
	if (!declared.empty()) {
		*offset = declared[0];
		return true;
	}
	const std::vector<uint32_t> whole = rom_compat_find_bytes(
		rom, 0, rom_size, pattern, pattern_size);
	if (whole.empty())
		return false;
	*offset = whole[0];
	return true;
}

/* How a locator site is allowed to be SELECTED when its per-family
 * cross-check offset disagrees with what production's search picks (#980).
 * Each locator declares one of these instead of relying on an offset constant
 * to be the gate.  The assignments are measured across every ROM on hand
 * (v02.13, v02.21, v02.24, v02.27, v02.28) as (window matches / whole-image
 * matches), not asserted. */
enum RomCompatSelectionPolicy {
	/* The signature is selective across the whole 4 MiB image -- measured to
	 * match exactly once in every ROM on hand -- so the declared window is a
	 * family-relative reading aid, not the thing that makes selection safe.
	 * Production's whole-image fallback may therefore be trusted. */
	ROM_COMPAT_SELECT_IMAGE_UNIQUE,
	/* The signature repeats across the image (measured 4-5 whole-image hits)
	 * and only the declared window separates the intended one, which every
	 * family holds exactly once.  A match that exists ONLY outside the window
	 * is refused: that is the `cafpm-call-1` hazard shape, where production's
	 * lenient fallback would steer a live mutator into unrelated 68k ROM. */
	ROM_COMPAT_SELECT_WINDOW_UNIQUE,
	/* The signature is not selective at all -- `patch68k-reset` is a bare
	 * two-byte 68k RESET with 36-50 image-wide hits, `patch68k-ext-cache` and
	 * `patch68k-name-registry-policy` are four-byte patterns with 2-22 -- and
	 * the declared window holds zero matches in most families, so the site
	 * exists only as "whatever production's first match is".  Nothing can be
	 * derived: the per-family offset stays load-bearing and a drifted image is
	 * refused rather than guessed. */
	ROM_COMPAT_SELECT_PRODUCTION_FIRST
};

/* Slice 4 adds the complete ROM mutation set performed by
 * patch_nanokernel_boot() for the parcels/NewWorld acceptance profile.  The
 * existing CAFPM caller and PPC-to-68k tail sites remain the owners of those
 * writes; this slice adds the missing boot structure, derived stub, and every
 * other active write or load-bearing skip anchor. */
static inline RomCompatibilityPlan rom_compat_build_stage2_slice4(
	const uint8_t *rom, size_t rom_size,
	const uint8_t *rom_container, size_t rom_container_size,
	const RomCompatProfile &profile = RomCompatProfile())
{
	const RomCompatibilityPlan slice3 = rom_compat_build_stage2_slice3(
		rom, rom_size, rom_container, rom_container_size, profile);
	std::vector<RomCompatSite> sites(slice3.sites().begin(), slice3.sites().end());
	std::vector<RomCompatError> errors(slice3.errors().begin(), slice3.errors().end());
	const uint32_t nop = 0x60000000;

	if (rom == NULL || rom_size < 0x400000) {
		rom_compat_error(errors, "nkboot-input", ROM_COMPAT_INPUT_RANGE,
		                 "decoded ROM does not cover the 4 MiB NewWorld image");
		return RomCompatibilityPlan(sites, errors, "stage2-slice4", 45,
		                            rom_compat_slice4_required_sites());
	}
	const bool reset_valid = profile.reset_offset == 0x2a ||
	                         profile.reset_offset == 0xb4;
	const bool production_ram = profile.ram_base == 0 &&
	                            profile.ram_size == 0x10000000;
	const bool experimental_128m_ram = profile.experimental_128m_pmdt &&
	                                    profile.ram_base == 0 &&
	                                    profile.ram_size == 0x08000000;
	const bool coherent_guest_pagemap_ram = profile.coherent_guest_pagemap &&
	        !profile.experimental_128m_pmdt && profile.ram_base == 0 &&
	        NewWorldRamGuestPageMapCapacity(profile.ram_size, profile.ram_producer_only) &&
	        profile.trampoline_loader_gate && profile.nk_supervisor_gate &&
	        profile.newworld_memory_carve &&
	        rom_compat_be32(rom + 0x310004) == 0x0228000c;
	/* CAFPM stores the inclusive PMDT last-page field, not a byte size. The
	 * source's PageCount+1 walk proves 0xffff describes 0x10000 pages, so the
	 * guarded 0x8000-page profile must encode 0x7fff. This only makes the
	 * sealed transaction internally coherent; it proves neither bank geometry
	 * nor that a guest will boot. */
	const bool ram_valid = (!profile.experimental_128m_pmdt &&
	                       !profile.coherent_guest_pagemap && !profile.ram_producer_only && production_ram) ||
	                       (!profile.coherent_guest_pagemap && !profile.ram_producer_only && experimental_128m_ram) ||
	                       coherent_guest_pagemap_ram;
	const bool kdp_valid = profile.kernel_data_addr >= 0x8000 &&
	                       profile.kernel_data_addr <= UINT32_MAX - 0x12000 &&
	                       ((profile.kernel_data_addr + 0x2000) & 0xffff) == 0;
	const bool rom_base_valid = profile.rom_guest_base <= UINT32_MAX - 0x480000 &&
	                            (profile.rom_guest_base & 0xfffff) == 0;
	if (!reset_valid || !ram_valid || !kdp_valid || !rom_base_valid ||
	    profile.cafpm_stub_reservation != 0x88) {
		rom_compat_error(errors, "nkboot-profile", ROM_COMPAT_INPUT_RANGE,
		                 "boot profile geometry is outside the modeled NewWorld contract");
		return RomCompatibilityPlan(sites, errors, "stage2-slice4", 45,
		                            rom_compat_slice4_required_sites());
	}

	const uint32_t kdp = profile.kernel_data_addr;
	const uint32_t shmem_base = kdp & ~0x3fffu;
	const uint32_t sub_kdp_base = shmem_base - 0x8000u;
	const uint32_t page_count = profile.ram_size / 4096u;
	const uint32_t pgdesc_size = (page_count * 4u + 0xfffu) & ~0xfffu;
	if (sub_kdp_base < pgdesc_size) {
		rom_compat_error(errors, "nkboot-profile", ROM_COMPAT_INPUT_RANGE,
		                 "kernel-data geometry underflows the page-descriptor pool");
		return RomCompatibilityPlan(sites, errors, "stage2-slice4", 45,
		                            rom_compat_slice4_required_sites());
	}
	const uint32_t kmem_base = (sub_kdp_base - pgdesc_size) & ~0xffffu;
	const uint32_t htab_base = kdp + 0x2000u;
	const uint32_t kmem_end = htab_base + 0x10000u;
	if (kmem_end < kmem_base || ((kmem_end - kmem_base) & 0xffffu) != 0) {
		rom_compat_error(errors, "nkboot-profile", ROM_COMPAT_INPUT_RANGE,
		                 "kernel-memory geometry cannot be represented by the boot lis sequence");
		return RomCompatibilityPlan(sites, errors, "stage2-slice4", 45,
		                            rom_compat_slice4_required_sites());
	}
	const uint32_t kmem_total = kmem_end - kmem_base;
	const uint32_t nk_version_word = rom_compat_be32(rom + 0x310004);
	const bool v0213 = nk_version_word == 0x02130009;

	/* ConfigInfo publication at ROM+0x30d000.  Keep noncontiguous ownership: the
	 * reset vector is almost 4 KiB away from the five launch fields. */
	{
		static const uint32_t expected_head[] = {
			0x5fffe000, 0x68ffe000, 0x68fff000, 0x68080000, 0x68060000
		};
		bool valid = rom_compat_range_fits(rom_size, 0x30d09c, 20) &&
		             rom_compat_range_fits(rom_size, 0x30d360, 4) &&
		             rom_compat_range_fits(rom_size, 0x30dfd8, 4);
		for (size_t i = 0; valid && i < 5; ++i)
			valid = rom_compat_be32(rom + 0x30d09c + (uint32_t)i * 4) == expected_head[i];
		/* The reset field is either already cleared or still carries the
		 * OldWorld-style reset vector this plan overwrites; both are measured
		 * (v02.13 and v02.21 carry the vector, v02.24/27/28 carry zero). */
		const uint32_t reset_field = rom_compat_be32(rom + 0x30dfd8);
		valid = valid && rom_compat_be32(rom + 0x30d360) == 0xffffffff &&
		        (reset_field == 0x00000000 ||
		         reset_field == 0xffc00000u + profile.reset_offset);
		if (!valid) {
			rom_compat_error(errors, "nkboot-config-info", ROM_COMPAT_PREIMAGE,
			                 "ConfigInfo launch/reset fields are not the measured parcels schema");
		} else {
			RomCompatSite site;
			site.name = "nkboot-config-info";
			site.derivation = "fixed-ConfigInfo-layout+profile-values";
			site.consumer = "patch_nanokernel_boot/ROM boot structure publication";
			site.offset = 0x30d09c;
			site.expected_preimage = rom_compat_bytes(rom, 0x30d09c, 20);
			rom_compat_add_word_write(site, rom, 0x30d09c, kdp);
			rom_compat_add_word_write(site, rom, 0x30d0a0, kdp);
			rom_compat_add_word_write(site, rom, 0x30d0a4, kdp + 0x1000);
			rom_compat_add_word_write(site, rom, 0x30d0a8,
			                           profile.rom_guest_base + 0x480000);
			rom_compat_add_word_write(site, rom, 0x30d0ac,
			                           profile.rom_guest_base + 0x460000);
			rom_compat_add_word_write(site, rom, 0x30d360, 0);
			rom_compat_add_word_write(site, rom, 0x30dfd8,
			                           profile.rom_guest_base + profile.reset_offset);
			site.facts.push_back(RomCompatFact{
				"reset-offset", rom_compat_hex(profile.reset_offset)});
			sites.push_back(site);
		}
	}

	const RomCompatSite *riser = rom_compat_named_site(sites, "nk-ee-riser-space");
	const char *riser_schema = riser == NULL ? NULL :
		rom_compat_named_fact(*riser, "schema");
	if (riser_schema == NULL ||
	    strcmp(riser_schema, "branch-skipped-nop-reservation") != 0) {
		rom_compat_error(errors, "nkboot-schema", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "NanoKernel family lacks the derived EE riser reservation schema");
	}
	const char *runtime_parity = v0213 ? "prospective-derived-v02.13" :
		(nk_version_word == 0x0221000b ? "prospective-derived-v02.21" :
		 (nk_version_word == 0x0224000c ?
		  "prospective-derived-v02.24" : "current-v02.27-shape"));
	for (size_t i = 0; i < sites.size(); ++i) {
		if (sites[i].name == "cafpm-call-1" || sites[i].name == "cafpm-call-2" ||
		    sites[i].name == "ppc68k-dispatch-tail")
			sites[i].facts.push_back(RomCompatFact{"runtime-parity", runtime_parity});
	}

	/* Slice 1 intentionally resolves the v02.24 callers semantically even
	 * though today's mutator only carries v02.27 literals.  When one of those
	 * production literals is present, however, an earlier decoy must not make
	 * the still-active mutator write somewhere the plan does not own.
	 *
	 * Each check models the search production ACTUALLY performs for that site
	 * (#980's universal production-search-agreement post-condition).  The two
	 * CAFPM redirects are declared WINDOW_UNIQUE and their mutator counterpart
	 * is window-bounded (`find_rom_data_in_window`), because an exact `bl`
	 * displacement measured on one NanoKernel build means nothing outside its
	 * window: in v02.21 that literal occurs at 0x11d050 in unrelated 68k ROM
	 * and at 0x317bb8, with zero hits in the window.  The dispatch tail keeps
	 * the lenient production search it actually has. */
	{
		static const uint8_t cafpm1[] = {0x48,0x00,0xce,0xd5};
		static const uint8_t cafpm2[] = {0x48,0x00,0xce,0x51};
		static const uint8_t dispatch[] = {
			0x80,0x81,0x06,0x48, 0x81,0x01,0x05,0xa4, 0x81,0x21,0xf6,0x9c};
		struct SelectionCheck {
			const char *site;
			uint32_t begin;
			uint32_t end;
			const uint8_t *pattern;
			uint32_t size;
			RomCompatSelectionPolicy policy;
		};
		const SelectionCheck checks[] = {
			{"cafpm-call-1", 0x3124c0, 0x312500, cafpm1, sizeof(cafpm1),
			 ROM_COMPAT_SELECT_WINDOW_UNIQUE},
			{"cafpm-call-2", 0x312540, 0x312580, cafpm2, sizeof(cafpm2),
			 ROM_COMPAT_SELECT_WINDOW_UNIQUE},
			{"ppc68k-dispatch-tail", 0x310000, 0x320000, dispatch, sizeof(dispatch),
			 ROM_COMPAT_SELECT_IMAGE_UNIQUE}
		};
		for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
			const RomCompatSite *site = rom_compat_named_site(sites, checks[i].site);
			if (site == NULL)
				continue;
			uint32_t production = 0;
			bool found = false;
			if (checks[i].policy == ROM_COMPAT_SELECT_WINDOW_UNIQUE) {
				const std::vector<uint32_t> window = rom_compat_find_bytes(
					rom, checks[i].begin, checks[i].end,
					checks[i].pattern, checks[i].size);
				found = !window.empty();
				if (found)
					production = window[0];
			} else {
				found = rom_compat_production_first_match(
					rom, (uint32_t)rom_size, checks[i].begin, checks[i].end,
					checks[i].pattern, checks[i].size, &production);
			}
			if (found && production != site->offset) {
				rom_compat_error(errors, checks[i].site, ROM_COMPAT_AMBIGUOUS,
				                 "an earlier literal match would win the active production search");
			}
		}
	}

	/* Skip privileged SR/BAT/SDR setup and seed the real NewWorld kernel-memory
	 * geometry.  The semantic body moved outside the legacy search window but is
	 * globally unique in every admitted image. */
	{
		static const uint8_t body_pattern[] = {
			0x35,0x4a,0xff,0xfc, 0x7d,0x86,0x50,0x2e,
			0x7d,0x8b,0x51,0x2e, 0x41,0x81,0xff,0xf4};
		uint32_t body = 0;
		const bool later_entry = rom_compat_be32(rom + 0x310000) == 0x4800000c &&
			(nk_version_word == 0x0221000b || nk_version_word == 0x0224000c ||
			 nk_version_word == 0x0227000c || nk_version_word == 0x0228000c) &&
			rom_compat_be32(rom + 0x310008) == 0x04000000;
		const bool v0213_entry = v0213 &&
			rom_compat_be32(rom + 0x310000) == 0x48000008 &&
			rom_compat_be32(rom + 0x310008) == 0x4ed6b182;
		const bool entry_valid = rom_compat_range_fits(rom_size, 0x310000, 12) &&
			(later_entry || v0213_entry);
		if (!entry_valid) {
			rom_compat_error(errors, "nkboot-sr-init", ROM_COMPAT_PREIMAGE,
				                 "NanoKernel boot entry is not a measured versioned schema");
		} else if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, body_pattern, sizeof(body_pattern),
		        "nkboot-sr-init", errors, &body)) {
			uint32_t production_body = 0;
			uint32_t branch = 0;
			if (!rom_compat_production_first_match(
			        rom, (uint32_t)rom_size, 0x3101b0, 0x3105b0,
			        body_pattern, 8, &production_body) || production_body != body) {
				rom_compat_error(errors, "nkboot-sr-init", ROM_COMPAT_AMBIGUOUS,
				                 "production's eight-byte SR-init search selects a different body");
			} else if (!rom_compat_make_b(0x310008, body, &branch)) {
				rom_compat_error(errors, "nkboot-sr-init", ROM_COMPAT_BRANCH_REACH,
				                 "derived SR-init body is not reachable from the boot entry");
			} else {
				RomCompatSite site;
				site.name = "nkboot-sr-init";
				site.derivation = "versioned-entry+unique-loop-body+profile-memory-geometry";
				site.consumer = "patch_nanokernel_boot/SR-BAT skip and kernel-memory seed";
				site.offset = body;
				site.expected_preimage = rom_compat_bytes(rom, body, sizeof(body_pattern));
				std::vector<uint8_t> entry_post;
				rom_compat_put_be32(entry_post, nop);
				rom_compat_put_be32(entry_post, 0x38000000);
				site.writes.push_back(rom_compat_write(rom, 0x310000, 8, entry_post));
				rom_compat_add_word_write(site, rom, 0x310008, branch);
				std::vector<uint8_t> body_post;
				rom_compat_put_be32(body_post, 0x80202804);
				rom_compat_put_be32(body_post, 0x3da00000 | (kmem_base >> 16));
				rom_compat_put_be32(body_post, 0x3dc00001);
				rom_compat_put_be32(body_post, 0x3de00000 | (kmem_total >> 16));
				site.writes.push_back(rom_compat_write(rom, body, 16, body_post));
				site.facts.push_back(RomCompatFact{"kmem-base", rom_compat_hex(kmem_base)});
				site.facts.push_back(RomCompatFact{"kmem-bytes", rom_compat_hex(kmem_total)});
				sites.push_back(site);
			}
		}
	}

	uint32_t cpu_handler = 0;

	/* Primary PVR read: the declared window has one exact site even though a
	 * second raw mfpvr exists later in the NanoKernel. */
	{
		static const uint8_t pattern[] = {0x7d,0x9f,0x42,0xa6};
		const std::vector<uint32_t> matches = rom_compat_find_bytes(
			rom, 0x3103b0, 0x3108b0, pattern, sizeof(pattern));
		if (matches.empty()) {
			rom_compat_error(errors, "nkboot-pvr-primary", ROM_COMPAT_MISSING,
			                 "primary PVR read is absent from its semantic window");
		} else if (matches.size() != 1) {
			rom_compat_error(errors, "nkboot-pvr-primary", ROM_COMPAT_AMBIGUOUS,
			                 "primary PVR read window has unexpected cardinality");
		} else {
			const uint32_t base = matches[0];
			static const uint32_t later_context[] = {
				0x7d9f42a6, 0x558c001d, 0x40820020,
				0x7c1503a6, 0x7c1403a6, 0x7c1183a6,
				0x7c1383a6, 0x7c1583a6, 0x7c1783a6};
			static const uint32_t v0213_context[] = {
				0x7d9f42a6, 0x91810f60, 0x558c843e,
				0x8161064c, 0x39410f70, 0x39200024,
				0x2c0c0001, 0x396b0f48, 0x418208c0};
			const uint32_t *context = v0213 ? v0213_context : later_context;
			const uint32_t context_size = v0213 ? sizeof(v0213_context) :
				(uint32_t)sizeof(later_context);
			bool valid = rom_compat_range_fits(rom_size, base, context_size);
			for (size_t i = 0; valid && i < context_size / 4; ++i)
				valid = rom_compat_be32(rom + base + (uint32_t)i * 4) == context[i];
			if (!valid) {
				rom_compat_error(errors, "nkboot-pvr-primary", ROM_COMPAT_PREIMAGE,
				                 "primary PVR context is not the measured parcels schema");
			} else {
				RomCompatSite site;
				site.name = "nkboot-pvr-primary";
				site.derivation = v0213 ?
					"unique-semantic-window+v02.13-CPU-table-branch" :
					"unique-semantic-window+instruction-context";
				site.consumer = "patch_nanokernel_boot/theoretical PVR load and CPU data";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, context_size);
				rom_compat_add_word_write(site, rom, base, 0x8180281c);
				if (v0213) {
					uint32_t handler = 0;
					const uint32_t table = profile.nanokernel_begin +
						(rom_compat_be32(rom + base + 28) & 0xffffu);
					static const uint32_t raw_table[] = {
						0x00001000, 0x00008000, 0x00008000,
						0x00200020, 0x00010040, 0x00400020,
						0x00200020, 0x00080008, 0x01000002};
					static const uint32_t post_table[] = {
						0x00001000, 0x00008000, 0x00008000,
						0x00200020, 0x00000020, 0x00200020,
						0x00200020, 0x00080008, 0x00800002};
					bool table_valid = table == 0x310f48 &&
						rom_compat_range_fits(rom_size, table, sizeof(raw_table)) &&
						rom_compat_branch_target(
							rom_compat_be32(rom + base + 32), base + 32, &handler) &&
						handler == 0x31108c;
					for (size_t i = 0; table_valid && i < 9; ++i)
						table_valid = rom_compat_be32(rom + table + (uint32_t)i * 4) ==
							raw_table[i];
					if (!table_valid) {
						rom_compat_error(errors, "nkboot-pvr-primary", ROM_COMPAT_PREIMAGE,
						                 "v02.13 CPU table/handler relation is not exact");
					} else {
						rom_compat_add_word_write(site, rom, base + 32, 0x480008c0);
						for (size_t i = 0; i < 9; ++i)
							rom_compat_add_word_write(
								site, rom, table + (uint32_t)i * 4, post_table[i]);
						site.facts.push_back(RomCompatFact{"cpu-table", rom_compat_hex(table)});
						site.facts.push_back(RomCompatFact{"cpu-handler", rom_compat_hex(handler)});
						cpu_handler = handler;
					}
				}
				sites.push_back(site);
			}
		}
	}

	/* Derive the family-specific CPU handler. */
	if (!v0213) {
		/* Production searches four bytes (`cmpwi r12,1`), which is unique in
		 * the NanoKernel in every ROM measured; the two words that follow are
		 * an `addi r11,r11,d` and a `beq +d` whose displacements move with the
		 * build, so validate their SHAPE rather than one family's literals. */
		static const uint8_t chain[] = {0x2c,0x0c,0x00,0x01};
		uint32_t chain_base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, profile.nanokernel_begin, profile.nanokernel_end,
		        chain, sizeof(chain), "nkboot-cpu-handler", errors, &chain_base)) {
			uint32_t production_chain = 0;
			if (!rom_compat_range_fits(rom_size, chain_base, 12) ||
			    (rom_compat_be32(rom + chain_base + 4) & 0xffff0000u) != 0x396b0000u ||
			    (rom_compat_be32(rom + chain_base + 8) & 0xffff0003u) != 0x41820000u) {
				rom_compat_error(errors, "nkboot-cpu-handler", ROM_COMPAT_PREIMAGE,
				                 "CPU-detect chain is not the measured cmpwi/addi/beq schema");
			} else if (!rom_compat_production_first_match(
			        rom, (uint32_t)rom_size, 0x310000, 0x320000,
			        chain, 4, &production_chain) || production_chain != chain_base) {
				rom_compat_error(errors, "nkboot-cpu-handler", ROM_COMPAT_AMBIGUOUS,
				                 "production's four-byte CPU-detect search selects a different chain");
			} else if (!rom_compat_branch_target(
			        rom_compat_be32(rom + chain_base + 8), chain_base + 8,
			        &cpu_handler) || cpu_handler < profile.nanokernel_begin ||
			    cpu_handler >= profile.nanokernel_end) {
				rom_compat_error(errors, "nkboot-cpu-handler", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 "CPU detect branch does not derive an in-NanoKernel handler");
				cpu_handler = 0;
			}
		}
	} else if (cpu_handler != 0) {
		static const uint8_t handler_schema[] = {
			0x35,0x29,0xff,0xfc, 0x7d,0x8b,0x48,0x2e,
			0x7d,0x8a,0x49,0x2e, 0x41,0x81,0xff,0xf4};
		if (!rom_compat_range_fits(rom_size, cpu_handler, sizeof(handler_schema)) ||
		    memcmp(rom + cpu_handler, handler_schema, sizeof(handler_schema)) != 0) {
			rom_compat_error(errors, "nkboot-cpu-handler", ROM_COMPAT_PREIMAGE,
			                 "v02.13 CPU handler body is not the measured schema");
			cpu_handler = 0;
		}
	}

	/* The DEC write is the middle word of this same three-write neutralization.
	 * Keep one owner so the intended plan cannot overlap itself. */
	if (cpu_handler != 0) {
		static const uint8_t pattern[] = {
			0x7d,0x13,0x43,0xa6, 0x3d,0x00,0x00,0x04,
			0x7d,0x00,0x03,0xa6, 0x39,0x00,0x00,0x00,
			0x7d,0x00,0x02,0xa6};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, pattern, sizeof(pattern),
		        "nkboot-sprg3-mq-dec", errors, &base)) {
			/* The sequence's job is to belong to the DERIVED CPU handler; its
			 * exact delta inside that handler moves with the build (measured
			 * 0x38 on v02.13 and v02.21, 0x68 on v02.24/27/28). */
			const uint32_t dec_write = cpu_handler + 0x70;
			const bool relation_valid =
				base >= cpu_handler && base - cpu_handler < 0x200 &&
				(!v0213 || (rom_compat_range_fits(rom_size, dec_write, 4) &&
				 rom_compat_be32(rom + dec_write) == 0x650700a0));
			if (!relation_valid) {
				rom_compat_error(errors, "nkboot-sprg3-mq-dec", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 "SPRG3/MQ sequence is disconnected from the derived CPU handler");
			} else {
				RomCompatSite site;
				site.name = "nkboot-sprg3-mq-dec";
				site.derivation = "CPU-detect-branch+unique-handler-sequence";
				site.consumer = "patch_nanokernel_boot/SPRG3-MQ-DEC neutralization";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
				rom_compat_add_word_write(site, rom, base, nop);
				rom_compat_add_word_write(site, rom, base + 8, nop);
				rom_compat_add_word_write(site, rom, base + 16, nop);
				if (v0213)
					rom_compat_add_word_write(site, rom, dec_write, nop);
				site.facts.push_back(RomCompatFact{"cpu-handler", rom_compat_hex(cpu_handler)});
				site.facts.push_back(RomCompatFact{"dec-write", rom_compat_hex(dec_write)});
				sites.push_back(site);
			}
		}

		static const uint8_t msr_pattern[] = {0x7d,0xc0,0x00,0xa6};
		const std::vector<uint32_t> msr_matches = rom_compat_find_bytes(
			rom, 0, (uint32_t)rom_size, msr_pattern, sizeof(msr_pattern));
		/* Production takes the first whole-image `mfmsr r14`; require that it
		 * lands inside the derived CPU handler rather than at a pinned delta
		 * (measured 0x7c on v02.13, 0x80 on v02.21, 0xb0 on v02.24/27/28). */
		const uint32_t expected_msr = v0213 ? cpu_handler + 0x7c :
			(msr_matches.empty() ? 0 : msr_matches[0]);
		const bool msr_in_handler = !msr_matches.empty() &&
			msr_matches[0] >= cpu_handler && msr_matches[0] - cpu_handler < 0x200;
		if (msr_matches.empty()) {
			rom_compat_error(errors, "nkboot-msr", ROM_COMPAT_MISSING,
			                 "CPU-handler MSR read is absent");
		} else if ((!v0213 && !msr_in_handler) ||
		           (v0213 && std::find(msr_matches.begin(), msr_matches.end(),
		                                expected_msr) == msr_matches.end())) {
			rom_compat_error(errors, "nkboot-msr", ROM_COMPAT_AMBIGUOUS,
			                 "an earlier whole-image MSR decoy would win production selection");
		} else {
			static const uint32_t context[] = {
				0x7dc000a6, 0x55ce01ca, 0x71ce0040, 0x61cf1012};
			bool valid = rom_compat_range_fits(rom_size, expected_msr, 16);
			for (size_t i = 0; valid && i < 4; ++i)
				valid = rom_compat_be32(rom + expected_msr + (uint32_t)i * 4) == context[i];
			if (!valid) {
				rom_compat_error(errors, "nkboot-msr", ROM_COMPAT_PREIMAGE,
				                 "CPU-handler MSR context is not the measured schema");
			} else {
				RomCompatSite site;
				site.name = "nkboot-msr";
				site.derivation = "CPU-handler-relation+production-first-match";
				site.consumer = "patch_nanokernel_boot/MSR neutralization";
				site.offset = expected_msr;
				site.expected_preimage = rom_compat_bytes(rom, expected_msr, 16);
				rom_compat_add_word_write(site, rom, expected_msr, 0x39c00000);
				sites.push_back(site);
			}
		}
	}

	{
		static const uint8_t pattern[] = {
			0x39,0x21,0x03,0x60, 0x7d,0x33,0x43,0xa6, 0x39,0x01,0x04,0x20};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, pattern, sizeof(pattern),
		        "nkboot-sprg3-secondary", errors, &base)) {
			RomCompatSite site;
			site.name = "nkboot-sprg3-secondary";
			site.derivation = "unique-instruction-sequence";
			site.consumer = "patch_nanokernel_boot/secondary SPRG3 neutralization";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
			rom_compat_add_word_write(site, rom, base + 4, nop);
			sites.push_back(site);
		}
	}

	/* Match production's first-two pvr2 selection exactly, while rejecting a
	 * changed cardinality that would make that order mean something else. */
	{
		static const uint8_t pvr2[] = {
			0x7e,0xff,0x42,0xa6, 0x56,0xf7,0x84,0x3e};
		static const uint8_t pvr3[] = {
			0x7e,0x5f,0x42,0xa6, 0x56,0x52,0x84,0x3e};
		static const uint8_t pvr4[] = {
			0x7d,0x3f,0x42,0xa6, 0x55,0x29,0x84,0x3e};
		const std::vector<uint32_t> pvr2_matches = rom_compat_find_bytes(
			rom, profile.nanokernel_begin, profile.nanokernel_end, pvr2, sizeof(pvr2));
		const std::vector<uint32_t> pvr3_matches = rom_compat_find_bytes(
			rom, 0, (uint32_t)rom_size, pvr3, sizeof(pvr3));
		const std::vector<uint32_t> pvr4_matches = rom_compat_find_bytes(
			rom, 0, (uint32_t)rom_size, pvr4, sizeof(pvr4));
		const size_t expected_pvr2_count = v0213 ? 2 : 3;
		if (pvr2_matches.size() != expected_pvr2_count) {
			rom_compat_error(errors, "nkboot-pvr-secondary", pvr2_matches.empty() ?
			                 ROM_COMPAT_MISSING : ROM_COMPAT_AMBIGUOUS,
			                 "secondary r23 PVR signature cardinality disagrees with the version schema");
		} else if (!pvr3_matches.empty()) {
			rom_compat_error(errors, "nkboot-pvr3-exclusion", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "optional r18 PVR mutation is present but not in an admitted schema");
		} else if (pvr4_matches.size() != 1) {
			rom_compat_error(errors, "nkboot-pvr-secondary", pvr4_matches.empty() ?
			                 ROM_COMPAT_MISSING : ROM_COMPAT_AMBIGUOUS,
			                 "secondary r9 PVR signature is not unique");
		} else {
			RomCompatSite site;
			site.name = "nkboot-pvr-secondary";
			site.derivation = "production-first-two+versioned-cardinality+unique-r9-site";
			site.consumer = "patch_nanokernel_boot/secondary theoretical PVR loads";
			site.offset = pvr2_matches[0];
			site.expected_preimage = rom_compat_bytes(rom, pvr2_matches[0], sizeof(pvr2));
			rom_compat_add_word_write(site, rom, pvr2_matches[0], 0x82e0281c);
			rom_compat_add_word_write(site, rom, pvr2_matches[1], 0x82e0281c);
			rom_compat_add_word_write(site, rom, pvr4_matches[0], 0x8120281c);
			if (!v0213)
				site.facts.push_back(RomCompatFact{
					"unmodified-third-r23", rom_compat_hex(pvr2_matches[2])});
			site.facts.push_back(RomCompatFact{
				"r9-site", rom_compat_hex(pvr4_matches[0])});
			sites.push_back(site);
		}
	}

	/* These three searches are load-bearing even though the parcels/NewWorld
	 * branch intentionally leaves the instructions intact. */
	{
		static const uint8_t pattern[] = {
			0x7d,0x19,0x02,0xa6, 0x55,0x16,0x81,0xde, 0x55,0x08,0x00,0x1e};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, pattern, sizeof(pattern),
		        "nkboot-sdr1-skip-anchor", errors, &base)) {
			RomCompatSite site;
			site.name = "nkboot-sdr1-skip-anchor";
			site.derivation = "unique-instruction-sequence";
			site.consumer = "patch_nanokernel_boot/NewWorld real-SDR1 skip decision";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
			site.facts.push_back(RomCompatFact{"operation", "validated-no-write"});
			sites.push_back(site);
		}
	}
	{
		static const uint8_t pattern[] = {
			0x36,0xd6,0xff,0xfc, 0x7e,0xe8,0xb1,0x2e, 0x41,0x81,0xff,0xf8};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, pattern, sizeof(pattern),
		        "nkboot-pgtb-skip-anchor", errors, &base)) {
			/* The loop tail is a relative `bl` whose displacement identifies
			 * the build; it stays an exact per-schema value so a cross-family
			 * collage is still refused. */
			const uint32_t tail = rom_compat_be32(rom + base + 12);
			const uint32_t expected_tail = v0213 ? 0x48002aa5 :
				(nk_version_word == 0x0221000b ? 0x480031dd :
				 (nk_version_word == 0x0224000c ? 0x480035c1 : 0x480035e1));
			if (tail != expected_tail) {
				rom_compat_error(errors, "nkboot-pgtb-skip-anchor", ROM_COMPAT_PREIMAGE,
				                 "page-table loop tail disagrees with the NanoKernel version schema");
			} else {
				RomCompatSite site;
				site.name = "nkboot-pgtb-skip-anchor";
				site.derivation = "unique-loop+versioned-tail";
				site.consumer = "patch_nanokernel_boot/NewWorld real-HTAB skip decision";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, 16);
				site.facts.push_back(RomCompatFact{"operation", "validated-no-write"});
				sites.push_back(site);
			}
		}
	}
	{
		static const uint8_t pattern[] = {
			0x97,0xfd,0x00,0x04, 0x3b,0xff,0x10,0x00, 0x4b,0xff,0xff,0xdc};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, pattern, sizeof(pattern),
		        "nkboot-page-desc-skip-anchor", errors, &base)) {
			RomCompatSite site;
			site.name = "nkboot-page-desc-skip-anchor";
			site.derivation = "unique-page-descriptor-loop";
			site.consumer = "patch_nanokernel_boot/NewWorld descriptor-build skip decision";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
			site.facts.push_back(RomCompatFact{"operation", "validated-no-write"});
			sites.push_back(site);
		}
	}

	/* v02.13 takes the older SR/BAT-load branch.  Derive production's first
	 * caller now; nkboot-sr-load2 below owns both this NOP and its own BLR. */
	uint32_t v0213_sr_load_caller = 0;
	{
		static const uint8_t old_sr_load[] = {
			0x7c,0x00,0x04,0xac, 0x83,0x9d,0x00,0x00, 0x93,0x81,0x05,0xe8};
		if (!v0213) {
			rom_compat_pattern_absent(rom, (uint32_t)rom_size, old_sr_load,
			                          sizeof(old_sr_load), "nkboot-sr-load-exclusion", errors,
			                          "legacy SR/BAT-load mutation is present in a parcels plan");
		} else {
			static const uint8_t caller_anchor[] = {
				0x3e,0xd6,0xff,0xff, 0x41,0x81,0xff,0xdc,
				0xb2,0xc8,0x00,0x02};
			const std::vector<uint32_t> bodies = rom_compat_find_bytes(
				rom, profile.nanokernel_begin, profile.nanokernel_end,
				old_sr_load, sizeof(old_sr_load));
			const std::vector<uint32_t> anchors = rom_compat_find_bytes(
				rom, profile.nanokernel_begin, profile.nanokernel_end,
				caller_anchor, sizeof(caller_anchor));
			std::vector<uint32_t> callers;
			if (bodies.size() == 1 && anchors.size() == 1) {
				for (uint32_t pc = anchors[0] + (uint32_t)sizeof(caller_anchor);
				     pc + 4 <= profile.nanokernel_end; pc += 4) {
					const uint32_t branch = rom_compat_be32(rom + pc);
					uint32_t target = 0;
					if ((branch >> 26) == 18 &&
					    rom_compat_branch_target(branch, pc, &target) &&
					    target == bodies[0])
						callers.push_back(pc);
				}
			}
			if (bodies.size() != 1 || anchors.size() != 1 || callers.size() != 3 ||
			    callers[0] != 0x311ba8) {
				rom_compat_error(errors, "nkboot-sr-load-exclusion",
				                 bodies.empty() || anchors.empty() || callers.empty() ?
				                 ROM_COMPAT_MISSING : ROM_COMPAT_AMBIGUOUS,
				                 "v02.13 SR/BAT-load caller relation is not exact");
			} else
				v0213_sr_load_caller = callers[0];
		}
	}

	/* Complete the existing CAFPM redirect ownership with its 34-instruction
	 * destination.  The branch back to CAFPM is derived, not pinned to v02.27. */
	{
		const RomCompatSite *call1 = rom_compat_named_site(sites, "cafpm-call-1");
		const RomCompatSite *call2 = rom_compat_named_site(sites, "cafpm-call-2");
		uint32_t target1 = 0, target2 = 0;
		const bool calls_valid = call1 != NULL && call2 != NULL &&
			call1->expected_preimage.size() == 4 && call2->expected_preimage.size() == 4 &&
			rom_compat_bl_target(rom_compat_be32(&call1->expected_preimage[0]),
			                     call1->offset, &target1) &&
			rom_compat_bl_target(rom_compat_be32(&call2->expected_preimage[0]),
			                     call2->offset, &target2) && target1 == target2;
		if (!calls_valid) {
			rom_compat_error(errors, "nkboot-cafpm-stub", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "CAFPM callers do not derive one shared destination");
		} else if (!rom_compat_range_fits(
		               rom_size, profile.cafpm_redirect_offset,
		               profile.cafpm_stub_reservation) ||
		           !rom_compat_filler_is_free(
		               rom, rom_size, profile.cafpm_redirect_offset,
		               profile.cafpm_stub_reservation)) {
			rom_compat_error(errors, "nkboot-cafpm-stub", ROM_COMPAT_PREIMAGE,
			                 "CAFPM stub reservation is not free zero/kckc filler");
		} else {
			uint32_t callword = 0;
			if (!rom_compat_make_bl(profile.cafpm_redirect_offset + 30 * 4,
			                        target1, &callword)) {
				rom_compat_error(errors, "nkboot-cafpm-stub", ROM_COMPAT_BRANCH_REACH,
				                 "derived CAFPM entry is not reachable from the stub");
			} else {
				static const uint32_t stub_prefix[] = {
					0x7c0802a6, 0x90010910, 0x3d000000, 0x6108ffff,
					0x91010920, 0x39200002, 0x91210924, 0x91010928,
					0x39200200, 0x9121092c, 0x91010930, 0x91210934,
					0x39010920, 0x91010080, 0x39210930, 0x91210088,
					0x91210090, 0x91210098, 0x912100a0, 0x912100a8,
					0x912100b0, 0x912100b8, 0x912100c0, 0x912100c8,
					0x912100d0, 0x912100d8, 0x912100e0, 0x912100e8,
					0x912100f0, 0x912100f8
				};
				std::vector<uint8_t> post;
				for (size_t i = 0; i < sizeof(stub_prefix) / sizeof(stub_prefix[0]); ++i) {
					uint32_t word = stub_prefix[i];
					if (experimental_128m_ram) {
						/* Preserve the full-segment PTE_Range_Rel sentinels: only
						 * PMDT[0] describes physical RAM. `ori` after its store
						 * reconstructs 0000ffff, rather than `li -1`'s ffffffff. */
						if (i == 2) word = 0x39007fff;       /* li r8, 0x7fff */
						if (i == 3) word = 0x91010920;       /* PMDT[0] count */
						if (i == 4) word = 0x6108ffff;       /* r8 = 0x0000ffff */
					}
					rom_compat_put_be32(post, word);
				}
				rom_compat_put_be32(post, callword);
				rom_compat_put_be32(post, 0x80010910);
				rom_compat_put_be32(post, 0x7c0803a6);
				rom_compat_put_be32(post, 0x4e800020);
				RomCompatSite site;
				site.name = "nkboot-cafpm-stub";
				site.derivation = "fixed-free-reservation+CAFPM-caller-derived-target";
				site.consumer = "patch_nanokernel_boot/SegMap-PMDT adapter";
				site.offset = profile.cafpm_redirect_offset;
				site.reservation_size = profile.cafpm_stub_reservation;
				site.expected_preimage = rom_compat_bytes(
					rom, site.offset, site.reservation_size);
				site.writes.push_back(rom_compat_write(
					rom, site.offset, site.reservation_size, post));
				site.facts.push_back(RomCompatFact{"cafpm-target", rom_compat_hex(target1)});
				site.facts.push_back(RomCompatFact{
					"pmdt-page-count", rom_compat_hex(experimental_128m_ram ? page_count : 0x10000u)});
				site.facts.push_back(RomCompatFact{
					"pmdt-ram-last-page", rom_compat_hex((experimental_128m_ram ? page_count : 0x10000u) - 1u)});
				site.facts.push_back(RomCompatFact{
					"pmdt-sentinel-last-page", "0x0000ffff"});
				if (profile.coherent_guest_pagemap) {
                    site.facts.push_back(RomCompatFact{"execution-owner", "unused-legacy-aperture; real-Trampoline-guest-PageMap"});
                    site.facts.push_back(RomCompatFact{"configured-page-count", rom_compat_hex(page_count)});
                }
                site.facts.push_back(RomCompatFact{"runtime-parity", runtime_parity});
				sites.push_back(site);
			}
		}
	}

	{
		static const uint8_t later_pattern[] = {
			0x7e,0xd5,0xe8,0x50, 0x81,0x01,0x06,0xb4, 0x55,0x08,0x10,0x3a};
		static const uint8_t v0213_pattern[] = {
			0x81,0x01,0x06,0xb4, 0x7e,0xd5,0xe8,0x50,
			0x55,0x08,0x10,0x3a, 0x7c,0x16,0x40,0x40,
			0x3a,0x76,0x00,0x04, 0x56,0x73,0xf0,0xbe};
		const uint8_t *pattern = v0213 ? v0213_pattern : later_pattern;
		const uint32_t pattern_size = v0213 ? sizeof(v0213_pattern) :
			(uint32_t)sizeof(later_pattern);
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, pattern, pattern_size,
		        "nkboot-page-desc-cap", errors, &base)) {
			const uint32_t cap_hi = (page_count + 0xffffu) >> 16;
			if (cap_hi == 0 || cap_hi > 0xffff) {
				rom_compat_error(errors, "nkboot-page-desc-cap", ROM_COMPAT_INPUT_RANGE,
				                 "RAM size cannot be encoded by the descriptor-loop cap");
			} else {
				RomCompatSite site;
				site.name = "nkboot-page-desc-cap";
				site.derivation = v0213 ?
					"unique-v02.13-loop-clamp+profile-RAM-size" :
					"unique-loop-clamp+profile-RAM-size";
				site.consumer = "patch_nanokernel_boot/page-descriptor loop bound";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, pattern_size);
				rom_compat_add_word_write(
					site, rom, base + (v0213 ? 0 : 4), 0x3d000000 | cap_hi);
				site.facts.push_back(RomCompatFact{"cap-pages", rom_compat_hex(cap_hi << 16)});
				sites.push_back(site);
			}
		}
	}

	{
		static const uint8_t pattern[] = {
			0x83,0xa1,0x05,0xe8, 0x57,0x7c,0x3e,0x78,
			0x7f,0xbd,0xe0,0x2e, 0x57,0x7c,0xa4,0x3e,
			0xa3,0xdd,0x00,0x00, 0x48,0x00,0x00,0x08,
			0xa7,0xdd,0x00,0x08, 0xa3,0xfd,0x00,0x02};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, pattern, sizeof(pattern),
		        "nkboot-sr-load2", errors, &base)) {
			uint32_t production_base = 0;
			if (!rom_compat_production_first_match(
			        rom, (uint32_t)rom_size, 0x310000, 0x320000,
			        pattern, 12, &production_base) || production_base != base) {
				rom_compat_error(errors, "nkboot-sr-load2", ROM_COMPAT_AMBIGUOUS,
				                 "production's twelve-byte SR-load search selects a different body");
			} else {
				RomCompatSite site;
				site.name = "nkboot-sr-load2";
				site.derivation = "production-first-match+unique-segment-register-load-body";
				site.consumer = "patch_nanokernel_boot/segment-register load suppression";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
				rom_compat_add_word_write(site, rom, base, 0x4e800020);
				if (v0213) {
					if (v0213_sr_load_caller == 0) {
						rom_compat_error(errors, "nkboot-sr-load2", ROM_COMPAT_MISSING,
						                 "validated v02.13 SR/BAT-load caller is unavailable");
					} else {
						rom_compat_add_word_write(
							site, rom, v0213_sr_load_caller, nop);
						site.facts.push_back(RomCompatFact{
							"legacy-sr-load-caller",
							rom_compat_hex(v0213_sr_load_caller)});
					}
				}
				sites.push_back(site);
			}
		}
	}

	/* Performance-monitor probing contains eight noncontiguous mtspr/mfspr
	 * pairs.  Scan the same 64-word body as production and reject additions,
	 * deletions, or a mismatched paired read. */
	{
		static const uint8_t anchor[] = {
			0x7e,0x58,0xeb,0xa6, 0x7e,0x53,0x90,0xf8, 0x7e,0x78,0xea,0xa6};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, anchor, sizeof(anchor),
		        "nkboot-pm-check", errors, &base)) {
			static const int sprs[] = {952, 953, 954, 955, 956, 957, 958, 959};
			static const uint32_t expected_indices[] = {0, 4, 9, 14, 23, 27, 32, 40};
			bool valid = rom_compat_range_fits(rom_size, base, 66 * 4);
			std::vector<uint32_t> selected;
			for (size_t s = 0; valid && s < 8; ++s) {
				const int spr = sprs[s];
				const uint32_t mtspr = 0x7e4003a6 |
					((uint32_t)(spr & 0x1f) << 16) | ((uint32_t)(spr & 0x3e0) << 6);
				const uint32_t mfspr = 0x7e6002a6 |
					((uint32_t)(spr & 0x1f) << 16) | ((uint32_t)(spr & 0x3e0) << 6);
				std::vector<uint32_t> indices;
				for (uint32_t i = 0; i < 64; ++i) {
					if (rom_compat_be32(rom + base + i * 4) == mtspr)
						indices.push_back(i);
				}
				if (indices.size() != 1 || indices[0] != expected_indices[s] ||
				    rom_compat_be32(rom + base + (indices[0] + 2) * 4) != mfspr)
					valid = false;
				else
					selected.push_back(indices[0]);
			}
			if (!valid || selected.size() != 8) {
				rom_compat_error(errors, "nkboot-pm-check", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 "performance-monitor SPR pair set is not the exact measured schema");
			} else {
				RomCompatSite site;
				site.name = "nkboot-pm-check";
				site.derivation = "unique-body+exact-eight-SPR-pairs";
				site.consumer = "patch_nanokernel_boot/performance-monitor neutralization";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, 66 * 4);
				for (size_t i = 0; i < selected.size(); ++i) {
					rom_compat_add_word_write(site, rom, base + selected[i] * 4, nop);
					rom_compat_add_word_write(site, rom, base + (selected[i] + 2) * 4, nop);
				}
				sites.push_back(site);
			}
		}
	}

	/* v02.13's legacy handoff is already owned by ppc68k-dispatch-tail. */
	{
		static const uint8_t old_jump[] = {
			0x7d,0x92,0x43,0xa6, 0x7d,0x5a,0x03,0xa6, 0x7d,0x7b,0x03,0xa6};
		if (!v0213) {
			rom_compat_pattern_absent(rom, (uint32_t)rom_size, old_jump, sizeof(old_jump),
			                          "nkboot-jump68k-exclusion", errors,
			                          "legacy PPC-to-68k mutation branch is present in a parcels plan");
		} else {
			const std::vector<uint32_t> matches = rom_compat_find_bytes(
				rom, profile.nanokernel_begin, profile.nanokernel_end,
				old_jump, sizeof(old_jump));
			const RomCompatSite *dispatch = rom_compat_named_site(
				sites, "ppc68k-dispatch-tail");
			if (matches.size() != 1 || dispatch == NULL ||
			    dispatch->derivation != "v02.13-tail+caller-branch-relation") {
				rom_compat_error(errors, "nkboot-jump68k-exclusion",
				                 matches.empty() ? ROM_COMPAT_MISSING : ROM_COMPAT_AMBIGUOUS,
				                 "v02.13 legacy handoff is not owned by the measured dispatch schema");
			}
		}
	}

	/* A version word plus one local discriminator is not a schema.  Couple the
	 * measured NK family across independently derived consumers and the ROM's
	 * Trampoline component so a cross-version collage cannot claim COMPLETE. */
	{
		const RomCompatSite *cafpm = rom_compat_named_site(sites, "nkboot-cafpm-stub");
		const RomCompatSite *dispatch = rom_compat_named_site(sites, "ppc68k-dispatch-tail");
		const RomCompatSite *pvr = rom_compat_named_site(sites, "nkboot-pvr-secondary");
		const RomCompatSite *sr2 = rom_compat_named_site(sites, "nkboot-sr-load2");
		const RomCompatSite *pm = rom_compat_named_site(sites, "nkboot-pm-check");
		const RomCompatSite *tramp = rom_compat_named_site(sites, "trampoline-elf");
		const bool v24 = nk_version_word == 0x0224000c;
		const bool v0221 = nk_version_word == 0x0221000b;
		const char *expected_cafpm = v0213 ? "0x0031c3c8" :
			(v0221 ? "0x0031deb8" : (v24 ? "0x0031e618" : "0x0031f3b8"));
		const char *expected_r9 = v0213 ? "0x00316654" :
			(v0221 ? "0x00317630" : (v24 ? "0x00317a50" : "0x00318670"));
		const uint32_t expected_sr2 = v0213 ? 0x313c1c :
			(v0221 ? 0x314860 : (v24 ? 0x314da0 : 0x314dc0));
		const uint32_t expected_pm = v0213 ? 0x315058 :
			(v0221 ? 0x316058 : (v24 ? 0x316480 : 0x316890));
		const uint16_t expected_kdp_disp = v0221 ? 0xf6cc : (v24 ? 0xf6bc : 0xf69c);
		const char *expected_tramp = v0213 ? "v02.13" :
			(v0221 ? "v02.21" :
			 (nk_version_word == 0x0228000c ? "v02.28" : "v02.24/v02.27"));
		const char *cafpm_target = cafpm == NULL ? NULL :
			rom_compat_named_fact(*cafpm, "cafpm-target");
		const char *r9 = pvr == NULL ? NULL : rom_compat_named_fact(*pvr, "r9-site");
		const char *tramp_schema = tramp == NULL ? NULL :
			rom_compat_named_fact(*tramp, "schema");
		const bool dispatch_valid = dispatch != NULL && (v0213 ?
			(dispatch->offset == 0x311bf0 &&
			 dispatch->derivation == "v02.13-tail+caller-branch-relation") :
			(dispatch->expected_preimage.size() >= 12 &&
			 (rom_compat_be32(&dispatch->expected_preimage[8]) & 0xffff) ==
			 expected_kdp_disp));
		struct VersionedSite {
			const char *name;
			uint32_t v0213_offset;
			uint32_t v0221_offset;
			uint32_t v24_offset;
			uint32_t later_offset;
		};
		const VersionedSite versioned_sites[] = {
			{"adb-native-completion", 0x0010b96, 0x00a512, 0x0097e2, 0x0098a2},
			{"nk-virt2phys", 0x313414, 0x313f20, 0x314440, 0x314420},
			{"nk-ppc-exception-mode", 0x3133c4, 0x313ec4, 0x3143e4, 0x3143c4},
			{"nk-save-fpu", 0x312eec, 0x3139cc, 0x313eec, 0x313ecc},
			{"nk-restore-fpu-trap", 0x312e38, 0x313918, 0x313e38, 0x313e18},
			{"nk-trap-return-tail", 0x31f89c, 0x3228a0, 0x32362c, 0x3244d8},
			{"nk-irq-post-leg", 0x31a8e8, 0x3238b8, 0x324658, 0x325518},
			{"nk-fe0a-selector-0a", 0x316b28, 0x317cc0, 0x3180e4, 0x318cf8},
			{"nk-fe0a-selector-0x11", 0x316ebc, 0x31821c, 0x318650, 0x319264},
			{"nk-fe0a-page-lookup", 0x317474, 0x3189b4, 0x318dec, 0x319a00},
			{"nk-fe0a-kernel-write", 0x316fe8, 0x3183e8, 0x31881c, 0x319430}
		};
		bool versioned_sites_valid = true;
		for (size_t i = 0; i < sizeof(versioned_sites) / sizeof(versioned_sites[0]); ++i) {
			if (v0213 && versioned_sites[i].v0213_offset == 0)
				continue;
			const RomCompatSite *site = rom_compat_named_site(sites, versioned_sites[i].name);
			const uint32_t expected = v0213 ? versioned_sites[i].v0213_offset :
				(v0221 ? versioned_sites[i].v0221_offset :
				 (v24 ? versioned_sites[i].v24_offset : versioned_sites[i].later_offset));
			/* ROM 8.8.1 carries the exact v02.27 NanoKernel with the earlier
			 * 68k ADB completion offset (0x0097e2); keep v02.28 pinned to 0x0098a2. */
			const bool v0227_881_adb =
				nk_version_word == 0x0227000c &&
				strcmp(versioned_sites[i].name, "adb-native-completion") == 0 &&
				site != NULL && site->offset == 0x0097e2;
			if (site == NULL || (site->offset != expected && !v0227_881_adb))
				versioned_sites_valid = false;
		}
		if (cafpm_target == NULL || strcmp(cafpm_target, expected_cafpm) != 0 ||
		    !dispatch_valid || r9 == NULL || strcmp(r9, expected_r9) != 0 ||
		    sr2 == NULL || sr2->offset != expected_sr2 ||
		    pm == NULL || pm->offset != expected_pm ||
		    tramp_schema == NULL || strcmp(tramp_schema, expected_tramp) != 0 ||
		    !versioned_sites_valid) {
			rom_compat_error(errors, "nkboot-schema", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "the complete covered ROM/NanoKernel/Trampoline site vector does not form one measured version family");
		}
	}

	rom_compat_validate_overlaps(sites, errors);
	return RomCompatibilityPlan(sites, errors, "stage2-slice4",
	                            45, rom_compat_slice4_required_sites());
}

static inline bool rom_compat_all_words_are(const uint8_t *rom, size_t rom_size,
	                                          uint32_t offset, uint32_t size,
	                                          uint32_t expected)
{
	if ((size & 3u) != 0 || !rom_compat_range_fits(rom_size, offset, size))
		return false;
	for (uint32_t i = 0; i < size; i += 4) {
		if (rom_compat_be32(rom + offset + i) != expected)
			return false;
	}
	return true;
}

static inline std::vector<uint8_t> rom_compat_emul_entry_routine(
	uint32_t dispatch_field, uint32_t flags_load_word = 0x80e10660)
{
	static const uint32_t prefix[] = {
		0x7c2903a6, 0x80202818, 0x38210001, 0x90202818,
		0x80202804, 0x90c10018, 0x7cc902a6, 0x90c10004,
		0x80c1065c, 0x90e6013c, 0x91060144, 0x9126014c,
		0x91460154, 0x9166015c, 0x91860164, 0x91a6016c,
		0x7da00026
	};
	static const uint32_t suffix[] = {
		0x7d4803a6, 0x7d8a6378, 0x3d600002, 0x616bf072,
		0x50e7deb4, 0x4e800020
	};
	std::vector<uint8_t> post;
	for (size_t i = 0; i < sizeof(prefix) / sizeof(prefix[0]); ++i)
		rom_compat_put_be32(post, prefix[i]);
	rom_compat_put_be32(post, flags_load_word);
	rom_compat_put_be32(post, 0x7d8802a6);
	rom_compat_put_be32(post, 0x50e74001);
	rom_compat_put_be32(post, 0x81410000 | dispatch_field);
	for (size_t i = 0; i < sizeof(suffix) / sizeof(suffix[0]); ++i)
		rom_compat_put_be32(post, suffix[i]);
	return post;
}

/* Slice 5 adds the complete active patch_68k_emul() transaction for the
 * admitted parcels/NewWorld family.  It deliberately models the build-time
 * EMULATED_PPC split as an explicit profile input. */
static inline RomCompatibilityPlan rom_compat_build_stage2_slice5(
	const uint8_t *rom, size_t rom_size,
	const uint8_t *rom_container, size_t rom_container_size,
	const RomCompatProfile &profile = RomCompatProfile())
{
	const RomCompatibilityPlan slice4 = rom_compat_build_stage2_slice4(
		rom, rom_size, rom_container, rom_container_size, profile);
	std::vector<RomCompatSite> sites(slice4.sites().begin(), slice4.sites().end());
	std::vector<RomCompatError> errors(slice4.errors().begin(), slice4.errors().end());
	static const size_t required_count = 53;

	if (rom == NULL || rom_size < 0x400000) {
		return RomCompatibilityPlan(sites, errors, "stage2-slice5", required_count,
		                            rom_compat_slice5_required_sites());
	}
	const bool v0213 = rom_compat_be32(rom + 0x310004) == 0x02130009;
	const bool v0221 = rom_compat_be32(rom + 0x310004) == 0x0221000b;

	/* Production searches for only the first three TWI slots and then replaces
	 * the complete sixteen-entry vector.  Validate the full measured vector so
	 * an anchor-compatible but structurally different tail cannot be clobbered. */
	{
		static const uint8_t pattern[] = {
			0x0f,0xff,0x00,0x00, 0x0f,0xff,0x00,0x01, 0x0f,0xff,0x00,0x02};
		uint32_t base = 0;
		if (rom_compat_find_unique_site_pattern(
		        rom, 0, (uint32_t)rom_size, pattern, sizeof(pattern),
		        "emul-entry-vector", errors, &base)) {
			uint32_t production_base = 0;
			bool valid = base == 0x36e8c0 && rom_compat_production_first_match(
				rom, (uint32_t)rom_size, 0x36e600, 0x36ea00,
				pattern, sizeof(pattern), &production_base) && production_base == base &&
				rom_compat_range_fits(rom_size, base, 64);
			/* Every slot is sequential except slot 14, which some builds
			 * publish as a duplicate of slot 13.  The value is a per-schema
			 * discriminator and stays exact: sequential on v02.13 and v02.21,
			 * duplicated on v02.24, v02.27 and v02.28. */
			for (uint32_t i = 0; valid && i < 16; ++i) {
				const uint32_t expected = 0x0fff0000u + i -
					(!v0213 && !v0221 && i == 14 ? 1u : 0u);
				valid = rom_compat_be32(rom + base + i * 4) == expected;
			}
			if (!valid) {
				rom_compat_error(errors, "emul-entry-vector", ROM_COMPAT_PREIMAGE,
				                 "production-selected TWI vector is not the exact versioned sixteen-slot schema");
			} else {
				static const uint32_t targets[] = {
					0x36f900, 0x36fa00, 0x36fb00, 0x36fc00, 0, 0x36fd00};
				std::vector<uint8_t> post;
				bool reachable = true;
				for (uint32_t i = 0; i < 16; ++i) {
					uint32_t word = 0;
					if (i < 6 && targets[i] != 0)
						reachable = reachable && rom_compat_make_b(base + i * 4, targets[i], &word);
					rom_compat_put_be32(post, word);
				}
				if (!reachable) {
					rom_compat_error(errors, "emul-entry-vector", ROM_COMPAT_BRANCH_REACH,
					                 "one or more emulator entry routines are not reachable");
				} else {
					RomCompatSite site;
					site.name = "emul-entry-vector";
					site.derivation = "production-first-match+exact-sixteen-slot-schema";
					site.consumer = "patch_68k_emul/TWI entry-vector replacement";
					site.offset = base;
					site.expected_preimage = rom_compat_bytes(rom, base, 64);
					site.writes.push_back(rom_compat_write(rom, base, 64, post));
					sites.push_back(site);
				}
			}
		}
	}

	/* FE40..FE79 are 58 genuine ROM dispatcher rows.  Every row must load the
	 * same DR field and branch to the same ROM handler before the build-specific
	 * SheepShaver bridge replaces the region. */
	{
		const uint32_t base = 0x3ff200;
		const uint32_t row_count = 3 + M68K_EMUL_OP_SELECTOR_COUNT;
		const uint32_t size = row_count * 8;
		const uint32_t expected_handler = v0213 ? 0x36d750 : 0x36d760;
		bool valid = rom_compat_range_fits(rom_size, base, size);
		for (uint32_t i = 0; valid && i < row_count; ++i) {
			const uint32_t pc = base + i * 8 + 4;
			const uint32_t branch = rom_compat_be32(rom + pc);
			uint32_t target = 0;
			valid = rom_compat_be32(rom + base + i * 8) == 0x80bf0808 &&
			        (branch & 0xfc000003) == 0x48000000 &&
			        rom_compat_branch_target(branch, pc, &target) &&
			        target == expected_handler;
		}
		if (!valid) {
			rom_compat_error(errors, "emul-opcode-bridge", ROM_COMPAT_PREIMAGE,
			                 "catalog-sized dispatcher rows do not form the measured parcels schema");
		} else {
			std::vector<uint8_t> post;
			bool reachable = true;
			if (profile.emulated_ppc) {
				for (uint32_t i = 0; i < row_count; ++i) {
					rom_compat_put_be32(post, 0x18000000u + i);
					uint32_t branch = 0;
					reachable = reachable &&
						rom_compat_make_b(base + i * 8 + 4, 0x366084, &branch);
					rom_compat_put_be32(post, branch);
				}
			} else {
				static const uint32_t first_words[] = {
					0x80002824, 0x80002828, 0x00dead00};
				for (uint32_t i = 0; i < row_count; ++i) {
					rom_compat_put_be32(post, i < 3 ? first_words[i] : 0x38a00000u + i - 3);
					uint32_t branch = 0;
					const uint32_t target = i < 2 ? 0x36f800 : (i == 2 ? 0x00beef00 : 0x36f808);
					if (i == 2)
						branch = target;
					else
						reachable = reachable &&
							rom_compat_make_b(base + i * 8 + 4, target, &branch);
					rom_compat_put_be32(post, branch);
				}
			}
			if (!reachable) {
				rom_compat_error(errors, "emul-opcode-bridge", ROM_COMPAT_BRANCH_REACH,
				                 "host-op bridge target is not reachable");
			} else {
				RomCompatSite site;
				site.name = "emul-opcode-bridge";
				site.derivation = "fixed-emul-opcode-table+catalog-sized-DR-schema";
				site.consumer = "patch_68k_emul/host opcode bridge";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, size);
				site.writes.push_back(rom_compat_write(rom, base, size, post));
				site.facts.push_back(RomCompatFact{
					"build-profile", profile.emulated_ppc ? "emulated-ppc" : "native-ppc"});
				site.facts.push_back(RomCompatFact{"rows", rom_compat_hex(row_count)});
				if (!profile.emulated_ppc) {
					const uint32_t helper = 0x36f800;
					if (!rom_compat_all_words_are(rom, rom_size, helper, 20, 0x60000000)) {
						rom_compat_error(errors, "emul-opcode-bridge", ROM_COMPAT_PREIMAGE,
						                 "native-PPC return helper space is not five NOP words");
					} else {
						std::vector<uint8_t> helper_post;
						static const uint32_t words[] = {
							0x7c0803a6, 0x4e800020, 0x8000282c,
							0x7c0803a6, 0x4e800020};
						for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
							rom_compat_put_be32(helper_post, words[i]);
						site.writes.push_back(rom_compat_write(
							rom, helper, 20, helper_post));
						site.facts.push_back(RomCompatFact{"return-helper", rom_compat_hex(helper)});
					}
				}
				sites.push_back(site);
			}
		}
	}

	/* Five same-shaped entry routines occupy measured NOP reservations; only
	 * the KDP dispatch-field load differs. */
	{
		struct Routine {
			const char *name;
			const char *consumer;
			uint32_t offset;
			uint32_t dispatch_field;
		};
		static const Routine routines[] = {
			{"emul-start-routine", "patch_68k_emul/emulator-start entry", 0x36f900, 0x05f0},
			{"emul-mixed-mode-routine", "patch_68k_emul/Mixed-Mode entry", 0x36fa00, 0x05f4},
			{"emul-reset-routine", "patch_68k_emul/reset-FC1E entry", 0x36fb00, 0x05f8},
			{"emul-fe0a-routine", "patch_68k_emul/FE0A entry", 0x36fc00, 0x05fc},
			{"emul-fe0f-routine", "patch_68k_emul/FE0F entry", 0x36fd00, 0x0604}
		};
		for (size_t i = 0; i < sizeof(routines) / sizeof(routines[0]); ++i) {
			const uint32_t size = 27 * 4;
			if (!rom_compat_all_words_are(
			        rom, rom_size, routines[i].offset, size, 0x60000000)) {
				rom_compat_error(errors, routines[i].name, ROM_COMPAT_PREIMAGE,
				                 "fixed emulator-entry reservation is not exactly 27 NOP words");
				continue;
			}
			/* The admitted v2 Reset/FC1E path owns flags at EWA=SPRG0/KDP - 0x10;
			 * +0x660 is only the old-NK compatibility interface.  Override this
			 * one observed veneer so Gary Reset cannot replace valid v2 EWA flags
			 * with a permanent zero; legacy families and unobserved veneers retain
			 * their measured +0x660 contract. */
			const bool v2_reset_flags = v0213 && routines[i].offset == 0x36fb00;
			const uint32_t flags_load_word = v2_reset_flags ? 0x80e1fff0 : 0x80e10660;
			const std::vector<uint8_t> post = rom_compat_emul_entry_routine(
				routines[i].dispatch_field, flags_load_word);
			RomCompatSite site;
			site.name = routines[i].name;
			site.derivation = "fixed-reservation+exact-27-NOP-preimage";
			site.consumer = routines[i].consumer;
			site.offset = routines[i].offset;
			site.reservation_size = size;
			site.expected_preimage = rom_compat_bytes(rom, site.offset, size);
			site.writes.push_back(rom_compat_write(rom, site.offset, size, post));
			site.facts.push_back(RomCompatFact{
				"dispatch-field", rom_compat_hex(routines[i].dispatch_field)});
			site.facts.push_back(RomCompatFact{
				"flags-source", v2_reset_flags ? "v2-ewa-minus-0x10" : "legacy-kdp-plus-0x660"});
			sites.push_back(site);
		}
	}

	/* Production selects the first word-aligned bclr 5,8 in the DR window.
	 * Parcels place the exact return sequence immediately after it, so the
	 * OldWorld absolute-branch repair is intentionally a validated no-write. */
	{
		uint32_t bclr = 0;
		for (uint32_t offset = 0x370000; offset + 4 <= 0x380000; offset += 4) {
			if (rom_compat_be32(rom + offset) == 0x4ca80020) {
				bclr = offset;
				break;
			}
		}
		static const uint8_t dr_return[] = {
			0x80,0xbf,0x08,0x14, 0x53,0x19,0x4d,0xac, 0x7c,0xa8,0x03,0xa6};
		if (bclr == 0) {
			rom_compat_error(errors, "emul-dr-interrupt-return", ROM_COMPAT_MISSING,
			                 "DR window contains no bclr 5,8 selector");
		} else if (bclr != 0x377840) {
			rom_compat_error(errors, "emul-dr-interrupt-return", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "first DR bclr is not at the admitted parcels offset");
		} else {
			const uint32_t loc = bclr + 4;
			uint32_t branch_target = 0;
			const bool has_branch = rom_compat_branch_target(
				rom_compat_be32(rom + loc), loc, &branch_target);
			if (has_branch || !rom_compat_range_fits(rom_size, bclr, 32) ||
			    memcmp(rom + loc, dr_return, sizeof(dr_return)) != 0) {
				rom_compat_error(errors, "emul-dr-interrupt-return", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 "first DR bclr does not fall directly into the parcels return sequence");
			} else {
				RomCompatSite site;
				site.name = "emul-dr-interrupt-return";
				site.derivation = "production-first-bclr+adjacent-return-sequence";
				site.consumer = "patch_68k_emul/NewWorld DR return no-write branch";
				site.offset = bclr;
				site.expected_preimage = rom_compat_bytes(rom, bclr, 32);
				site.facts.push_back(RomCompatFact{"operation", "validated-no-write"});
				site.facts.push_back(RomCompatFact{"return-body", rom_compat_hex(loc)});
				sites.push_back(site);
			}
		}
	}

	rom_compat_validate_overlaps(sites, errors);
	return RomCompatibilityPlan(sites, errors, "stage2-slice5", required_count,
	                            rom_compat_slice5_required_sites());
}

/* Slice 6 completes the mutation/no-write transaction selected by the current
 * default NewWorld patch_68k() profile.  It remains a resolver only: all
 * postimages are immutable plan data and the input ROM/container are untouched. */
inline RomCompatibilityPlan rom_compat_build_stage2_slice6(
	const uint8_t *rom, size_t rom_size,
	const uint8_t *rom_container, size_t rom_container_size,
	const RomCompatProfile &profile = RomCompatProfile())
{
	const RomCompatibilityPlan slice5 = rom_compat_build_stage2_slice5(
		rom, rom_size, rom_container, rom_container_size, profile);
	std::vector<RomCompatSite> sites(slice5.sites().begin(), slice5.sites().end());
	std::vector<RomCompatError> errors(slice5.errors().begin(), slice5.errors().end());
	static const size_t required_count = 88;

	if (rom == NULL || rom_size != 0x400000) {
		rom_compat_error(errors, "patch68k-default-profile", ROM_COMPAT_INPUT_RANGE,
		                 "patch_68k coverage requires one decoded 4 MiB NewWorld image");
		return RomCompatibilityPlan(sites, errors, "stage2-slice6", required_count,
		                            rom_compat_slice6_required_sites());
	}

	const RomCompatSite *completion = rom_compat_named_site(sites, "adb-native-completion");
	const RomCompatSite *v2p = rom_compat_named_site(sites, "nk-virt2phys");
	const bool v24 = completion != NULL && completion->offset == 0x97e2 &&
		(v2p == NULL || v2p->offset == 0x314440);
	const bool later = completion != NULL && completion->offset == 0x98a2;
	/* ROM 8.8.1 pairs the exact v02.27 NanoKernel (nk-virt2phys=0x314420)
	 * with the earlier 68k ADB completion veneer at 0x97e2. */
	const bool v27_adb97e2 = completion != NULL && completion->offset == 0x97e2 &&
		v2p != NULL && v2p->offset == 0x314420;
	const RomCompatSite *trampoline = rom_compat_named_site(sites, "trampoline-elf");
	const char *trampoline_schema = trampoline == NULL ? NULL :
		rom_compat_named_fact(*trampoline, "schema");
	const bool v28 = later && trampoline_schema != NULL &&
		strcmp(trampoline_schema, "v02.28") == 0;
	const bool v27 = (later || v27_adb97e2) && trampoline_schema != NULL &&
		strcmp(trampoline_schema, "v02.24/v02.27") == 0;
	const bool v0213 = completion != NULL && completion->offset == 0x10b96 &&
		trampoline_schema != NULL && strcmp(trampoline_schema, "v02.13") == 0;
	const bool v0221 = completion != NULL && completion->offset == 0xa512 &&
		trampoline_schema != NULL && strcmp(trampoline_schema, "v02.21") == 0;
	/* The resource-map head (header word 0x1a) and the trap table (header word
	 * 0x22) are READ FROM the image by every consumer below, so pinning them
	 * to a per-family constant only re-asserts data the ROM already supplied
	 * (#980).  What has to hold is that both are STRUCTURALLY usable, which is
	 * family-free.  Identity is still required -- this site PUBLISHES a schema
	 * fact and must never name a family it has not measured -- but it comes
	 * from the content-schema facts below, not from re-asserted header words. */
	const uint32_t resource_map_head = rom_compat_be32(rom + 0x1a);
	const uint32_t trap_table_base = rom_compat_be32(rom + 0x22);
	const bool header_tables_usable =
		rom_compat_range_fits(rom_size, resource_map_head, 0x100u) &&
		rom_compat_range_fits(rom_size, trap_table_base, 0x500u * 4u);
	auto owner_at = [&](const char *name, uint32_t expected) -> bool {
		const RomCompatSite *owner = rom_compat_named_site(sites, name);
		return owner != NULL && owner->offset == expected;
	};
	const bool allocation_profile_valid =
		owner_at("check-load-patch-space", 0x2fcf00) &&
		owner_at("zero-scrap-patch-space", 0x2fcf80) &&
		owner_at("put-scrap-patch-space", 0x2fcfc0) &&
		owner_at("get-scrap-patch-space", 0x2fd000) &&
		owner_at("volume-mount-patch-space", kVolumeMountStubOffset) &&
		owner_at("address-map-patch-space", 0x2fd118) &&
		owner_at("time-manager-patch-space", 0x2fd240) &&
		owner_at("irq-post-patch-space", 0x2fd280);
	const bool admitted_ram =
		(!profile.experimental_128m_pmdt && !profile.coherent_guest_pagemap && !profile.ram_producer_only && profile.ram_base == 0 &&
		 profile.ram_size == 0x10000000) ||
		(profile.experimental_128m_pmdt && !profile.coherent_guest_pagemap && !profile.ram_producer_only && profile.ram_base == 0 &&
		 profile.ram_size == 0x08000000) ||
		(profile.coherent_guest_pagemap && !profile.experimental_128m_pmdt &&
		 profile.ram_base == 0 && NewWorldRamGuestPageMapCapacity(profile.ram_size, profile.ram_producer_only) && v28 &&
		 profile.trampoline_loader_gate && profile.nk_supervisor_gate);
	const bool profile_valid =
		(v0213 || v0221 || v24 || v27 || v28) && header_tables_usable &&
		profile.rom_guest_base == 0x50000000 &&
		admitted_ram &&
		profile.heavy_newworld_identity && profile.newworld_memory_carve &&
		profile.ee_riser_enabled &&
		profile.native_display && profile.adb_hle_bridge &&
		profile.time_manager_traps && profile.suppress_classic_via_interrupts &&
		!profile.boot_stack_patch && !profile.diagnostic_rom_pokes &&
		profile.lenient_patch_search && allocation_profile_valid;
	if (!profile_valid) {
		rom_compat_error(errors, "patch68k-default-profile", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 "profile is not the current HEAVY NewWorld acceptance patch_68k configuration");
	} else {
		RomCompatSite site;
		site.name = "patch68k-default-profile";
		site.derivation = "explicit-default-profile+admitted-NanoKernel-schema";
		site.consumer = "patch_68k/default NewWorld control flow";
		site.address_space = "profile";
		site.facts.push_back(RomCompatFact{"schema", v0213 ? "v02.13" :
			(v0221 ? "v02.21" :
			 (v24 ? "v02.24" : (v28 ? "v02.28" : "v02.27")))});
		site.facts.push_back(RomCompatFact{"RAMBase", rom_compat_hex(profile.ram_base)});
		site.facts.push_back(RomCompatFact{"RAMSize", rom_compat_hex(profile.ram_size)});
		site.facts.push_back(RomCompatFact{"lenient-search", "required"});
		sites.push_back(site);
	}

	/* Locator selection, by DECLARED POLICY rather than a per-family offset
	 * (#980).  `selected()` reproduces production's declared-window-first,
	 * whole-image-fallback search and then decides whether the offset that
	 * search picked may be admitted.
	 *
	 * The per-family constant is a CROSS-CHECK, not a gate.  When production's
	 * first match equals it, nothing changes -- that is the path every
	 * admitted family takes today, so their plans are unaffected.  When the
	 * two disagree the site is still admissible, but only under the policy the
	 * site DECLARES, plus one universal post-condition:
	 *
	 *   production-search agreement -- the admitted offset IS production's own
	 *   selection, so a semantic resolver can never disagree with the mutator.
	 *   (Structural here: `offset` comes out of the production search itself.)
	 *
	 * The policies, and the measurement behind each assignment, are in
	 * RomCompatSelectionPolicy above.  ROM_COMPAT_SELECT_WINDOW_UNIQUE is what
	 * refuses the `cafpm-call-1` hazard shape -- a signature whose only match
	 * lies OUTSIDE its declared window, where a live mutator would write into
	 * unrelated 68k ROM.  Whole-image uniqueness alone would have accepted
	 * that; only a site that declares its signature image-selective may fall
	 * back to the whole image. */
	auto selected_by = [&](const char *name, RomCompatSelectionPolicy policy,
	                       uint32_t begin, uint32_t end,
	                       const uint8_t *pattern, uint32_t size,
	                       uint32_t expected, uint32_t *offset) -> bool {
		if (!rom_compat_production_first_match(
		        rom, (uint32_t)rom_size, begin, end, pattern, size, offset)) {
			rom_compat_error(errors, name, ROM_COMPAT_MISSING,
			                 "production-selected pattern is absent");
			return false;
		}
		if (*offset == expected)
			return true;
		if (policy == ROM_COMPAT_SELECT_PRODUCTION_FIRST) {
			rom_compat_error(errors, name, ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "production first match is outside the admitted parcels schema");
			return false;
		}
		const std::vector<uint32_t> in_window =
			rom_compat_find_bytes(rom, begin, end, pattern, size);
		if (in_window.size() == 1 && in_window[0] == *offset)
			return true;
		if (policy == ROM_COMPAT_SELECT_IMAGE_UNIQUE && in_window.empty()) {
			const std::vector<uint32_t> whole =
				rom_compat_find_bytes(rom, 0, (uint32_t)rom_size, pattern, size);
			if (whole.size() == 1 && whole[0] == *offset)
				return true;
		}
		rom_compat_error(errors, name, ROM_COMPAT_AMBIGUOUS,
		                 "production first match is neither the admitted parcels offset "
		                 "nor the unique match this site's selection policy allows");
		return false;
	};
	/* Most locators declare an image-selective signature: a multi-byte
	 * instruction sequence measured to match exactly once in every ROM on
	 * hand, whose declared window is a family-relative reading aid rather than
	 * the thing that makes the selection safe. */
	auto selected = [&](const char *name, uint32_t begin, uint32_t end,
	                    const uint8_t *pattern, uint32_t size,
	                    uint32_t expected, uint32_t *offset) -> bool {
		return selected_by(name, ROM_COMPAT_SELECT_IMAGE_UNIQUE, begin, end,
		                   pattern, size, expected, offset);
	};
	auto absent = [&](const char *name, const uint8_t *pattern, uint32_t size) -> bool {
		if (!rom_compat_find_bytes(rom, 0, (uint32_t)rom_size, pattern, size).empty()) {
			rom_compat_error(errors, name, ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "default no-write pattern unexpectedly exists in the admitted image");
			return false;
		}
		return true;
	};

	/* RESET -> NOP. */
	{
		static const uint8_t pattern[] = {0x4e,0x70};
		uint32_t base = 0;
		if (selected_by("patch68k-reset", ROM_COMPAT_SELECT_PRODUCTION_FIRST,
		                0xc8, 0x120, pattern, sizeof(pattern),
		                v0213 ? 0x10a : 0xba, &base)) {
			RomCompatSite site;
			site.name = "patch68k-reset";
			site.derivation = "production-first-match+admitted-offset";
			site.consumer = "patch_68k/remove 68k RESET";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
			rom_compat_add_halfword_write(site, rom, base, 0x4e71);
			sites.push_back(site);
		}
	}

	/* Authentic HEAVY UniversalInfo fields plus the complete AddrMap reservation. */
	{
		static const uint8_t pattern[] = {0x3f,0xff,0x04,0x00};
		const uint32_t expected = v0213 ? 0x16348 : (v24 ? 0xe0c8 : 0xe198);
		uint32_t signature = 0;
		if (selected("patch68k-universal-info", 0x14000, 0x18000,
		             pattern, sizeof(pattern), expected, &signature) && signature >= 0x14) {
			const uint32_t base = signature - 0x14;
			if (!rom_compat_range_fits(rom_size, base, 0x64)) {
				rom_compat_error(errors, "patch68k-universal-info", ROM_COMPAT_INPUT_RANGE,
				                 "UniversalInfo record does not cover every patched field");
			} else {
				RomCompatSite site;
				site.name = "patch68k-universal-info";
				site.derivation = "production-first-signature+record-relative-schema";
				site.consumer = "patch_68k/authentic NewWorld UniversalInfo";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, 0x64);
				const uint32_t fields[][2] = {
					{0x00, 0x2fd118u + 10u * 4u - base},
					{0x10, 0x48007f1a}, {0x14, 0x3fff0400},
					{0x18, 0x00000000}, {0x1c, 0x40000000},
					{0x24, 0xc001bf00}, {0x28, 0x00040061},
					{0x58, 0x30350000}, {0x60, 0x00000190}
				};
				for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i)
					rom_compat_add_word_write(site, rom, base + fields[i][0], fields[i][1]);
				sites.push_back(site);
			}
		}

		RomCompatSite *addr = rom_compat_named_site(sites, "address-map-patch-space");
		if (addr == NULL) {
			rom_compat_error(errors, "address-map-patch-space", ROM_COMPAT_MISSING,
			                 "Slice 2 allocation owner is absent");
		} else {
			std::vector<uint8_t> post(0x128, 0);
			const int indexes[] = {-10,-9,-4,-2,-1,0,2,3,4,24,25,34,38,39,43,48};
			const uint32_t values[] = {
				0x0300001c,0x000108c4,0x00300000,0x11010000,
				0xf8000000,0xffc00000,0xf3016000,0xf3012000,
				0xf3012000,0xf3018000,0xf3010000,0xf3011000,
				0xf3015000,0xf3014000,0xf3000000,0xf8000000};
			for (size_t i = 0; i < sizeof(indexes) / sizeof(indexes[0]); ++i) {
				const uint32_t at = (uint32_t)((indexes[i] + 10) * 4);
				post[at] = (uint8_t)(values[i] >> 24);
				post[at + 1] = (uint8_t)(values[i] >> 16);
				post[at + 2] = (uint8_t)(values[i] >> 8);
				post[at + 3] = (uint8_t)values[i];
			}
			addr->writes.push_back(rom_compat_write(rom, 0x2fd118, 0x128, post));
			addr->facts.push_back(RomCompatFact{"slice6-owner", "patch_68k/NewWorld AddrMap"});
		}
	}

	/* Three guest VIA initializers are intentionally left intact. */
	{
		static const uint8_t p1[] = {0x08,0x00,0x00,0x02,0x67,0x00,0x00,0x2c,0x24,0x68,0x00,0x08};
		static const uint8_t p2[] = {0x24,0x68,0x00,0x08,0x00,0x12,0x00,0x30,0x4e,0x71};
		static const uint8_t p3[] = {0x22,0x68,0x00,0x08,0x28,0x3c,0x20,0x00,0x01,0x00};
		uint32_t a = 0, b = 0, c = 0;
		if (selected("patch68k-via-init-policy", 0xe000, 0x15000, p1, sizeof(p1),
		             v0213 ? 0x11d88 : (v24 ? 0xaa08 : 0xaad8), &a) &&
		    selected("patch68k-via-init-policy", 0xa000, 0x10000, p2, sizeof(p2),
		             v0213 ? 0x10874 : (v24 ? 0x94c4 : 0x9584), &b) &&
		    selected("patch68k-via-init-policy", 0xa000, 0x10000, p3, sizeof(p3),
		             v0213 ? 0x10920 : (v24 ? 0x9570 : 0x9630), &c)) {
			RomCompatSite site = rom_compat_no_write_site(
				"patch68k-via-init-policy", "patch_68k/NewWorld native VIA initialization",
				"three-production-first-matches+NewWorld-retirement", rom, a, sizeof(p1));
			site.facts.push_back(RomCompatFact{"via-init-2", rom_compat_hex(b)});
			site.facts.push_back(RomCompatFact{"via-init-3", rom_compat_hex(c)});
			sites.push_back(site);
		}
	}

	/* Skip RunDiags and publish the derived BootGlobs pointer. v02.13 and
	 * v02.21 share the early two-BRA.L startup schema; later parcels have an
	 * adjacent stack load that must also be neutralized. */
	{
		static const uint8_t primary[] = {0x60,0xff,0x00,0x0c};
		static const uint8_t alternate[] = {0x74,0x00,0x2f,0x0e};
		uint32_t base = 0;
		bool schema = absent("patch68k-run-diags", primary, sizeof(primary));
		if (v0213 || v0221) {
			const std::vector<uint32_t> early =
				rom_compat_find_early_run_diags_calls(rom, 0xb0, 0x130);
			if (early.size() != 1 ||
			    early[0] != (v0213 ? 0x10cU : 0xbcU)) {
				rom_compat_error(errors, "patch68k-run-diags",
				                 early.empty() ? ROM_COMPAT_MISSING : ROM_COMPAT_AMBIGUOUS,
				                 "early two-BRA.L RunDiags call boundary is not unique");
				schema = false;
			} else {
				base = early[0] + 10;
			}
		} else {
			uint32_t alt = 0;
			schema = schema && selected(
				"patch68k-run-diags", 0xd0, 0xf0,
				alternate, sizeof(alternate), 0xde, &alt);
			base = alt - 8;
			/* Later layouts replace one BRA.L plus the following two-byte a6
			 * clobber. Exact adjacency keeps this eight-byte overwrite bounded. */
			if (schema && rom_compat_be16(rom + base + 6) != 0x2c57) {
				rom_compat_error(errors, "patch68k-run-diags", ROM_COMPAT_PREIMAGE,
				                 "parcels alternate does not contain the measured a6 clobber");
				schema = false;
			}
		}
		if (schema) {
			const uint32_t usable_top = profile.ram_base + profile.ram_size -
				profile.newworld_nk_reserve_bytes;
			std::vector<uint8_t> post;
			rom_compat_put_be16(post, 0x4df9);
			rom_compat_put_be32(post, usable_top - 0x1c);
			if (!(v0213 || v0221))
				rom_compat_put_be16(post, 0x4e71);
			RomCompatSite site;
			site.name = "patch68k-run-diags";
			site.derivation = (v0213 || v0221) ?
				"unique-early-two-long-branch-schema+second-call-boundary" :
				"primary-absence+parcels-alternate+adjacent-clobber";
			site.consumer = "patch_68k/BootGlobs usable-top publication";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, 16);
			site.writes.push_back(rom_compat_write(
				rom, base, (uint32_t)post.size(), post));
			site.facts.push_back(RomCompatFact{"usable-top", rom_compat_hex(usable_top)});
			sites.push_back(site);
		}
	}

	/* NewWorld NVRAM policy: the only hit is the known SANE false positive. */
	{
		static const uint8_t nv1[] = {0x48,0xe7,0x01,0x0e,0x24,0x68,0x00,0x08,0x08,0x83,0x00,0x1f};
		static const uint8_t nv2[] = {0x48,0xe7,0x1c,0xe0,0x4f,0xef,0xff,0xb4};
		static const uint8_t nv3[] = {0x48,0xe7,0xdc,0xe0,0x4f,0xef,0xff,0xb4};
		static const uint8_t nv4[] = {0x4e,0x56,0xff,0xa8,0x48,0xe7,0x1f,0x38,0x16,0x2e,0x00,0x13};
		static const uint8_t nv5[] = {0x0c,0x80,0x03,0x00,0x00,0x00,0x66,0x0a,0x70,0x00,0x21,0xf8,0x02,0x0c,0x01,0xe4};
		static const uint8_t nv6[] = {0x2f,0x0a,0x24,0x48,0x4f,0xef,0xff,0xa0,0x20,0x0f};
		static const uint8_t nv7[] = {0x42,0x2a,0x00,0x04,0x4f,0xef,0x00,0x60,0x24,0x5f,0x4e,0x75,0x4f,0xef,0xff,0xa0,0x20,0x0f};
		uint32_t base = 0;
		uint32_t nv6_base = 0;
		const bool nv6_schema = v0213 ?
			selected("patch68k-nvram-policy", 0x9000, 0xb000, nv6, sizeof(nv6),
			         0xce50, &nv6_base) :
			absent("patch68k-nvram-policy", nv6, sizeof(nv6));
		if (selected("patch68k-nvram-policy", 0x7000, 0xc000, nv1, sizeof(nv1),
		             v0213 ? 0xe110 : (v24 ? 0x7510 : 0x75d0), &base) &&
		    absent("patch68k-nvram-policy", nv2, sizeof(nv2)) &&
		    absent("patch68k-nvram-policy", nv3, sizeof(nv3)) &&
		    absent("patch68k-nvram-policy", nv4, sizeof(nv4)) &&
		    absent("patch68k-nvram-policy", nv5, sizeof(nv5)) &&
		    nv6_schema &&
		    absent("patch68k-nvram-policy", nv7, sizeof(nv7))) {
			RomCompatSite site = rom_compat_no_write_site(
				"patch68k-nvram-policy", "patch_68k/NewWorld NVRAM policy",
				v0213 ? "SANE-first-match+v02.13-nvram6+five-expected-absences" :
				          "SANE-first-match+six-expected-absences",
				rom, base, sizeof(nv1));
			site.facts.push_back(RomCompatFact{"selected-body", "SANE-ftentox-not-NVRAM"});
			if (v0213) {
				static const uint8_t post[] = {
					0x70,0x00,0x20,0x80,0x42,0x28,0x00,0x04,0x4e,0x75
				};
				rom_compat_add_bytes_write(site, rom, nv6_base, post, sizeof(post));
				site.facts.push_back(RomCompatFact{"nvram6", rom_compat_hex(nv6_base)});
			}
			sites.push_back(site);
		}
	}

	/* MemTop relocation adapter. */
	{
		static const uint8_t pattern[] = {0x2c,0x6c,0xff,0xec,0x2a,0x4c,0xdb,0xec,0xff,0xf4};
		uint32_t base = 0;
		if (selected("patch68k-mem-top", 0x120, 0x180, pattern, sizeof(pattern),
		             v0213 ? 0x16a : 0x12c, &base)) {
			RomCompatSite site;
			site.name = "patch68k-mem-top";
			site.derivation = "production-first-match+NewWorld-relocation-schema";
			site.consumer = "patch_68k/BootGlobs-relative MemTop";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
			static const uint8_t post[] = {0x4d,0xec,0x00,0x1c};
			rom_compat_add_bytes_write(site, rom, base, post, sizeof(post));
			sites.push_back(site);
		}
	}

	/* SCC init runs natively on the NewWorld machine profile. */
	{
		static const uint8_t pattern[] = {0x21,0xce,0x01,0x08,0x22,0x78,0x0d,0xd8};
		uint32_t base = 0;
		if (selected("patch68k-scc-init-policy", 0x180, 0x1f0, pattern, sizeof(pattern),
		             v0213 ? 0x1ce : 0x18c, &base))
			sites.push_back(rom_compat_no_write_site(
				"patch68k-scc-init-policy", "patch_68k/native SCC initialization",
				"production-first-match+NewWorld-retirement", rom, base, sizeof(pattern)));
	}

	/* Two early relative callees and EnableExtCache are replaced with RTS. */
	{
		static const uint8_t pattern[] = {0x4e,0x7b,0x00,0x02};
		static const uint8_t pattern2[] = {0x4f,0xef,0xff,0xec,0x20,0x4f,0x10,0xbc,0x00,0x01,0x11,0x7c,0x00,0x1b};
		/* `4e7b0002` is a weak four-byte signature (measured 2-22 image-wide
		 * hits), so uniqueness cannot select this site.  What can is
		 * CORROBORATION (#980): exactly one candidate in the whole image has
		 * both 32-bit PC-relative words resolving to callees that begin with
		 * the measured cache-control prologues.  The result must still equal
		 * production's own selection, so the mutator and the plan agree. */
		uint32_t base = 0, base2 = 0;
		uint32_t t1 = 0, t2 = 0;
		std::vector<uint32_t> corroborated;
		{
			const std::vector<uint32_t> candidates = rom_compat_find_bytes(
				rom, 0, (uint32_t)rom_size, pattern, sizeof(pattern));
			for (size_t i = 0; i < candidates.size(); ++i) {
				const uint32_t q1 = candidates[i] + 6, q2 = candidates[i] + 12;
				if (!rom_compat_range_fits(rom_size, candidates[i], 16))
					continue;
				const uint32_t c1 = q1 + rom_compat_be32(rom + q1);
				const uint32_t c2 = q2 + rom_compat_be32(rom + q2);
				if (!rom_compat_range_fits(rom_size, c1, 2) ||
				    !rom_compat_range_fits(rom_size, c2, 2))
					continue;
				if (rom_compat_be16(rom + c1) == 0x2f30 &&
				    rom_compat_be16(rom + c2) == 0x2078)
					corroborated.push_back(candidates[i]);
			}
		}
		uint32_t production_ext_cache = 0;
		const bool ext_cache_selected = corroborated.size() == 1 &&
			rom_compat_production_first_match(
				rom, (uint32_t)rom_size, 0x1d0, 0x230,
				pattern, sizeof(pattern), &production_ext_cache) &&
			production_ext_cache == corroborated[0];
		if (!ext_cache_selected) {
			rom_compat_error(errors, "patch68k-ext-cache",
			                 corroborated.size() == 1 ? ROM_COMPAT_AMBIGUOUS :
			                                            ROM_COMPAT_SCHEMA_UNKNOWN,
			                 corroborated.size() == 1 ?
			                 "production's cache-control search selects a different candidate" :
			                 "cache-control signature has no unique structurally corroborated candidate");
		} else if (selected("patch68k-ext-cache", 0x13000, 0x20000, pattern2, sizeof(pattern2),
		                    v0213 ? 0x16a46 : (v24 ? 0xe5d6 : 0xe6a6), &base2)) {
			base = corroborated[0];
			t1 = base + 6 + rom_compat_be32(rom + base + 6);
			t2 = base + 12 + rom_compat_be32(rom + base + 12);
			{
				RomCompatSite site;
				site.name = "patch68k-ext-cache";
				site.derivation = "production-first-match+two-relative-targets+second-signature";
				(void)0;
				site.consumer = "patch_68k/cache-control suppression";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, 16);
				rom_compat_add_halfword_write(site, rom, t1, 0x4e75);
				rom_compat_add_halfword_write(site, rom, t2, 0x4e75);
				rom_compat_add_halfword_write(site, rom, base2, 0x4e75);
				site.facts.push_back(RomCompatFact{"callee-1", rom_compat_hex(t1)});
				site.facts.push_back(RomCompatFact{"callee-2", rom_compat_hex(t2)});
				site.facts.push_back(RomCompatFact{"ext-cache-2", rom_compat_hex(base2)});
				sites.push_back(site);
			}
		}
	}

	/* Patterns whose production lenient lookup must miss on this family. */
	{
		static const uint8_t p0[] = {0x45,0xf9,0x5f,0xff,0xff,0xfc,0x20,0x12,0x72,0x00};
		static const uint8_t p1[] = {0x0c,0x38,0x00,0x04,0x01,0x2f,0x6d,0x3c};
		static const uint8_t p2[] = {0x20,0x30,0x81,0xf2,0x5f,0xff,0xef,0xd8,0x00,0x10};
		static const uint8_t p3[] = {0x26,0x79,0x5f,0xff,0xef,0xd8,0x25,0x6b,0x00,0x10,0x00,0x1e};
		static const uint8_t p4[] = {0x20,0x30,0x81,0xf2,0x5f,0xff,0xef,0xd8,0x00,0x04,0x4c,0x7c};
		static const uint8_t p5[] = {0x40,0xe7,0x00,0x7c,0x07,0x00,0x28,0x78,0x01,0xd4,0x43,0xec,0x10,0x00};
		static const uint8_t p6[] = {0x2f,0x79,0xff,0x80,0x00,0x00,0x00,0xfc};
		uint32_t powermac = 0, timek = 0;
		const bool p0_schema = v0213 ?
			selected("patch68k-expected-absence", 0xe000, 0x15000,
			         p0, sizeof(p0), 0x12330, &powermac) :
			absent("patch68k-expected-absence", p0, sizeof(p0));
		const bool p1_schema = v0213 ?
			selected("patch68k-expected-absence", 0x400, 0x500,
			         p1, sizeof(p1), 0x4ac, &timek) :
			absent("patch68k-expected-absence", p1, sizeof(p1));
		if (p0_schema && p1_schema &&
		    absent("patch68k-expected-absence", p2, sizeof(p2)) &&
		    absent("patch68k-expected-absence", p3, sizeof(p3)) &&
		    absent("patch68k-expected-absence", p4, sizeof(p4)) &&
		    absent("patch68k-expected-absence", p5, sizeof(p5)) &&
		    absent("patch68k-expected-absence", p6, sizeof(p6))) {
			RomCompatSite site = rom_compat_no_write_site(
				"patch68k-expected-absence", "patch_68k/versioned lenient branches",
				v0213 ? "two-v02.13-present+five-whole-image-absences" :
				          "seven-whole-image-absences",
				rom, v0213 ? powermac : 0, v0213 ? sizeof(p0) : 0);
			if (v0213) {
				static const uint8_t powermac_post[] = {
					0x20,0x3c,0x00,0x00,0x30,0x35,0xb0,0x40,0x4e,0xd6
				};
				static const uint8_t timek_post[] = {
					0x31,0xfc,0x00,0x64,0x0d,0x00,
					0x31,0xfc,0x00,0x64,0x0d,0x02,
					0x31,0xfc,0x00,0x64,0x0b,0x24,
					0x31,0xfc,0x00,0x64,0x0c,0xea,0x4e,0x75
				};
				rom_compat_add_bytes_write(site, rom, powermac, powermac_post,
				                           sizeof(powermac_post));
				rom_compat_add_bytes_write(site, rom, timek, timek_post,
				                           sizeof(timek_post));
				site.facts[0].value = "two-rewrites+five-validated-absences";
				site.facts.push_back(RomCompatFact{"timek", rom_compat_hex(timek)});
			} else {
				site.facts.push_back(RomCompatFact{"patterns", "powermac-id,timek,page-size,page-size2,cpu-speed,time-via,open-firmware"});
			}
			sites.push_back(site);
		}
	}

	/* Relocate every production-selected $ffcxxxxx jump-table entry. */
	{
		static const uint8_t pattern[] = {0x41,0xfa,0x00,0x0e,0x21,0xc8,0x20,0x10,0x4e,0x75};
		const uint32_t expected_base = v0213 ? 0x8430 : (v24 ? 0x5070 : 0x5130);
		uint32_t base = 0;
		if (selected("patch68k-jump-tables", 0x3000, 0x6000, pattern, sizeof(pattern), expected_base, &base)) {
			RomCompatSite site;
			site.name = "patch68k-jump-tables";
			site.derivation = "production-first-match+bounded-table-chain";
			site.consumer = "patch_68k/$2000 jump-table relocation";
			site.offset = base;
			uint32_t cursor = base + 16;
			uint32_t groups = 0, writes = 0;
			bool valid = true;
			while (valid && groups < 64) {
				++groups;
				while (rom_compat_range_fits(rom_size, cursor, 4) &&
				       (rom_compat_be32(rom + cursor) & 0xff000000u) == 0xff000000u) {
					const uint32_t old = rom_compat_be32(rom + cursor);
					rom_compat_add_word_write(site, rom, cursor,
					                          (old & (uint32_t)(rom_size - 1)) + profile.rom_guest_base);
					cursor += 4;
					++writes;
				}
				while (rom_compat_range_fits(rom_size, cursor, 4) &&
				       rom_compat_be32(rom + cursor) == 0)
					cursor += 4;
				if (!rom_compat_range_fits(rom_size, cursor, 4)) {
					valid = false;
					break;
				}
				if (rom_compat_be32(rom + cursor) != 0x41fa000e)
					break;
				cursor += 16;
			}
			/* The chain terminates itself (a non-`lea` head followed by the
			 * sentinel 1), so the end cursor is DERIVED.  Only the table
			 * cardinality stays a measured invariant, and both measured shapes
			 * are admitted: 22 groups / 1696 relocations on v02.13 and v02.21,
			 * 19 / 1521 on v02.24, v02.27 and v02.28. */
			valid = valid && ((groups == 22 && writes == 1696) ||
			                  (groups == 19 && writes == 1521)) &&
			        rom_compat_be32(rom + cursor) == 1;
			if (!valid) {
				rom_compat_error(errors, "patch68k-jump-tables", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 "jump-table chain is outside the versioned measured schema");
			} else {
				site.expected_preimage = rom_compat_bytes(rom, base, cursor + 4 - base);
				std::ostringstream groups_text, writes_text;
				groups_text << groups;
				writes_text << writes;
				site.facts.push_back(RomCompatFact{"groups", groups_text.str()});
				site.facts.push_back(RomCompatFact{"relocations", writes_text.str()});
				sites.push_back(site);
			}
		}
	}

	/* SysZone RAM relocation. */
	{
		static const uint8_t pattern[] = {0x00,0x00,0x28,0x00,0x00,0x00,0x40,0x00};
		uint32_t base = 0;
		if (selected("patch68k-sys-zone", 0x600, 0x900, pattern, sizeof(pattern),
		             v0213 ? 0x7fa : 0x6c0, &base)) {
			std::vector<uint8_t> post;
			const uint32_t zone_base = rom_compat_system_zone_base(profile.ram_base);
			rom_compat_put_be32(post, zone_base);
			rom_compat_put_be32(post, zone_base + 0x1800u);
			RomCompatSite site;
			site.name = "patch68k-sys-zone";
			site.derivation = "production-first-match+RAMBase-profile";
			site.consumer = "patch_68k/SysZone relocation";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
			site.writes.push_back(rom_compat_write(rom, base, 8, post));
			sites.push_back(site);
		}
	}

	/* Default-off CompBootStack intervention. */
	{
		static const uint8_t pattern[] = {0x08,0x38,0x00,0x06,0x24,0x0b};
		uint32_t base = 0;
		if (selected_by("patch68k-boot-stack-policy", ROM_COMPAT_SELECT_WINDOW_UNIQUE,
		                0x580, 0x800, pattern, sizeof(pattern),
		                v0213 ? 0x734 : 0x5fa, &base))
			sites.push_back(rom_compat_no_write_site(
				"patch68k-boot-stack-policy", "patch_68k/real CompBootStack default",
				"production-first-match+default-off-intervention", rom, base, sizeof(pattern)));
	}

	/* NewWorld-only conditions skip Classic GC/DriverServices rewrites. */
	if (profile_valid) {
		RomCompatSite site = rom_compat_no_write_site(
			"patch68k-newworld-conditionals", "patch_68k/NewWorld branch exclusions",
			"explicit-ROMTYPE-NewWorld-control-flow", rom, 0x22, 4);
		site.facts.push_back(RomCompatFact{"skipped", "gc-mask,gc-mask2,dsl-pvr,dsl-bus,InterruptTreeTNT"});
		sites.push_back(site);
	}

	/* Cuda and ADB initialization waits run against the machine models. */
	{
		static const uint8_t cuda[] = {0x08,0xa9,0x00,0x04,0x16,0x00,0x4e,0x71,0x13,0x7c,0x00,0x84,0x1c,0x00,0x4e,0x71};
		static const uint8_t adb[] = {0x08,0x2b,0x00,0x05,0x01,0x5d,0x66,0xf8};
		uint32_t c = 0, a = 0;
		if (selected("patch68k-cuda-adb-init-policy", 0xa000, 0x12000, cuda, sizeof(cuda),
		             v0213 ? 0x10e92 : (v24 ? 0x9b12 : 0x9be2), &c) &&
		    selected("patch68k-cuda-adb-init-policy", 0x31000, 0x3d000, adb, sizeof(adb),
		             v0213 ? 0x33cb6 : (v24 ? 0x2b6b0 : 0x2b780), &a)) {
			RomCompatSite site = rom_compat_no_write_site(
				"patch68k-cuda-adb-init-policy", "patch_68k/native Cuda/ADB initialization",
				"two-production-first-matches+NewWorld-retirement", rom, c, sizeof(cuda));
			site.facts.push_back(RomCompatFact{"adb-init", rom_compat_hex(a)});
			sites.push_back(site);
		}
	}

	/* The relocated Time Manager task anchor fails the two-bsr guard by design. */
	{
		static const uint8_t pattern[] = {0x30,0x3c,0x4e,0x2b,0xa9,0xc9};
		uint32_t base = 0;
		if (selected("patch68k-time-task-policy", 0x2a0, 0x320, pattern, sizeof(pattern),
		             v0213 ? 0x2c4 : 0x262, &base)) {
			const uint32_t guard = base + 28;
			if (!rom_compat_range_fits(rom_size, guard, 12) ||
			    (rom_compat_be16(rom + guard) == 0x61ff &&
			     rom_compat_be16(rom + guard + 6) == 0x61ff)) {
				rom_compat_error(errors, "patch68k-time-task-policy", ROM_COMPAT_SCHEMA_UNKNOWN,
				                 "Time Manager task guard would select the legacy six-NOP write");
			} else {
				RomCompatSite site = rom_compat_no_write_site(
					"patch68k-time-task-policy", "patch_68k/relocated Time Manager task guard",
					"production-first-match+two-bsr-negative-guard", rom, base, 40);
				site.facts.push_back(RomCompatFact{"guard", rom_compat_hex(guard)});
				sites.push_back(site);
			}
		}
	}

	std::vector<RomCompatResourceRecord> resources;
	std::string resource_detail;
	const bool resources_valid = rom_compat_resource_records(
		rom, rom_size, &resources, &resource_detail);
	if (!resources_valid)
		rom_compat_error(errors, "patch68k-sony-driver-policy", ROM_COMPAT_SCHEMA_UNKNOWN,
		                 resource_detail);

	/* StdCLib hpchk rewrite, bounded by the nlib 10 resource. */
	if (resources_valid) {
		const std::vector<RomCompatResourceRecord> nlib = rom_compat_resources_named(
			resources, rom_compat_fourcc('n','l','i','b'), 10);
		static const uint8_t pattern[] = {0x80,0x80,0x03,0x16,0x94,0x21,0xff,0xb0,0x83,0xc4,0x00,0x04};
		if (nlib.size() != 1 || nlib[0].data_offset > rom_size - 0x3000) {
			rom_compat_error(errors, "patch68k-hpchk", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "resource map does not contain one bounded nlib 10");
		} else {
			uint32_t base = 0;
			const uint32_t expected = v0213 ? 0x175014 :
				(v24 ? 0x16c114 : (v28 ? 0x16cb44 : 0x16cb64));
			if (selected("patch68k-hpchk", nlib[0].data_offset,
			             nlib[0].data_offset + 0x3000, pattern, sizeof(pattern), expected, &base)) {
				RomCompatSite site;
				site.name = "patch68k-hpchk";
				site.derivation = "resource-nlib-10+production-first-match";
				site.consumer = "patch_68k/WipeOutMACPGMINFOProcPtrs zero-page load";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
				rom_compat_add_word_write(site, rom, base, 0x80802850);
				sites.push_back(site);
			}
		}
	}

	/* NewWorld uses the native Name Registry trap. */
	{
		static const uint8_t native[] = {0x70,0xff,0xab,0xeb};
		uint32_t base = 0;
		/* No-write existence assertion, and a four-byte signature with 2-3
		 * image-wide hits, so it can only be selected by its window.  The
		 * window is CORRECTED here (#980): the early 68k boot dispatch runs
		 * from 0x280, and every ROM measured holds exactly one match in
		 * [0x280,0x380) -- v02.21 at 0x2e8, v02.24/27/28 at 0x2fa, v02.13 at
		 * 0x356 -- while the decorative [0x300,0x380) held none for v02.21. */
		if (selected_by("patch68k-name-registry-policy",
		                ROM_COMPAT_SELECT_WINDOW_UNIQUE, 0x280, 0x380,
		                native, sizeof(native), v0213 ? 0x356 : 0x2fa, &base)) {
			sites.push_back(rom_compat_no_write_site(
				"patch68k-name-registry-policy", "patch_68k/native NewWorld Name Registry",
				"ROMTYPE-NewWorld-skip+native-window-sequence", rom, base, sizeof(native)));
		}
	}

	/* DISABLE_SCSI production manager and its two NewWorld variable guards. */
	{
		static const uint8_t pattern[] = {0x4e,0x56,0x00,0x00,0x20,0x3c,0x00,0x00,0x04,0x0c,0xa7,0x1e};
		static const uint8_t expected[] = {
			0x4e,0x56,0x00,0x00,0x20,0x3c,0x00,0x00,0x04,0x0c,0xa7,0x1e,
			0x21,0xc8,0x0c,0x0c,0x4e,0xba,0xfd,0xee,0x4e,0x5e,0x4e,0x75,
			0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x4e,0x56,0x00,0x00
		};

		uint32_t base = 0;
		if (selected("patch68k-scsi-manager", 0x1c000, 0x28000, pattern, sizeof(pattern),
		             v0213 ? 0x21360 : (v24 ? 0x18d60 : 0x18e30), &base)) {
			/* Bytes 16-19 are a `bsr.w` whose displacement moves with the build
			 * (measured fdce on v02.13 and v02.21, fdee on v02.24/27/28); the
			 * rest of the overwrite span is an exact preimage. */
			const bool body_valid =
				memcmp(rom + base, expected, 16) == 0 &&
				rom_compat_be16(rom + base + 16) == 0x4eba &&
				memcmp(rom + base + 20, expected + 20, sizeof(expected) - 20) == 0;
			if (!body_valid) {
				rom_compat_error(errors, "patch68k-scsi-manager", ROM_COMPAT_PREIMAGE,
				                 "SCSI Manager overwrite span is outside the admitted body schema");
			} else {
				std::vector<uint8_t> post;
				rom_compat_put_be16(post, 0x21fc); rom_compat_put_be32(post, profile.rom_guest_base + base + 18); rom_compat_put_be16(post, 0x0624);
				rom_compat_put_be16(post, 0x21fc); rom_compat_put_be32(post, profile.rom_guest_base + base + 22); rom_compat_put_be16(post, 0x0e54);
				rom_compat_put_be16(post, 0x4e75);
				rom_compat_put_be16(post, rom_compat_emul_opcode(M68K_EMUL_SELECTOR_SCSI_ATOMIC));
				rom_compat_put_be16(post, 0x4e75);
				rom_compat_put_be16(post, rom_compat_emul_opcode(M68K_EMUL_SELECTOR_SCSI_DISPATCH));
				rom_compat_put_be16(post, 0x4ed0);
				RomCompatSite site;
				site.name = "patch68k-scsi-manager";
				site.derivation = "production-first-match+catalog-pinned-EmulOps";
				site.consumer = "patch_68k/fake SCSI Manager";
				site.offset = base;
				site.expected_preimage = rom_compat_bytes(rom, base, 0x24);
				site.writes.push_back(rom_compat_write(rom, base, (uint32_t)post.size(), post));
				static const uint8_t tail[] = {0x70,0x00,0x4e,0x75};
				rom_compat_add_bytes_write(site, rom, base + 0x20, tail, sizeof(tail));
				sites.push_back(site);
			}
		}
	}
	{
		static const uint8_t p1[] = {0x70,0x01,0xa0,0x89,0x4a,0x6e,0xfe,0xac,0x4f,0xef,0x00,0x10,0x66,0x00};
		static const uint8_t p2[] = {0x4e,0x56,0xfc,0x58,0x48,0xe7,0x1f,0x38};
		uint32_t a = 0, b = 0;
		if (selected("patch68k-scsi-vars", 0x1f500, 0x1f600, p1, sizeof(p1),
		             v0213 ? 0x21754 : (v24 ? 0x1914c : 0x1921c), &a) &&
		    selected("patch68k-scsi-vars", 0x1f700, 0x1f800, p2, sizeof(p2),
		             v0213 ? 0x21900 : (v24 ? 0x192f0 : 0x193c0), &b)) {
			RomCompatSite site;
			site.name = "patch68k-scsi-vars";
			site.derivation = "two-production-first-matches";
			site.consumer = "patch_68k/NewWorld SCSI variable suppression";
			site.offset = a;
			site.expected_preimage = rom_compat_bytes(rom, a, sizeof(p1));
			rom_compat_add_halfword_write(site, rom, a + 12, 0x6000);
			/* DISABLE_SCSI advertises no SCSI devices, and InitAll selects
			 * DynWait (do not wait for absent SCSI devices).  Returning zero
			 * here contradicts that policy and makes the NewWorld startup-device
			 * loop consume its full timeout before the independent ATA path runs. */
			static const uint8_t stub[] = {0x70,0x01,0x4e,0x75};
			rom_compat_add_bytes_write(
				site, rom, b,
				profile.retain_scsi_var2 ? p2 : stub,
				profile.retain_scsi_var2 ? sizeof(p2) : sizeof(stub));
			site.facts.push_back(RomCompatFact{"second", rom_compat_hex(b)});
			site.facts.push_back(RomCompatFact{
				"scsi-var2", profile.retain_scsi_var2 ? "retained" : "stubbed"});
			sites.push_back(site);
		}
	}

	/* Resource Manager address and vCheckLoad redirects. */
	{
		static const uint8_t pattern[] = {0x4a,0xb8,0x0a,0x50,0x6e,0x20};
		uint32_t base = 0;
		if (selected("patch68k-init-resources", 0x78000, 0x8c000, pattern, sizeof(pattern),
		             v0213 ? 0x71a3a : (v24 ? 0x64f4a : 0x650aa), &base)) {
			RomCompatSite site;
			site.name = "patch68k-init-resources";
			site.derivation = "production-first-match+branch-byte-preimage";
			site.consumer = "patch_68k/InitResources high-address acceptance";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
			static const uint8_t post[] = {0x66};
			rom_compat_add_bytes_write(site, rom, base + 4, post, 1);
			sites.push_back(site);
		}
	}
	{
		static const uint8_t pattern[] = {0x20,0x78,0x07,0xf0,0x4e,0xd0};
		uint32_t base = 0;
		if (selected("patch68k-check-load", 0x78000, 0x8c000, pattern, sizeof(pattern),
		             v0213 ? 0x72cb8 : (v24 ? 0x661c8 : 0x66328), &base)) {
			RomCompatSite site;
			site.name = "patch68k-check-load";
			site.derivation = "production-first-match+catalog-pinned-stub";
			site.consumer = "patch_68k/vCheckLoad redirect";
			site.offset = base;
			site.expected_preimage = rom_compat_bytes(rom, base, sizeof(pattern));
			std::vector<uint8_t> redirect;
			rom_compat_put_be16(redirect, 0x4ef9);
			rom_compat_put_be32(redirect, profile.rom_guest_base + 0x2fcf00);
			site.writes.push_back(rom_compat_write(rom, base, 6, redirect));
			sites.push_back(site);
			RomCompatSite *space = rom_compat_named_site(sites, "check-load-patch-space");
			if (space == NULL) {
				rom_compat_error(errors, "check-load-patch-space", ROM_COMPAT_MISSING,
				                 "Slice 2 allocation owner is absent");
			} else {
				std::vector<uint8_t> stub;
				rom_compat_put_be16(stub, 0x2f03); rom_compat_put_be16(stub, 0x2078);
				rom_compat_put_be16(stub, 0x07f0); rom_compat_put_be16(stub, 0x4e90);
				rom_compat_put_be16(stub, rom_compat_emul_opcode(M68K_EMUL_SELECTOR_CHECKLOAD));
				rom_compat_put_be16(stub, 0x4e75);
				space->writes.push_back(rom_compat_write(rom, 0x2fcf00, 12, stub));
				space->facts.push_back(RomCompatFact{"slice6-owner", "patch_68k/vCheckLoad stub"});
			}
		}
	}

	/* Every experimental ROM poke in the large middle block is default-off. */
	if (profile_valid) {
		RomCompatSite site = rom_compat_no_write_site(
			"patch68k-diagnostic-pokes-policy", "patch_68k/default-off diagnostic interventions",
			"explicit-profile-gates-off", rom, 0x334, 4);
		site.facts.push_back(RomCompatFact{"operation", "all-default-off"});
		sites.push_back(site);
	}

	/* Native-display NewWorld preserves a real PCFloppy ndrv; parcels images without
	 * any bank likewise resume the tail without a classic-driver fabrication. */
	if (resources_valid) {
		const std::vector<RomCompatResourceRecord> drvr = rom_compat_resources_named(
			resources, rom_compat_fourcc('D','R','V','R'), 4);
		const std::vector<RomCompatResourceRecord> ndrv = rom_compat_resources_named(
			resources, rom_compat_fourcc('n','d','r','v'), (int16_t)-20196);
		if (v0213 && (drvr.size() != 0 || ndrv.size() != 1 ||
		               ndrv[0].record_offset != 0x1eca18 ||
		               ndrv[0].data_offset != 0x1e6fe0)) {
			rom_compat_error(errors, "patch68k-sony-driver-policy", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "v02.13 does not contain its unique measured PCFloppy ndrv bank");
		} else if (!v0213 && (!drvr.empty() || !ndrv.empty())) {
			rom_compat_error(errors, "patch68k-sony-driver-policy", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "admitted parcels image unexpectedly contains a driver replacement bank");
		} else {
			RomCompatSite site = rom_compat_no_write_site(
				"patch68k-sony-driver-policy", "patch_68k/NewWorld native driver policy",
				v0213 ? "resource-map-unique-PCFloppy+native-display-retirement" :
				          "resource-map-double-DRVR-search+ndrv-absence",
				rom, v0213 ? ndrv[0].record_offset : rom_compat_be32(rom + 0x1a),
				v0213 ? 14 : 8);
			site.facts.push_back(RomCompatFact{"tail", v0213 ?
				"native-PCFloppy-preserved" : "continues-in-lenient-mode"});
			site.publications.push_back(RomCompatPublication{"sony-driver-offset", 0});
			sites.push_back(site);
		}
	}

	/* Native display keeps the genuine driver installer. */
	{
		static const uint8_t pattern[] = {0xa7,0x1e,0x21,0xc8,0x01,0x1c,0x4e,0x75};
		uint32_t base = 0;
		if (selected("patch68k-driver-install-policy", 0xb00, 0xd00, pattern, sizeof(pattern),
		             v0213 ? 0xaf6 : 0x9bc, &base))
			sites.push_back(rom_compat_no_write_site(
				"patch68k-driver-install-policy", "patch_68k/native display driver install",
				"production-first-match+native-display-default", rom, base, sizeof(pattern)));
	}

	/* SERD 0 is absent; nsrd 1 is hidden from the guest by renaming its type. */
	if (resources_valid) {
		const std::vector<RomCompatResourceRecord> serd = rom_compat_resources_named(
			resources, rom_compat_fourcc('S','E','R','D'), 0);
		const std::vector<RomCompatResourceRecord> nsrd = rom_compat_resources_named(
			resources, rom_compat_fourcc('n','s','r','d'), 1);
		if (!serd.empty() || nsrd.size() != 1) {
			rom_compat_error(errors, "patch68k-serial-policy", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "serial resources are not the admitted SERD-absent/nsrd-1 schema");
		} else {
			RomCompatSite site;
			site.name = "patch68k-serial-policy";
			site.derivation = "resource-map-SERD-absence+unique-nsrd-1";
			site.consumer = "patch_68k/disable ROM serial driver";
			site.offset = nsrd[0].record_offset;
			site.expected_preimage = rom_compat_bytes(rom, site.offset, 14);
			std::vector<uint8_t> post;
			rom_compat_put_be32(post, rom_compat_fourcc('x','s','r','d'));
			site.writes.push_back(rom_compat_write(rom, site.offset + 8, 4, post));
			site.facts.push_back(RomCompatFact{"SERD-0", "absent"});
			sites.push_back(site);
		}
	}

	/* Trap-table helpers used by the remaining EMUL_OP tail.
	 *
	 * The routine offset is READ FROM the image's own trap table (base at
	 * header word 0x22), so a per-family constant here only re-asserts data
	 * the ROM already supplied (#980).  What actually gates these sites is the
	 * body validation at each call site -- an exact preimage memcmp, an
	 * instruction schema, or trap-span uniqueness -- which is family-free. */
	auto trap = [&](const char *name, uint16_t trap_word,
	                uint32_t *entry, uint32_t *routine) -> bool {
		if (!rom_compat_trap_entry(rom, rom_size, trap_word, entry, routine)) {
			rom_compat_error(errors, name, ROM_COMPAT_INPUT_RANGE,
			                 "trap-table entry/routine lies outside the decoded image");
			return false;
		}
		return true;
	};
	/* The Time Manager site's whole meaning is that the image publishes NULL
	 * entries, so that one keeps an explicit -- and family-free -- gate. */
	auto trap_null = [&](const char *name, uint16_t trap_word,
	                     uint32_t *entry) -> bool {
		uint32_t routine = 0;
		if (!trap(name, trap_word, entry, &routine))
			return false;
		if (routine != 0) {
			rom_compat_error(errors, name, ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "Time Manager trap entry is not the NULL NewWorld schema");
			return false;
		}
		return true;
	};

	/* Complete upstream ADBOp replacement body. */
	{
		uint32_t entry = 0, routine = 0;
		if (trap("patch68k-adb-op", 0xa07c, &entry, &routine)) {
			static const uint8_t expected[] = {
				0x48,0xe7,0x10,0x30,0x26,0x78,0x0c,0xf8,0x40,0xe7,0x00,0x7c,
				0x07,0x00,0x22,0x6b,0x01,0x48,0x08,0x2b,0x00,0x02,0x01,0x5d,
				0x66,0x06,0xb3,0xeb,0x01,0x44,0x67,0x2c,0x12,0xc0,0x52,0x49,
				0x22,0xd8,0x22,0xd8,0x22,0xd8,0xb3,0xeb,0x01,0x40,0x65,0x04,
				0x22,0x6b,0x01,0x3c,0x27,0x49
			};
			if (memcmp(rom + routine, expected, sizeof(expected)) != 0) {
				rom_compat_error(errors, "patch68k-adb-op", ROM_COMPAT_PREIMAGE,
				                 "ADBOp overwrite span is outside the admitted body schema");
			} else if (!rom_compat_trap_span_uniquely_owned(
			               rom, rom_size, entry, routine, sizeof(expected))) {
				rom_compat_error(errors, "patch68k-adb-op", ROM_COMPAT_AMBIGUOUS,
				                 "another trap entry aliases the ADBOp overwrite span");
			} else {
				std::vector<uint8_t> post;
				static const uint8_t prefix[] = {0x40,0xe7,0x00,0x7c,0x07,0x00};
				post.insert(post.end(), prefix, prefix + sizeof(prefix));
				rom_compat_put_be16(post, rom_compat_emul_opcode(M68K_EMUL_SELECTOR_ADBOP));
				static const uint8_t suffix[] = {
				0x48,0xe7,0x70,0xf0,0x26,0x48,0x4a,0xab,0x00,0x04,
				0x67,0x00,0x00,0x18,0x20,0x53,0x22,0x6b,0x00,0x04,
				0x24,0x6b,0x00,0x08,0x26,0x78,0x0c,0xf8,0x4e,0x91,
				0x70,0x00,0x60,0x00,0x00,0x04,0x70,0xff,0x4c,0xdf,
				0x0f,0x0e,0x46,0xdf,0x4e,0x75};
				post.insert(post.end(), suffix, suffix + sizeof(suffix));
				RomCompatSite site;
				site.name = "patch68k-adb-op";
				site.derivation = "trap-table-image+catalog-pinned-EmulOp";
				site.consumer = "patch_68k/ADBOp replacement";
				site.offset = routine;
				site.expected_preimage = rom_compat_bytes(rom, routine, (uint32_t)post.size());
				site.writes.push_back(rom_compat_write(rom, routine, (uint32_t)post.size(), post));
				site.facts.push_back(RomCompatFact{"trap-entry", rom_compat_hex(entry)});
				sites.push_back(site);
			}
		}
	}

	/* NULL Time Manager image entries -> exact stubs in reserved patch space. */
	{
		const uint16_t traps[] = {0xa058,0xa059,0xa05a,0xa093};
		const uint32_t stub_offsets[] = {0x2fd240,0x2fd248,0x2fd258,0x2fd268};
		uint32_t entries[4] = {0,0,0,0};
		bool valid = true;
		for (size_t i = 0; i < 4; ++i)
			valid = trap_null("patch68k-time-manager-traps", traps[i], &entries[i]) && valid;
		if (valid) {
			RomCompatSite *space = rom_compat_named_site(sites, "time-manager-patch-space");
			if (space == NULL) {
				rom_compat_error(errors, "time-manager-patch-space", ROM_COMPAT_MISSING,
				                 "Slice 2 allocation owner is absent");
			} else {
				std::vector<uint8_t> stub;
				rom_compat_put_be16(stub, rom_compat_emul_opcode(M68K_EMUL_SELECTOR_INSTIME));
				rom_compat_put_be16(stub, 0x4e75); rom_compat_put_be16(stub, 0x4e71); rom_compat_put_be16(stub, 0x4e71);
				const uint32_t masked[] = {M68K_EMUL_SELECTOR_RMVTIME, M68K_EMUL_SELECTOR_PRIMETIME};
				for (size_t i = 0; i < 2; ++i) {
					rom_compat_put_be16(stub, 0x40e7); rom_compat_put_be16(stub, 0x007c); rom_compat_put_be16(stub, 0x0700);
					rom_compat_put_be16(stub, rom_compat_emul_opcode(masked[i]));
					rom_compat_put_be16(stub, 0x46df); rom_compat_put_be16(stub, 0x4e75);
					rom_compat_put_be16(stub, 0x4e71); rom_compat_put_be16(stub, 0x4e71);
				}
				rom_compat_put_be16(stub, rom_compat_emul_opcode(M68K_EMUL_SELECTOR_MICROSECONDS));
				rom_compat_put_be16(stub, 0x4e75);
				space->writes.push_back(rom_compat_write(rom, 0x2fd240, (uint32_t)stub.size(), stub));
				space->facts.push_back(RomCompatFact{"slice6-owner", "patch_68k/Time Manager stubs"});
				RomCompatSite site;
				site.name = "patch68k-time-manager-traps";
				site.derivation = "four-null-trap-entries+reserved-stub-space";
				site.consumer = "patch_68k/NewWorld Time Manager trap publication";
				site.offset = entries[0];
				for (size_t i = 0; i < 4; ++i)
					rom_compat_add_word_write(site, rom, entries[i], stub_offsets[i]);
				site.expected_preimage = rom_compat_bytes(rom, entries[0], entries[3] + 4 - entries[0]);
				sites.push_back(site);
			}
		}
	}

	/* Egret veneer stays native on NewWorld. */
	{
		static const uint8_t pattern[] = {0x2f,0x30,0x81,0xe2,0x20,0x10,0x00,0x18};
		uint32_t base = 0;
		if (selected("patch68k-egret-policy", 0xa000, 0x10000, pattern, sizeof(pattern),
		             v0213 ? 0x10ba0 : (v24 ? 0x97ec : 0x98ac), &base))
			sites.push_back(rom_compat_no_write_site(
				"patch68k-egret-policy", "patch_68k/native Egret/Cuda dispatch veneer",
				"production-first-match+NewWorld-retirement", rom, base, sizeof(pattern)));
	}

	/* Shutdown Manager's bsr.l schema selects RTS at the function body. */
	{
		static const uint8_t pattern[] = {0x40,0xe7,0x00,0x7c,0x07,0x00,0x48,0xe7,0x3f,0x00,0x2c,0x00,0x2e,0x01};
		uint32_t base = 0;
		if (selected("patch68k-shutdown", 0x30000, 0x40000, pattern, sizeof(pattern),
		             v0213 ? 0x34c98 : (v24 ? 0x2c69e : 0x2c76e), &base)) {
			if (rom_compat_be16(rom + base - 8) != 0x61ff) {
				rom_compat_error(errors, "patch68k-shutdown", ROM_COMPAT_PREIMAGE,
				                 "Shutdown Manager does not select the measured bsr.l branch");
			} else {
				RomCompatSite site;
				site.name = "patch68k-shutdown";
				site.derivation = "production-first-match+preceding-bsr.l";
				site.consumer = "patch_68k/Shutdown Manager FE0A suppression";
				site.offset = base - 8;
				site.expected_preimage = rom_compat_bytes(rom, base - 8, 8 + sizeof(pattern));
				rom_compat_add_halfword_write(site, rom, base, 0x4e75);
				sites.push_back(site);
			}
		}
	}

	/* PowerOff trap enters the host clean-exit EmulOp. */
	{
		uint32_t entry = 0, routine = 0;
		if (trap("patch68k-poweroff", 0xa05b, &entry, &routine)) {
			RomCompatSite site;
			site.name = "patch68k-poweroff";
			site.derivation = "trap-table-image+catalog-pinned-EmulOp";
			site.consumer = "patch_68k/guest clean shutdown";
			site.offset = routine;
			site.expected_preimage = rom_compat_bytes(rom, routine, 8);
			rom_compat_add_halfword_write(site, rom, routine,
			                               rom_compat_emul_opcode(M68K_EMUL_SELECTOR_POWEROFF));
			site.facts.push_back(RomCompatFact{"trap-entry", rom_compat_hex(entry)});
			sites.push_back(site);
		}
	}

	/* Classic VIA rewrites are suppressed; via_int2 still publishes Ticks r24. */
	{
		static const uint8_t p1[] = {0x70,0x7f,0xc0,0x29,0x1a,0x00,0xc0,0x29,0x1c,0x00};
		static const uint8_t p2[] = {0x13,0x7c,0x00,0x02,0x1a,0x00,0x4e,0x71,0x52,0xb8,0x01,0x6a};
		static const uint8_t p3[] = {0x48,0xe7,0xf0,0xf0,0x76,0x01,0x60,0x26};
		/* Both suppressed-handler anchors are located by their own signatures
		 * rather than a per-family offset (#980); p1 is image-unique in every
		 * ROM measured and p3's production first match is the admitted anchor
		 * in all of them. */
		uint32_t a = 0, b = 0, c = 0;
		const bool anchors_found =
			rom_compat_production_first_match(rom, (uint32_t)rom_size,
				0xe000, 0x18000, p1, sizeof(p1), &a) &&
			rom_compat_production_first_match(rom, (uint32_t)rom_size,
				0xe000, 0x18000, p3, sizeof(p3), &c);
		if (!anchors_found) {
			rom_compat_error(errors, "patch68k-via-interrupt-policy", ROM_COMPAT_PREIMAGE,
			                 "suppressed VIA handler anchors are outside the admitted schema");
		} else if (selected("patch68k-via-interrupt-policy", 0x10000, 0x18000,
		                    p2, sizeof(p2), v0213 ? 0x13198 : (v24 ? 0xbaf8 : 0xbbc8), &b)) {
			RomCompatSite site = rom_compat_no_write_site(
				"patch68k-via-interrupt-policy", "patch_68k/native NewWorld VIA interrupt path",
				"suppression-gate+via-int2-production-match", rom, a, sizeof(p1));
			site.facts.push_back(RomCompatFact{"via-int-2", rom_compat_hex(b)});
			site.facts.push_back(RomCompatFact{"via-int-3", rom_compat_hex(c)});
			site.facts.push_back(RomCompatFact{"guest-ticks-r24", rom_compat_hex(profile.rom_guest_base + b + 10)});
			site.publications.push_back(RomCompatPublication{"source-via-int2-offset", b});
			site.publications.push_back(RomCompatPublication{
				"guest-ticks-instruction-r24", profile.rom_guest_base + b + 10});
			sites.push_back(site);
		}
	}

	{
		RomCompatSite *space = rom_compat_named_site(sites, "volume-mount-patch-space");
		if (space != NULL) {
			const std::vector<uint8_t> stub = VolumeMountStubBytes(
				rom_compat_emul_opcode(M68K_EMUL_SELECTOR_VOLUME_MOUNT));
			space->writes.push_back(rom_compat_write(rom, kVolumeMountStubOffset,
				(uint32_t)stub.size(), stub));
		}
	}

	/* Clipboard traps redirect through reserved stubs. ZeroScrap and PutScrap
	 * keep 8-byte `EMUL_OP; JMP <ROM>` stubs; GetScrap (#3741) owns the longer
	 * staged-import replay stub, whose guest calls run at the trap's own depth
	 * rather than nested inside the EmulOp (scrap_import_stub_bytes.hpp). */
	{
		const uint16_t traps[] = {0xa9fc,0xa9fd,0xa9fe};
		const uint32_t spaces[] = {0x2fcf80,kScrapImportStubOffset,0x2fcfc0};
		const uint32_t selectors[] = {M68K_EMUL_SELECTOR_ZERO_SCRAP,
		                              M68K_EMUL_SELECTOR_GET_SCRAP,
		                              M68K_EMUL_SELECTOR_PUT_SCRAP};
		const char *owners[] = {"zero-scrap-patch-space", "get-scrap-patch-space", "put-scrap-patch-space"};
		uint32_t entries[3] = {0,0,0}, routines[3] = {0,0,0};
		bool valid = true;
		for (size_t i = 0; i < 3; ++i)
			valid = trap("patch68k-scrap-traps", traps[i],
			             &entries[i], &routines[i]) && valid;
		if (valid) {
			RomCompatSite site;
			site.name = "patch68k-scrap-traps";
			site.derivation = "three-trap-entries+catalog-pinned-stubs";
			site.consumer = "patch_68k/host clipboard bridge";
			site.offset = entries[0];
			for (size_t i = 0; i < 3; ++i) {
				RomCompatSite *space = rom_compat_named_site(sites, owners[i]);
				if (space == NULL) {
					rom_compat_error(errors, owners[i], ROM_COMPAT_MISSING,
					                 "Slice 2 allocation owner is absent");
					valid = false;
					continue;
				}
				std::vector<uint8_t> stub;
				if (traps[i] == 0xa9fd) {
					stub = ScrapImportStubBytes(rom_compat_emul_opcode(selectors[i]),
					                            profile.rom_guest_base + routines[i]);
				} else {
					rom_compat_put_be16(stub, rom_compat_emul_opcode(selectors[i]));
					rom_compat_put_be16(stub, 0x4ef9);
					rom_compat_put_be32(stub, profile.rom_guest_base + routines[i]);
				}
				space->writes.push_back(rom_compat_write(
					rom, spaces[i], (uint32_t)stub.size(), stub));
				space->facts.push_back(RomCompatFact{"slice6-owner", "patch_68k/scrap stub"});
				rom_compat_add_word_write(site, rom, entries[i], spaces[i]);
			}
			if (valid) {
				site.expected_preimage = rom_compat_bytes(rom, entries[0], entries[2] + 4 - entries[0]);
				sites.push_back(site);
			}
		}
	}

	/* NewWorld always installs the SynchIdleTime service seam. */
	{
		uint32_t entry = 0, routine = 0;
		if (trap("patch68k-idle-time", 0xabf7, &entry, &routine)) {
			const uint32_t patch = routine + 4;
			if (rom_compat_be16(rom + patch) != 0x70fe) {
				rom_compat_error(errors, "patch68k-idle-time", ROM_COMPAT_PREIMAGE,
				                 "SynchIdleTime does not select the IDLE_TIME_2 schema");
			} else {
				RomCompatSite site;
				site.name = "patch68k-idle-time";
				site.derivation = "trap-table-image+moveq-minus-two-schema";
				site.consumer = "patch_68k/post-startup host service seam";
				site.offset = routine;
				site.expected_preimage = rom_compat_bytes(rom, routine, 12);
				rom_compat_add_halfword_write(site, rom, patch,
				                               rom_compat_emul_opcode(M68K_EMUL_SELECTOR_IDLE_TIME_2));
				sites.push_back(site);
			}
		}
	}

	/* Component records which are not the sdev/sing sifter shape leave the loop empty. */
	if (resources_valid) {
		const std::vector<RomCompatResourceRecord> things = rom_compat_resources_named(
			resources, rom_compat_fourcc('t','h','n','g'), 0, true);
		if (!v0213 && !things.empty()) {
			rom_compat_error(errors, "patch68k-sound-policy", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "admitted parcels image unexpectedly contains thng resources");
		} else if (v0213 &&
		           (things.size() != 1 || things[0].data_offset != 0x1d43d0 ||
		            memcmp(rom + things[0].data_offset, "dauddav ", 8) != 0)) {
			rom_compat_error(errors, "patch68k-sound-policy", ROM_COMPAT_SCHEMA_UNKNOWN,
			                 "v02.13 component map is outside the measured non-sifter schema");
		} else {
			RomCompatSite site = rom_compat_no_write_site(
				"patch68k-sound-policy", "patch_68k/sound component sifter loop",
				v0213 ? "resource-map-unique-non-sdev-thng" : "resource-map-thng-absence",
				rom, v0213 ? things[0].data_offset : rom_compat_be32(rom + 0x1a), 8);
			site.facts.push_back(RomCompatFact{"sifter-list", v0213 ? "empty-non-sdev" : "empty"});
			sites.push_back(site);
		}
	}

	uint64_t expected_mirror_fnv = 0;
	if (rom != NULL && rom_size == 0x400000) {
		std::vector<uint8_t> mirror_buf(rom + 0x300000, rom + 0x400000);
		for (size_t i = 0; i < sites.size(); ++i) {
			if (sites[i].address_space == "decoded-rom") {
				for (size_t j = 0; j < sites[i].writes.size(); ++j) {
					const RomCompatWrite &w = sites[i].writes[j];
					if (w.offset >= 0x300000 && w.offset < 0x400000) {
						const size_t rel = w.offset - 0x300000;
						if (rel + w.postimage.size() <= 0x100000) {
							memcpy(&mirror_buf[rel], &w.postimage[0], w.postimage.size());
						}
					}
				}
			}
		}
		expected_mirror_fnv = rom_compat_fnv1a64(&mirror_buf[0], 0x100000);
	}

	rom_compat_validate_overlaps(sites, errors);
	return RomCompatibilityPlan(sites, errors, "stage2-slice6", required_count,
	                            rom_compat_slice6_required_sites(), rom, rom_size,
	                            rom_container, rom_container_size, profile,
	                            expected_mirror_fnv,
	                            RomCompatibilityPlan::TrustedPrivateApplyPlan());
}


// Authenticate a family of capacity-dependent mirrors without adding one
// checksum per capacity. Only these three complete instruction words depend on
// RAM in the v02.28 non-experimental compatibility mirror. Check their values
// against the independent encoding contract before canonicalizing a scratch
// copy. The rest of the full image must still match the pinned 256 MiB manifest;
// hashing whatever the planner emitted would authenticate its own mistakes.
// This is not RAM admission and never changes the image applied to the guest.
static inline bool rom_compat_normalize_coherent_ram_mirror(
    std::vector<uint8_t> &mirror, const std::vector<RomCompatSite> &sites,
    const RomCompatProfile &profile)
{
    if (mirror.size() != 0x100000 || !profile.coherent_guest_pagemap ||
        profile.experimental_128m_pmdt || profile.ram_base != 0 ||
        !NewWorldRamGuestPageMapCapacity(profile.ram_size, profile.ram_producer_only) ||
        profile.kernel_data_addr != 0x68ffe000u)
        return false;
    const RomCompatSite *sr = NULL, *cap = NULL;
    for (size_t i = 0; i < sites.size(); ++i) {
        if (sites[i].name == "nkboot-sr-init") {
            if (sr) return false;
            sr = &sites[i];
        }
        if (sites[i].name == "nkboot-page-desc-cap") {
            if (cap) return false;
            cap = &sites[i];
        }
    }
    static const uint8_t sr_source[] = {
        0x35,0x4a,0xff,0xfc, 0x7d,0x86,0x50,0x2e,
        0x7d,0x8b,0x51,0x2e, 0x41,0x81,0xff,0xf4};
    static const uint8_t cap_source[] = {
        0x7e,0xd5,0xe8,0x50, 0x81,0x01,0x06,0xb4,
        0x55,0x08,0x10,0x3a};
    if (!sr || !cap || sr->address_space != "decoded-rom" ||
        cap->address_space != "decoded-rom" ||
        // Exact decoded v02.28 owner locations, independently checked against
        // the original ROM and the pinned complete mirror. The SR body moved
        // beyond the historical 0x3101b0..0x3105b0 search window; that window is
        // not an ownership bound. Do not normalize a nearby substitute site.
        sr->offset != 0x3106f8u || cap->offset != 0x3123a8u ||
        sr->expected_preimage.size() != sizeof(sr_source) ||
        cap->expected_preimage.size() != sizeof(cap_source) ||
        memcmp(sr->expected_preimage.data(), sr_source, sizeof(sr_source)) ||
        memcmp(cap->expected_preimage.data(), cap_source, sizeof(cap_source)) ||
        sr->writes.size() != 3 || cap->writes.size() != 1)
        return false;
    const RomCompatWrite *body = NULL;
    for (size_t i = 0; i < sr->writes.size(); ++i) {
        const RomCompatWrite &w = sr->writes[i];
        if (w.offset == sr->offset && w.postimage.size() == 16) {
            if (body) return false;
            body = &w;
        }
    }
    const RomCompatWrite &clamp = cap->writes[0];
    if (!body || clamp.offset != cap->offset + 4 || clamp.postimage.size() != 4)
        return false;
    const uint32_t pages = profile.ram_size / 4096u;
    const uint32_t descriptors = (pages * 4u + 4095u) & ~4095u;
    const uint32_t sub = (profile.kernel_data_addr & ~0x3fffu) - 0x8000u;
    const uint32_t pool = (sub - descriptors) & ~0xffffu;
    const uint32_t total = profile.kernel_data_addr + 0x12000u - pool;
    const uint32_t offsets[] = {sr->offset + 4, sr->offset + 12, cap->offset + 4};
    const uint32_t expected[] = {0x3da00000u | (pool >> 16),
        0x3de00000u | (total >> 16), 0x3d000000u | ((pages + 65535u) >> 16)};
    const uint32_t reference[] = {0x3da068fbu, 0x3de00006u, 0x3d000001u};
    // Verify both the sealed recipe's words and the final planned image. A
    // second writer or a malformed site cannot hide beneath normalization.
    if (rom_compat_be32(body->postimage.data()) != 0x80202804u ||
        rom_compat_be32(body->postimage.data() + 8) != 0x3dc00001u ||
        rom_compat_be32(body->postimage.data() + 4) != expected[0] ||
        rom_compat_be32(body->postimage.data() + 12) != expected[1] ||
        rom_compat_be32(clamp.postimage.data()) != expected[2])
        return false;
    for (size_t i = 0; i < 3; ++i) {
        const uint32_t relative = offsets[i] - 0x300000u;
        if (relative > mirror.size() - 4 ||
            rom_compat_be32(mirror.data() + relative) != expected[i])
            return false;
    }
    for (size_t i = 0; i < 3; ++i) {
        const uint32_t relative = offsets[i] - 0x300000u;
        mirror[relative] = reference[i] >> 24;
        mirror[relative + 1] = reference[i] >> 16;
        mirror[relative + 2] = reference[i] >> 8;
        mirror[relative + 3] = reference[i];
    }
    return true;
}

static inline bool rom_compat_coherent_ram_mirror_manifest_matches(
    const RomCompatibilityPlan &plan, const TrampRomIdentity *identity)
{
    const RomCompatProfile &profile = plan.profile_snapshot();
    const std::vector<uint8_t> &source = plan.decoded_source_snapshot();
    const bool admitted_v0228 = identity &&
        strcmp(identity->family, "v02.28") == 0 &&
        (identity->rom_checksum == TRAMP_ROM_CHECKSUM_V0228 ||
         identity->rom_checksum == TRAMP_ROM_CHECKSUM_V0228_1021);
    if (!admitted_v0228 ||
        !plan.complete() || !plan.trusted_for_private_apply() || source.size() != 0x400000)
        return false;
    std::vector<uint8_t> mirror(source.begin() + 0x300000, source.end());
    for (size_t i = 0; i < plan.sites().size(); ++i) {
        const RomCompatSite &site = plan.sites()[i];
        if (site.address_space == "high-memory-mirror" && !site.writes.empty())
            return false; // not part of this narrowly audited profile family
        if (site.address_space != "decoded-rom") continue;
        for (size_t j = 0; j < site.writes.size(); ++j) {
            const RomCompatWrite &w = site.writes[j];
            const uint64_t end = (uint64_t)w.offset + w.postimage.size();
            if (end <= 0x300000u || w.offset >= 0x400000u) continue;
            if (w.offset < 0x300000u || end > 0x400000u) return false;
            memcpy(mirror.data() + w.offset - 0x300000u, w.postimage.data(), w.postimage.size());
        }
    }
    const uint64_t actual = rom_compat_fnv1a64(mirror.data(), mirror.size());
    if (!actual || actual != plan.expected_high_memory_mirror_fnv1a64()) return false;
    // Retain the original independently derived 512 MiB pin as a regression
    // constraint; new capacities use the same three-field contract, not new pins.
    const uint64_t expected_512m =
        tramp_rom_identity_post_plan_mirror_fnv1a64(identity, false, true);
    if (profile.ram_size == 0x20000000u &&
        (!expected_512m || actual != expected_512m)) return false;
    return rom_compat_normalize_coherent_ram_mirror(mirror, plan.sites(), profile) &&
        rom_compat_fnv1a64(mirror.data(), mirror.size()) == identity->post_plan_mirror_fnv1a64;
}

// Production cutover and owned-ROM regression use the same exact postimage
// guard. Private apply alone validates the plan's internally derived checksum;
// it does not establish agreement with the separately pinned identity manifest.
static inline bool rom_compat_cutover_mirror_manifest_matches(
    const RomCompatibilityPlan &plan, const TrampRomIdentity *identity)
{
    const RomCompatProfile &profile = plan.profile_snapshot();
    if (profile.coherent_guest_pagemap)
        return rom_compat_coherent_ram_mirror_manifest_matches(plan, identity);
    const uint64_t expected = tramp_rom_identity_post_plan_mirror_fnv1a64(
        identity, profile.experimental_128m_pmdt);
    return expected != 0 && plan.expected_high_memory_mirror_fnv1a64() == expected;
}

#ifdef TRAMPOLINE_LOADER_STANDALONE_TEST
/* Test-only harness helper for forging plan mirror hashes in unit tests */
inline RomCompatibilityPlan rom_compat_test_forge_plan_with_expected_mirror_hash(
	const RomCompatibilityPlan &plan, uint64_t forged_hash)
{
	return RomCompatibilityPlan(plan.sites(), plan.errors(), plan.coverage(),
	                            plan.required_site_count(), std::vector<std::string>(),
	                            &plan.decoded_source_snapshot()[0],
	                            plan.decoded_source_snapshot().size(),
	                            plan.rom_container_snapshot().empty() ? NULL : &plan.rom_container_snapshot()[0],
	                            plan.rom_container_snapshot().size(),
	                            plan.profile_snapshot(), forged_hash,
	                            RomCompatibilityPlan::TrustedPrivateApplyPlan());
}
#endif

#endif /* ROM_COMPAT_PLAN_HPP */
