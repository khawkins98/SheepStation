#ifndef NS_VM_SHADOW_MAP_H
#define NS_VM_SHADOW_MAP_H
#include <stdint.h>

#include "vm_packed_ambiguity.h"

struct NsVmShadowGeometry {
	uint32_t tail_lo, tail_size;
};

enum NsVmShadowHostPlanKind {
	NS_VM_SHADOW_HOST_ALIAS = 0,
	NS_VM_SHADOW_SUBPAGE_REQUIRED
};

/* Describe the host-page fringe without granting permission to alias it.  A
 * guest mapping may be 4 KiB aligned while Darwin's host pages are 16 KiB.
 * In that case mapping the rounded host envelope would silently translate the
 * prefix and conflate the physical-only tail with the logical heap. */
struct NsVmShadowHostPlan {
	NsVmShadowGeometry geometry;
	NsVmShadowHostPlanKind kind;
	uint32_t host_lo, host_end;
	uint32_t prefix_lo, prefix_size;
	uint32_t suffix_lo, suffix_size;
};

struct NsVmShadowActiveGeometry {
	uint32_t ea, pa, size, union_end;
	/* Keep the first four fields fixed: emitted A64 reads union_end at +12. */
	uint32_t mode, reserved;
	uint64_t tail_host_base;
};

enum NsVmShadowActiveMode {
	NS_VM_SHADOW_ACTIVE_HOST_ALIAS = 0,
	NS_VM_SHADOW_ACTIVE_SUBPAGE = 1
};

/* ⚠ Same caveat as NsPpcIsArenaInstruction(): this is the relocated ROM window
 * that HOSTS the 68k emulation code, not a claim about engine ownership.  The
 * ROM holds two 68k engines (interpreter + dynamic recompiler); if the
 * recompiler is armed — a measurement, never an assumption — translated 68k
 * runs from a RAM code cache OUTSIDE this range and this predicate reads false
 * for genuinely-68k work.  See
 * docs/planning/newsheep/2026-08-22-1086-two-68k-engines.md. */
static inline bool NsVmArenaInstructionPc(uint32_t pc)
{
	return pc >= 0x68000000u && pc < 0x68100000u;
}

/* The relocated main-RAM aperture is already a direct NATMEM realm. Admit an
 * architectural access only when the complete operation fits: accepting a
 * boundary overlap would let one instruction split between direct and MMU
 * views, while 64-bit ends make 32-bit address wrap fail closed. */
static inline bool NsVmDirectRamContains(uint32_t ram_base, uint32_t ram_size,
	                                      uint32_t addr, uint32_t width)
{
	if (!ram_size || !width)
		return false;
	const uint64_t ram_end = (uint64_t)ram_base + ram_size;
	const uint64_t access_end = (uint64_t)addr + width;
	return ram_end <= UINT64_C(0x100000000) && addr >= ram_base &&
	       access_end <= ram_end;
}

/* The established forge-KDP pointer realm is distinct from the 1 MiB
 * executable arena. ROM helpers legitimately consume its KDP/EDP/Hnfo records
 * through NATMEM_EMU; broader top-up mapping availability grants no authority
 * to widen this semantic routing interval. */
static inline bool NsVmForgeDataContains(uint32_t addr, uint32_t width)
{
	return NsVmDirectRamContains(0x68ff0000u, 0x00010000u, addr, width);
}

/* NATMEM_EMU deliberately overlays this 68k low-memory regime with private
 * backing so its vectors/globals cannot collide with PPC physical page zero. */
static inline bool NsVmEmuLowmemContains(uint32_t addr, uint32_t width)
{
	return NsVmDirectRamContains(0u, 0x3000u, addr, width);
}

/* #1685: this layout is measured only for base-0/256 MiB.  Other geometries
 * fail closed by declining the special packed policy; they are not assigned a
 * guessed replacement interval.  A 64/128 MiB boot must still demonstrate the
 * fallback with the in-band geometry receipt before this becomes a broader
 * compatibility claim.  WHAT THIS DOES NOT ESTABLISH: nothing about whether an
 * address in the band is mapped -- this remains a numeric interval test only. */

/* True only for the one geometry that measured this packed layout. */
static inline bool NsVmPackedAmbiguityBandAppliesTo(uint32_t ram_base,
                                                    uint32_t ram_size)
{
	return ram_base == 0u && ram_size == 0x10000000u;
}

