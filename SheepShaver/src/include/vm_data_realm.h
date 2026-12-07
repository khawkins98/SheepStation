#ifndef NS_VM_DATA_REALM_H
#define NS_VM_DATA_REALM_H
#include <stdint.h>
#include "mmio_bus.h"
#include "vm_shadow_map.h"
#include "vm_irp_aperture.h"

enum VmDataAccessKind { VM_DATA_READ = 0, VM_DATA_WRITE = 1 };
enum VmDataRealmKind {
	VM_DATA_MMIO_SLOW = 0,
	VM_DATA_EMU_DIRECT,
	VM_DATA_NATMEM_DIRECT,
	VM_DATA_CANONICAL_SLOW,
	VM_DATA_FATAL,
	VM_DATA_LOGICAL_DIRECT
};
/* Number of realm verdicts, for counter arrays that must be able to express EVERY
 * verdict the classifier can return. WHY (technical): the arena branch can return
 * LOGICAL_DIRECT (packed-ambiguity band), so an array sized 5 -- as
 * ns_canonical_scalar_realm_counts originally was -- silently DROPS the verdict the
 * "claimed before the walk" question is about. WHY (plain): a counter that cannot
 * represent an answer reports that answer as zero. */
#define NS_VM_DATA_REALM_KINDS 6
/* Stable names for receipts; index by VmDataRealmKind. */
#define NS_VM_DATA_REALM_NAMES \
	{ "MMIO_SLOW", "EMU_DIRECT", "NATMEM_DIRECT", "CANONICAL_SLOW", \
	  "FATAL", "LOGICAL_DIRECT" }
