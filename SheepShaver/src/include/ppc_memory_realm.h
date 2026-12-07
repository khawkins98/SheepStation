#ifndef NEWSHEEP_PPC_MEMORY_REALM_H
#define NEWSHEEP_PPC_MEMORY_REALM_H

#include <stdint.h>

#include "vm_packed_ambiguity.h"

enum NsPpcDataRealm {
	NS_PPC_DATA_PHYSICAL = 0,
	NS_PPC_DATA_LOGICAL,
	NS_PPC_DATA_EMULATOR,
	NS_PPC_DATA_UNAVAILABLE
};

/* ⚠ AN ADDRESS IS NOT ENGINE OWNERSHIP.  This window is the RELOCATED ROM
 * aperture that HOSTS the Mac ROM's 68k emulation code; it is a memory-realm
 * predicate, not a statement about which 68k engine is executing.  The ROM
 * carries TWO 68k engines (MEASURED, ASCII-signed in the decoded image): an
 * interpreter (`0x5036ea00`, "680x0 Emulation ... Gary Davidian", flat dispatch
 * table `slot = 0x50380000 + opcode16 * 8`) and a dynamic recompiler
 * (`0x503782a8`, "Dynamic Recompilation by Eric Traut ...", `0x50370000`-
 * `0x50378xxx`) that emits translated 68k into a RAM CODE CACHE OUTSIDE this
 * window.  Whether the recompiler is armed on a given boot is a MEASUREMENT,
 * not an assumption — a fresh heavy-finder calibration found the interpreter
 * live and the recompiler NOT armed.  Read
 * docs/planning/newsheep/2026-08-22-1086-two-68k-engines.md (and its #1088
 * calibration correction) before building any conclusion on this predicate. */
static inline bool NsPpcIsArenaInstruction(uint32_t pc, bool emulator_ready)
{
	return emulator_ready && pc >= 0x68000000u && pc < 0x68100000u;
}

/* v02.13 has no authenticated DSI-delivery adapter.  Its arena may consume a
 * genuine live-MMU completion, but no fault/rejection may be converted into a
 * result or resumed instruction. */
static inline bool NsPpcArenaCompletedOnlyAccepts(bool completed,
	                                               bool authenticated)
{
	return completed && authenticated;
}

enum NsPpcCanonicalTransactionMode {
	NS_PPC_CANONICAL_DSI = 0,
	NS_PPC_CANONICAL_ARENA_COMPLETED_ONLY
};

static inline NsPpcCanonicalTransactionMode NsPpcCanonicalTransactionFor(
	uint32_t pc, bool emulator_ready)
{
	return NsPpcIsArenaInstruction(pc, emulator_ready)
		? NS_PPC_CANONICAL_ARENA_COMPLETED_ONLY
		: NS_PPC_CANONICAL_DSI;
}

/* One authority predicate owns activation of arena/shadow canonical data and
 * every bounded sub-plan it delegates to.  Keeping the route and transaction
 * planner on this same result prevents an accepted arena transaction from
 * being rejected later merely because the independent VM shadow is not yet
 * published. */
/* `namespace_installed` (#1151 Rung 1, default false at every call site
 * without an explicit fourth argument): a DEFAULT-OFF, ADDITIVE OR-term.
 * docs/newworld-boot/I1151-NK-COLLISION-SHEAR-PROVENANCE.md and
 * I1151-VMEXP-PREVM-ARCH-CHERRYPICK-SCOPING.md §4.2 establish that the
 * NanoKernel installs its real, guest-authored memory namespace at its own
 * cold-init `mtsdr1`, not at the later post-VMInit shadow-publish edge this
 * predicate otherwise waits for. The caller is expected to have already ANDed
 * a gate-armed check into this argument (see
 * ns_m18_nk_namespace_early_authority_armed() / the `[NK-NAMESPACE-EARLY-
 * AUTHORITY]` latch in paged_mmu_live.cpp) -- this predicate itself does not
 * consult any gate, so a caller that always passes true here would silently
 * defeat the default-off contract. Passing false (the default) makes this
 * function byte-identical to its pre-#1151-Rung-1 three-argument form. */
static inline bool NsPpcCanonicalDataAuthority(
	uint32_t pc, bool emulator_ready, bool shadow_published,
	bool namespace_installed = false)
{
	return shadow_published || NsPpcIsArenaInstruction(pc, emulator_ready) ||
	       namespace_installed;
}

/* Canonical arena compilation may emit a native data instruction only when the
 * generic runtime realm terminator owns that complete ISA form.  Real-mode
 * session state does not relax this rule: arena FP/string/multiple/atomic/
 * vector families still require the shared interpreter operand planner. */
static inline bool NsPpcCanonicalDataMustDeopt(
	bool arena_instruction, bool scalar_terminated, bool data_real_mode)
{
	if (scalar_terminated)
		return false;
	return arena_instruction || !data_real_mode;
}

/* Diagnostic falsifier for the DR emulator's paired prefetch invariant.  Keep
 * the aperture lexical: only algebraic halfword loads with update are admitted;
 * neighboring update forms and ordinary halfword loads remain deopted. */