/* Phys-zero introduces exactly one numeric ambiguity: packed logical bank 1
 * overlaps different physical storage in this interval. Any touching operand
 * needs architectural translation; outside it the arena's legacy EMU view is
 * already the complete collection of RAM/ROM/context aliases.  The layout was
 * measured only for RAM [0, 256 MiB); other geometries decline this special
 * policy and retain their caller's ordinary routing. */
static inline bool NsVmPackedAmbiguityOverlaps(uint32_t ram_base,
                                               uint32_t ram_size,
                                               uint32_t addr, uint32_t width)
{
	if (!NsVmPackedAmbiguityBandAppliesTo(ram_base, ram_size) || !width)
		return false;
	const uint64_t end = (uint64_t)addr + width;
	return end > (uint64_t)NS_VM_PACKED_AMBIGUITY_LO &&
	       addr < NS_VM_PACKED_AMBIGUITY_HI;
}

static inline bool NsVmShadowGeometryFor(uint32_t ea, uint32_t pa, uint32_t size,
	                                      uint32_t host_page, NsVmShadowGeometry *out)
{
	if (!out || !size || !host_page || (host_page & (host_page - 1u)) ||
	    (ea | pa | size) & (host_page - 1u) || pa < ea || pa - ea >= size)
		return false;
	out->tail_lo = ea + size;
	out->tail_size = pa - ea;
	return out->tail_lo >= ea;
}

static inline bool NsVmShadowHostPlanFor(uint32_t ea, uint32_t pa, uint32_t size,
	                                      uint32_t guest_page, uint32_t host_page,
	                                      NsVmShadowHostPlan *out)
{
	if (!out || !size || !guest_page || !host_page ||
	    (guest_page & (guest_page - 1u)) || (host_page & (host_page - 1u)) ||
	    guest_page > host_page || (host_page % guest_page) != 0 ||
	    (ea | pa | size) & (guest_page - 1u) || pa < ea ||
	    pa - ea != host_page || pa - ea >= size)
		return false;
	const uint64_t logical_end64 = (uint64_t)ea + size;
	const uint64_t physical_end64 = (uint64_t)pa + size;
	if (logical_end64 > UINT32_MAX || physical_end64 > UINT32_MAX)
		return false;
	const uint32_t logical_end = (uint32_t)logical_end64;
	const uint64_t rounded_end64 =
		(logical_end64 + host_page - 1u) & ~(uint64_t)(host_page - 1u);
	if (rounded_end64 > UINT32_MAX)
		return false;
	out->geometry.tail_lo = logical_end;
	out->geometry.tail_size = pa - ea;
	out->host_lo = ea & ~(host_page - 1u);
	out->host_end = (uint32_t)rounded_end64;
	out->prefix_lo = out->host_lo;
	out->prefix_size = ea - out->host_lo;
	out->suffix_lo = logical_end;
	out->suffix_size = out->host_end - logical_end;
	out->kind = (out->prefix_size == 0 && out->suffix_size == 0 &&
	             (pa & (host_page - 1u)) == 0)
		? NS_VM_SHADOW_HOST_ALIAS : NS_VM_SHADOW_SUBPAGE_REQUIRED;
	return true;
}

extern "C" bool ns_m18_vm_shadow_publish(uint32_t ea, uint32_t pa, uint32_t size);
extern "C" bool ns_m18_vm_shadow_active_geometry(NsVmShadowActiveGeometry *out);
extern "C" volatile uint32_t ns_m18_vm_shadow_active_flag;
/* CPU-owned successful-publication identity; not a PTE mutation generation. */
extern "C" uint32_t ns_m18_vm_shadow_publication_generation;
extern "C" volatile uint32_t ns_m18_vm_shadow_jit_flush_pending;
extern "C" NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry;

/* #1148 default-off diagnostic receipt.  The authenticated selector-0 EMUL_OP
 * mints one token after it has advanced PC; execution lanes may then report a
 * bounded post-publication entry/exit sequence.  It is observational only. */
extern "C" void ns_m18_vm_postpublish_receipt_arm(uint32_t next_pc);
extern "C" void ns_m18_vm_postpublish_receipt_entry(const char *lane, uint32_t pc,
	uint32_t r1, uint32_t r7, uint32_t r8, uint32_t r9, uint32_t r14,
	uint32_t r15, uint32_t r16, uint32_t r17, uint32_t r19, uint32_t lr, uint32_t cr);
extern "C" void ns_m18_vm_postpublish_receipt_store_history(uint32_t pc,
	uint32_t r8, uint32_t r9, uint32_t r14, uint32_t r15, uint32_t r16,
	uint32_t r17, uint32_t r19, uint32_t lr);