enum VmArenaOverlapTreatment {
	VM_ARENA_OVERLAP_CANONICAL = 0,
	VM_ARENA_OVERLAP_LOGICAL,
	VM_ARENA_OVERLAP_PHYSICAL
};
struct VmDataRealmRequest {
	uint32_t ea, width, instruction_pc, msr;
	VmDataAccessKind access;
	bool atomic;
	MMIOBusSpanClass mmio;
	/* Arena execution context and the guest's reversible 68k MMU mode are
	 * separate facts.  A mapped host view is capability, never mode authority. */
	bool arena_context;
	bool arena_mmu32_available;
	bool arena_mmu32_enabled;
	bool logical_ready;
	bool shadow_active;
	NsVmShadowActiveGeometry shadow;
	uint32_t ram_base, ram_size, rom_base, rom_size;
	bool dr0_backing_valid;
	bool dr1_bat_identity_span;
	VmArenaOverlapTreatment arena_overlap_treatment;
	/* #2041: the IRP alias's host-page collateral (vm_irp_aperture.h); all zero =
	 * inactive.  Only non-arena requests consult it. */
	NsVmAliasCollateral irp_collateral;
	/* #1151 spike (NS_M18_HTAB_FAULT=2): an arena DR=1 operand outside every
	 * emulator aperture and every identity DBAT walks the HTAB (CANONICAL_SLOW)
	 * instead of the flat EMU view, so a miss becomes a guest DSI. Default false. */
	bool arena_walk_htab;
	/* #1151 level 3: also fault the packed-ambiguity band. Level 2 leaves
	 * [0x00f00000,0x0fc00000) — the System heap — on the #1148 packed logical
	 * view, so ~93% of arena spans never reach the HTAB. Setting this makes the
	 * band obey the same architectural walk as the rest of the arena. Requires
	 * arena_walk_htab; default false. */
	bool arena_walk_htab_packed;
	/* #1151 level 4 (SUBSUMPTION TEST, not a proposal): also let the PUBLISHED VM
	 * SHADOW window walk.  At levels 1-3 NsVmShadowUseEmu() short-circuits to the
	 * hand-built alias BEFORE either walk check, so the shadow is never contested
	 * by the architectural translation.  Setting this drops the arena shadow
	 * short-circuits so the walk answers for the window too, which is the only way
	 * to ask whether the walk would give the same answer the shadow gives.
	 * Requires arena_walk_htab_packed; default false. */
	bool arena_walk_htab_shadow;
	/* #1603 (NS_M18_ARENA_PAST_RAM_FAULT=1): an arena DR=1 operand wholly in
	 * [ram_base+ram_size, vm_extension_end) -- the guest VM's logical extension
	 * above physical RAM, which has no direct backing -- walks the HTAB instead of
	 * reading the EMU view, so a miss is a guest DSI.
	 * Narrow on purpose: unlike arena_walk_htab it leaves every backed arena operand
	 * on its existing route (that knob reshapes the interrupt regime), and unlike the
	 * first draft of this fix it does NOT cover the rest of [RAM end, ROM): whatever
	 * lies above vm_extension_end keeps its existing route. Default false.
	 * ⚠ NARROWED 2026-09-17 (#1653): this comment used to name a "file-mapped window
	 * (0x3f8c2000..0x3fef9000 on the #1603 arm)" as the thing deliberately left out,
	 * and treated it as a bounded object with a rightful flat owner. Read the
	 * retraction narrowly. The range IS file-mapped -- CFM containers are loaded
	 * through the File Mapping API -- so that half stands and is not in dispute.
	 * What is WITHDRAWN is that the window has a RUN-INVARIANT EXTENT: 0x3fef9000 is
	 * the guest's TOP OF LOGICAL SPACE (VMGlobals+0x17c) and 0x3f8c2 is merely where
	 * THAT run's CFM containers began. The extent was a coincidence, and being
	 * file-mapped never entitled the range to a flat route -- serving it flat is
	 * exactly the standing defect in ledger row 1151-NO-PAGEIN-SYNTHESIS (CLOSED,
	 * FALSE as the cause of the #859 park but TRUE as a standing defect): a flat
	 * serve cannot fault, so the guest never learns a page is absent.
	 * What was actually left out was everything above the latched bound -- and the
	 * bound was the CONFIGURED page count where the LOGICAL page count was required. */
	bool arena_fault_past_ram;
	/* Exclusive end of the guest VM's logical address space, as latched by the caller.
	 * 0 = not available: no reroute. The classifier also refuses an end that does not
	 * lie in (RAM end, rom_base]. WHICH FIELD the caller latches is its business and is
	 * selectable: VMGlobals+0x00 << 12 (the CONFIGURED page count -- how much backing
	 * store the guest set up, not how far its addresses run; the pre-#1653 behaviour,
	 * now only the temporary opt-out NS_M18_APR_EXT_BOUND=configured) or
	 * VMGlobals+0x17c << 12 (the 68k VM Manager's top of LOGICAL space; the default
	 * since #1883 Z6, #1653). The #1653 defect in one
	 * sentence: we bounded on configured pages where logical pages were required. */
	uint32_t vm_extension_end;
	/* #1621 T14 (NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0, only with
	 * arena_fault_past_ram): lower bound of the reroute. 0 = RAM end (#1609 as
	 * shipped). A non-zero floor must lie in [ram_base, RAM end); anything else is
	 * ignored (RAM end is used), so a bad floor can only narrow back to #1609.
	 * [floor, RAM end) is rerouted even when vm_extension_end is unavailable,
	 * because its non-identity does not depend on the VM extension: it lies above
	 * the live NK's own usable top (0x0fa23000 at 256 MiB on v02.27).  (#1882 correction: it
	 * was described as "RAM the NK withheld from Bank0"; that Bank0 is our forge
	 * table, which the live NK does not read.  "Maps no guest page to" was argued
	 * from that table, not measured.  See ppc-execute.cpp.)
	 * Ported from diag/1621-t14-bank0-floor a194fbbc5 for #1621 Option 1. */
	uint32_t past_ram_floor;
};
struct VmDataRealmResult {
	VmDataRealmKind kind;
	/* Set only after the classifier reaches #1685's packed-policy decision;
	 * earlier semantic apertures deliberately remain uncounted. */
	bool packed_policy_consulted;
	bool packed_policy_applies;
	VmDataRealmResult(VmDataRealmKind value,
	                  bool consulted=false, bool applies=false)
		: kind(value),
		  packed_policy_consulted(consulted), packed_policy_applies(applies) {}
};
VmDataRealmResult VmDataRealmClassify(const VmDataRealmRequest &request);
#ifdef __cplusplus
static_assert(VM_DATA_LOGICAL_DIRECT + 1 == NS_VM_DATA_REALM_KINDS,
	"NS_VM_DATA_REALM_KINDS must cover every VmDataRealmKind");
#endif
#endif