struct NsPpcArenaMmu32Snapshot {
	bool available;
	bool enabled;
	uint8_t raw;
};

/* A provenance receipt matches only when one completed store covers every byte
 * of the later load.  Page coincidence is intentionally insufficient: phys-zero
 * can carry opposite legitimate realms within one 4 KiB numeric page. */
static inline bool NsPpcArenaProvenanceStoreCovers(uint32_t store_ea,
	uint32_t store_width, uint32_t load_ea, uint32_t load_width)
{
	if (!store_width || !load_width) return false;
	const uint64_t store_end = (uint64_t)store_ea + store_width;
	const uint64_t load_end = (uint64_t)load_ea + load_width;
	return store_end <= UINT64_C(0x100000000) &&
	       load_end <= UINT64_C(0x100000000) &&
	       store_ea <= load_ea && store_end >= load_end;
}

static inline bool NsPpcArenaSemanticFetchForm(uint32_t instruction_pc,
	uint32_t opcode, bool emulator_view_available)
{
	return NsPpcIsArenaInstruction(instruction_pc, emulator_view_available) &&
	       opcode == 0xab780000u; /* lha r27,0(r24), completed leader re-fetch */
}

/* MMU32Bit is a guest-owned, reversible 68k low-memory byte.  Read it from the
 * published emulator view for every architectural operand; do not turn a boot
 * milestone into a sticky host mode flag. */
static inline NsPpcArenaMmu32Snapshot NsPpcArenaMmu32ModeSnapshot(
	uint32_t pc, bool emulator_ready, uint64_t emulator_base)
{
	NsPpcArenaMmu32Snapshot result = {false, false, 0};
	if (!NsPpcIsArenaInstruction(pc, emulator_ready) || !emulator_base)
		return result;
	const uint8_t raw = __atomic_load_n(
		(const uint8_t *)(uintptr_t)(emulator_base + 0x0cb2u), __ATOMIC_ACQUIRE);
	result.available = true;
	result.enabled = raw != 0;
	result.raw = raw;
	return result;
}

static inline NsPpcDataRealm NsPpcSelectDataRealm(
	uint32_t pc, uint32_t msr, bool logical_ready, bool logical_active,
	bool emulator_ready)
{
	(void)pc;
	(void)emulator_ready;
	if ((msr & 0x10u) == 0)
		return NS_PPC_DATA_PHYSICAL;
	/* No logical capability means the legacy machine/harness configuration,
	 * whose DR-on direct path remains physical.  A published packed activation
	 * without its required view is the only unavailable combination. */
	if (!logical_ready)
		return logical_active ? NS_PPC_DATA_UNAVAILABLE
		                      : NS_PPC_DATA_PHYSICAL;
	return logical_active ? NS_PPC_DATA_LOGICAL : NS_PPC_DATA_PHYSICAL;
}

static inline bool NsPpcPackedInstructionNeedsCanonical(
	uint32_t pc, uint32_t msr, bool logical_ready, bool logical_active)
{
	return logical_ready && logical_active && (msr & 0x20u) != 0 &&
	       pc >= NS_VM_PACKED_AMBIGUITY_LO && pc < NS_VM_PACKED_AMBIGUITY_HI;
}

enum NsPpcArenaPackedScalarPlan {
	NS_PPC_ARENA_PACKED_NOT_APPLICABLE = 0,
	NS_PPC_ARENA_PACKED_LOGICAL,
	NS_PPC_ARENA_PACKED_MIXED,
	NS_PPC_ARENA_PACKED_UNAVAILABLE
};

/* Authenticate a bounded scalar arena operand against the canonical route's
 * mapping authority before any byte is touched. Requiring every byte to have the same
 * logical owner makes unaligned accesses safe while rejecting a span that
 * crosses into emulator-private storage.  The caller supplies the publication
 * authority used to enter its canonical route; an unrelated legacy latch is
 * not interchangeable evidence. */
static inline NsPpcArenaPackedScalarPlan NsPpcArenaPackedScalarClassify(
	uint32_t pc, bool emulator_ready, bool logical_ready, bool mapping_authenticated,
	uint32_t ea, uint32_t width)
{
	if (!NsPpcIsArenaInstruction(pc, emulator_ready) || !width || width > 8u ||
	    (uint64_t)ea + width > UINT64_C(0x100000000))
		return NS_PPC_ARENA_PACKED_NOT_APPLICABLE;
	unsigned logical = 0;
	for (uint32_t i = 0; i < width; ++i)
		logical += ea + i >= NS_VM_PACKED_AMBIGUITY_LO &&
		           ea + i < NS_VM_PACKED_AMBIGUITY_HI;
	if (!logical)
		return NS_PPC_ARENA_PACKED_NOT_APPLICABLE;
	if (logical != width)
		return NS_PPC_ARENA_PACKED_MIXED;
	if (!logical_ready || !mapping_authenticated)
		return NS_PPC_ARENA_PACKED_UNAVAILABLE;
	return NS_PPC_ARENA_PACKED_LOGICAL;
}

#endif