extern "C" void ns_m18_vm_postpublish_receipt_store_context(uint32_t pc,
	uint32_t r26, uint32_t r29, uint32_t r31);
extern "C" void ns_m18_vm_postpublish_receipt_exit(uint32_t entry_pc,
	uint32_t exit_pc, int n_insns, unsigned compile_status, unsigned stop_cause);
/* Default-off, bounded scheduler observer.  The callback is emitted only at the
 * two exact MakeUnready/MakeReady entries and only records already-live ABI
 * operands after the authenticated receipt; it never schedules or writes. */
extern "C" void ns_m18_vm_postpublish_scheduler_transition(uint32_t pc,
	uint32_t r1, uint32_t task, uint32_t lr, uint32_t cr);
/* True only after the exact authenticated `f18c28 -> f2391c` continuation.
 * A diagnostic consumer may use this as an occurrence boundary, but must never
 * treat the optional receipt as authority to alter guest execution. */
extern "C" bool ns_m18_vm_postpublish_receipt_postanchor_active(void);

/* #1148 default-off C5 continuation receipt. The C5 observer mints this only
 * after the authenticated post-init success path reaches its final zero return.
 * Separate inner and outer frames plus both authored epilogues are invocation/
 * content owned; the dispatch seam observes the final native compound RTS
 * without selecting or changing context. */
extern "C" void ns_m18_vm_payload_return_receipt_arm(uint32_t entry_a6,
	uint32_t saved_a6, uint32_t entry_sp, uint32_t continuation,
	uint32_t payload_mp);
extern "C" void ns_m18_vm_payload_return_epilogue_step(uint32_t canonical_pc,
	uint32_t raw_r24, uint32_t opcode, uint32_t a6, uint32_t a7,
	uint32_t execute_depth);
extern "C" bool ns_m18_vm_payload_return_epilogue_pending(void);
extern "C" bool ns_m18_vm_payload_return_epilogue_authenticated(void);

/* Pure routing predicate shared by both engines. Any overlap with the published
 * union selects one view for the whole instruction access. Containment is not
 * enough: a boundary-straddling load/store must not split across host views. */
static inline bool NsVmShadowUseEmu(const NsVmShadowActiveGeometry &g,
	                                 uint32_t msr, uint32_t addr, uint32_t width)
{
	if (!(msr & 0x10u) || !width || g.union_end <= g.ea)
		return false;
	const uint64_t end = (uint64_t)addr + width;
	return end > g.ea && addr < g.union_end;
}

static inline bool NsVmShadowSubpageBodyContains(
	const NsVmShadowActiveGeometry &g, uint32_t msr, uint32_t addr, uint32_t width)
{
	return g.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE && (msr & 0x10u) &&
	       NsVmDirectRamContains(g.ea, g.size, addr, width);
}

static inline bool NsVmShadowSubpageTailContains(
	const NsVmShadowActiveGeometry &g, uint32_t msr, uint32_t addr, uint32_t width)
{
	return g.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE && g.tail_host_base &&
	       (msr & 0x10u) &&
	       NsVmDirectRamContains(g.ea + g.size, g.pa - g.ea, addr, width);
}

enum NsVmArenaShadowOwner {
	NS_VM_ARENA_SHADOW_BODY = 0,
	NS_VM_ARENA_SHADOW_TAIL,
	NS_VM_ARENA_SHADOW_EMU
};

struct NsVmArenaShadowByteRoute {
	NsVmArenaShadowOwner owner;
	uint32_t offset;
};

enum NsVmArenaShadowPlanStatus {
	NS_VM_ARENA_SHADOW_NOT_APPLICABLE = 0,
	NS_VM_ARENA_SHADOW_READY,
	NS_VM_ARENA_SHADOW_INVALID
};

/* The arena byte planner below exists for exactly one publication shape: the
 * SUBPAGE mode, whose 4 KiB EA/PA alias Darwin's 16 KiB pages cannot express.
 * An aligned HOST_ALIAS publication has already installed the physical backing
 * *inside* the NATMEM_EMU view, so an arena operand there is served by the
 * ordinary EMU base and must never be routed through this planner.  The JIT
 * states the same contract ("Aligned HOST_ALIAS shadows retain the native arena
 * path") and VmDataRealmClassify returns VM_DATA_EMU_DIRECT for it; keeping the
 * predicate here is what makes the two engines provably agree.
 *
 * WHY a predicate and not an inline `mode ==` test: before this existed the
 * interpreter's pointer resolver was the only consumer missing the check, so a
 * HOST_ALIAS publication made every interpreted arena data access reach
 * NsVmArenaShadowPlanBytes, which rejects a non-subpage geometry as INVALID and
 * aborts the process (#1151).  That was latent for as long as the guest happened
 * to pick a 16 KiB-*unaligned* EA. */
