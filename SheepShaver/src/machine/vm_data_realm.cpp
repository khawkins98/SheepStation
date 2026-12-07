#include "vm_data_realm.h"

VmDataRealmResult VmDataRealmClassify(const VmDataRealmRequest &r)
{
	if (!r.width || r.width > 32 || (uint64_t)r.ea + r.width > UINT64_C(0x100000000))
		return {VM_DATA_FATAL};
	if (r.mmio == MMIO_SPAN_INVALID || (r.mmio == MMIO_SPAN_RESOLVED && r.atomic))
		return {VM_DATA_FATAL};
	if (r.mmio == MMIO_SPAN_RESOLVED)
		return {VM_DATA_MMIO_SLOW};
	const bool arena = r.arena_context &&
		NsVmArenaInstructionPc(r.instruction_pc);
	if ((arena && (NsVmForgeDataContains(r.ea, r.width) ||
	    NsVmEmuLowmemContains(r.ea, r.width))))
		return {VM_DATA_EMU_DIRECT};
	/* A subpage shadow cannot be represented by Darwin VM aliases, but arena
	 * operands still belong to the 68k emulator namespace.  The interpreter's
	 * byte planner owns body/tail/outside routing as one preflighted transaction;
	 * sending any overlap through the PPC PTE engine would invent a DSI that the
	 * real 68k operand never observes. */
	const bool walk_shadow = arena && r.arena_walk_htab && r.arena_walk_htab_packed &&
		r.arena_walk_htab_shadow && (r.msr & 0x10u) != 0 && !r.dr1_bat_identity_span;
	if (arena && !walk_shadow && r.shadow_active &&
	    r.shadow.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE &&
	    NsVmShadowUseEmu(r.shadow, r.msr, r.ea, r.width))
		return {VM_DATA_EMU_DIRECT};
	if (r.shadow_active && r.shadow.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE &&
	    NsVmShadowUseEmu(r.shadow, r.msr, r.ea, r.width))
		return {VM_DATA_CANONICAL_SLOW};
	if (arena && !walk_shadow && r.shadow_active &&
	    NsVmShadowUseEmu(r.shadow, r.msr, r.ea, r.width))
		return {VM_DATA_EMU_DIRECT};
	/* Authenticated emulator execution owns its operand namespace even with DR=0.
	 * Resolve its semantic apertures before applying the ordinary PPC real-mode
	 * rule, otherwise adjacent lwz/stw operations split one 68k stack between
	 * physical and packed backing. */
	if (arena) {
		const bool packed_policy_applies = NsVmPackedAmbiguityOverlaps(
			r.ram_base, r.ram_size, r.ea, r.width);
		auto packed_result = [packed_policy_applies](VmDataRealmKind kind) {
			return VmDataRealmResult(kind, true, packed_policy_applies);
		};
		/* #1151 level 3: the packed logical view is a stand-in for exactly the
		 * translation the guest page table would give.  When the caller asks for
		 * the architectural walk, take it for the band too: a DR=1 operand that no
		 * identity DBAT covers is resolved by the HTAB, and a miss becomes the DSI
		 * the real machine would raise.  This deliberately bypasses the band's
		 * straddle/mmu32 fatals, which exist only to protect the packed alias. */
		if (r.arena_walk_htab && r.arena_walk_htab_packed &&
		    (r.msr & 0x10u) != 0 && !r.dr1_bat_identity_span) {
			/* The shadow rule has independent authority.  Do not mark it as a
			 * packed-policy consultation: #1685's receipt must not mistake this
			 * level-4 route for a geometry fallback. */
			if (walk_shadow)
				return {VM_DATA_CANONICAL_SLOW};
			if (packed_policy_applies)
				return packed_result(VM_DATA_CANONICAL_SLOW);
		}
		if (packed_policy_applies) {
			/* #1665 F4: use the band constants, not a second copy of the two
			 * literals.  A straddle of either edge is fatal because the packed
			 * alias cannot represent an operand half in and half out.
			 * The predicate has already refused unmeasured geometries, rather than
			 * applying this Core99-only layout to a different machine. */
			const uint64_t end = (uint64_t)r.ea + r.width;
			if (r.ea < NS_VM_PACKED_AMBIGUITY_LO ||
			    end > (uint64_t)NS_VM_PACKED_AMBIGUITY_HI)
				return packed_result(VM_DATA_FATAL);
			if (!r.arena_mmu32_available)
				return packed_result(VM_DATA_FATAL);
			if (!r.arena_mmu32_enabled)
				return packed_result(VM_DATA_EMU_DIRECT);
			return packed_result(r.logical_ready ? VM_DATA_LOGICAL_DIRECT : VM_DATA_FATAL);
		}
		if (r.arena_walk_htab && (r.msr & 0x10u) != 0 && !r.dr1_bat_identity_span)
			return packed_result(VM_DATA_CANONICAL_SLOW);
		/* #1603: the ROM's $FE07 handler probes the faulting DAR with `lbz r4,0(r3)`
		 * (ROM 0x5036e3f8) and relies on that probe MISSING translation: the miss is
		 * how a native page fault becomes the 68k bus error ptch 420 services. EMU
		 * reads past the end of RAM land on the 64 KiB zero slop main_unix.cpp commits
		 * there, so the probe returned and the guest retried its dcbz forever (the
		 * md1 DSI storm, confirmed by arm tR).
		 * Scope: only the guest VM's own logical extension [RAM end, vm_extension_end),
		 * i.e. addresses the guest's VM says exist but physical RAM does not back, so
		 * an architectural walk is the only honest answer. It deliberately does NOT
		 * cover the rest of [RAM end, ROM) -- anything above the latched bound keeps
		 * its existing route -- nor a span straddling RAM end
		 * (partly backed) or the extension end, nor any DR=0 or BAT-covered operand.
		 * With no extension end (0, or not in (RAM end, ROM]) nothing is rerouted.
		 * ⚠ NARROWED 2026-09-17 (#1653): this comment used to justify the exclusion by
		 * naming a "file-mapped window" up there. Narrow reading only: the range IS
		 * file-mapped (CFM containers load through the File Mapping API); what is
		 * WITHDRAWN is that the window has a run-invariant extent, and with it the
		 * implication that being file-mapped entitles a range to a flat route. It does
		 * not -- that is the standing defect in ledger row 1151-NO-PAGEIN-SYNTHESIS
		 * (CLOSED: FALSE as the cause of the #859 park, TRUE as a standing defect).
		 * The real exclusion is arithmetic: everything at or above vm_extension_end,
		 * and pre-#1653 that bound was the guest's CONFIGURED page count where its
		 * LOGICAL page count was required. */
		if (r.arena_fault_past_ram && (r.msr & 0x10u) != 0 && !r.dr1_bat_identity_span &&
		    r.ram_size != 0 && r.rom_base != 0) {
			const uint64_t ram_end = (uint64_t)r.ram_base + r.ram_size;
			const uint64_t ext_end = r.vm_extension_end;
			const uint64_t end = (uint64_t)r.ea + r.width;
			const bool ext_ok = ext_end > ram_end && ext_end <= r.rom_base;
			/* #1621 T14: optional lower floor (default RAM end = #1609 unchanged).
			 * WHY (technical): the NK carves [Bank0 top, RAM end) out of Bank0 for its
			 * own HTAB/KDP frames, so no guest PTE maps a PA there and every DR=1 arena
			 * operand at a logical EA in that band is necessarily non-identity; serving
			 * it flat from the EMU view writes 68k data onto the NK's HTAB frames (#1621
			 * W1: the [$378] ring link at 0fffbd40). WHY (plain): the guest's logical
			 * address there is not the physical RAM with the same number, so reading or
			 * writing that RAM corrupts the kernel's page table.
			 * #1882 correction: the "Bank0" here is our forge table. The live NK does
			 * not read it, and its own usable top is lower (0x0fa23000 at 256 MiB on
			 * v02.27). The floor is our constant, not the NK's carve, and "no guest
			 * PTE maps a PA there" was argued from the forge table, not measured. See
			 * the T14 comment in ppc-execute.cpp.
			 * LIMITS: a floor outside [ram_base, RAM end) is ignored; a span straddling
			 * the floor stays EMU_DIRECT; above RAM end the extension rule is unchanged;
			 * lower logical pages the VM remaps (f7ee-fbff) are NOT covered. */
			const uint64_t floor_ea = (r.past_ram_floor != 0 &&
			    r.past_ram_floor >= r.ram_base && r.past_ram_floor < ram_end)
				? r.past_ram_floor : ram_end;
			const uint64_t top = ext_ok ? ext_end : ram_end;
			if (r.ea >= floor_ea && end <= top && (ext_ok || floor_ea < ram_end))
				return packed_result(VM_DATA_CANONICAL_SLOW);
		}
		return packed_result(VM_DATA_EMU_DIRECT);
	}
	/* #2041: a non-arena operand wholly inside the IRP alias's 16 KiB-host collateral
	 * is served from NATMEM, the forge bytes host C++ and the legacy JIT already see.
	 * WHY: only NATMEM_EMU received the widened alias, so the EMU_DIRECT verdict below
	 * would read live NK pages there while other lanes read the forge (the table[0]
	 * cold/warm word 0x68ff6080 is the known victim).  Arena PCs never reach this line
	 * (the arena branch above returns), so the 68k context's view is unchanged.
	 * Inactive (all-zero record) unless the alias was widened; see vm_irp_aperture.h. */
	if (NsVmAliasCollateralContains(r.irp_collateral, r.ea, r.width))
		return {VM_DATA_NATMEM_DIRECT};
	/* Forge KDP/EDP records and 68k low-memory globals are semantic emulator
	 * apertures, not ordinary PPC RAM.  ROM/NK helpers consume them with DR=0;
	 * resolve their exact, fully-contained spans before real-mode identity or a
	 * phys-zero build redirects the same numeric EA to unrelated physical RAM. */
	if (NsVmForgeDataContains(r.ea, r.width) ||
	    NsVmEmuLowmemContains(r.ea, r.width))
		return {VM_DATA_EMU_DIRECT};
	/* Only ordinary non-arena real-mode operands retain physical identity. */
	if (!(r.msr & 0x10u))
		return {r.dr0_backing_valid ? VM_DATA_NATMEM_DIRECT : VM_DATA_FATAL};
	if (r.shadow_active && NsVmShadowUseEmu(r.shadow, r.msr, r.ea, r.width))
		return {VM_DATA_EMU_DIRECT};
	if (r.dr1_bat_identity_span &&
	    (NsVmDirectRamContains(0u, r.ram_base, r.ea, r.width) ||
	     NsVmDirectRamContains(r.ram_base, r.ram_size, r.ea, r.width) ||
	     (r.access == VM_DATA_READ &&
	      NsVmDirectRamContains(r.rom_base, r.rom_size, r.ea, r.width))))
		return {VM_DATA_NATMEM_DIRECT};
	return {VM_DATA_CANONICAL_SLOW};
}