static inline bool NsVmArenaShadowPlanApplies(
	const NsVmShadowActiveGeometry &g, uint32_t shadow_active, uint32_t pc)
{
	return shadow_active != 0 && NsVmArenaInstructionPc(pc) &&
	       g.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE;
}

/* The 68k interpreter arena names an emulator-owned operand namespace, not a
 * PPC task's pageable data.  Darwin's sub-host-page fallback cannot express
 * the published EA-to-PA alias in host page tables, so classify every byte before
 * touching storage: with DR set, logical body bytes select their translated
 * physical backing; with DR clear they retain EMU identity.  The physical-only
 * fringe always selects the detached EMU snapshot, so toggling DR cannot split
 * its authority.  All other bytes retain the established EMU view.  The
 * snapshot does not mirror
 * ordinary PPC tail EAs: those remain a separate architectural/PTE namespace,
 * just as the aligned host-alias implementation keeps this EMU fringe private.
 * Byte planning makes a
 * boundary transaction preflightable without ever manufacturing a PPC DSI. */
static inline NsVmArenaShadowPlanStatus NsVmArenaShadowPlanBytes(
	const NsVmShadowActiveGeometry &g, uint32_t msr, uint32_t addr,
	uint32_t width, NsVmArenaShadowByteRoute *out)
{
	if (!out || g.mode != NS_VM_SHADOW_ACTIVE_SUBPAGE ||
	    !width || width > 128u || g.pa < g.ea || g.pa - g.ea >= g.size ||
	    g.union_end != g.pa + g.size || g.union_end < g.pa ||
	    !g.tail_host_base || (uint64_t)addr + width > UINT64_C(0x100000000))
		return NS_VM_ARENA_SHADOW_INVALID;
	const uint32_t body_end = g.ea + g.size;
	if (body_end < g.ea)
		return NS_VM_ARENA_SHADOW_INVALID;
	const uint64_t access_end = (uint64_t)addr + width;
	if (access_end <= g.ea || addr >= g.union_end)
		return NS_VM_ARENA_SHADOW_NOT_APPLICABLE;
	for (uint32_t i = 0; i < width; ++i) {
		const uint32_t byte = addr + i;
		if ((msr & 0x10u) && byte >= g.ea && byte < body_end) {
			out[i].owner = NS_VM_ARENA_SHADOW_BODY;
			out[i].offset = (g.pa - g.ea) + byte;
		} else if (byte >= body_end && byte < g.union_end) {
			out[i].owner = NS_VM_ARENA_SHADOW_TAIL;
			out[i].offset = byte - body_end;
		} else {
			out[i].owner = NS_VM_ARENA_SHADOW_EMU;
			out[i].offset = byte;
		}
	}
	return NS_VM_ARENA_SHADOW_READY;
}

static inline uint64_t NsVmArenaShadowAssembleScalar(
	const uint8_t *bytes, uint32_t width, bool reversed)
{
	uint64_t value = 0;
	if (!bytes || !width || width > 8u)
		return 0;
	for (uint32_t i = 0; i < width; ++i) {
		const uint32_t shift = reversed ? i * 8u : (width - 1u - i) * 8u;
		value |= (uint64_t)bytes[i] << shift;
	}
	return value;
}

static inline bool NsVmArenaShadowScatterScalar(
	uint64_t value, uint32_t width, bool reversed, uint8_t *bytes)
{
	if (!bytes || !width || width > 8u)
		return false;
	for (uint32_t i = 0; i < width; ++i) {
		const uint32_t shift = reversed ? i * 8u : (width - 1u - i) * 8u;
		bytes[i] = (uint8_t)(value >> shift);
	}
	return true;
}

/* The current CPU model reserves by architectural EA, not physical granule.
 * Keep that limitation explicit: two EAs that alias the same shadow backing do
 * not pair until the emulator owns a proven physical reservation contract. */
static inline bool NsVmShadowReservationMatches(uint32_t reserved_ea,
	                                             uint32_t access_ea)
{
	return reserved_ea == access_ea;
}
#endif
