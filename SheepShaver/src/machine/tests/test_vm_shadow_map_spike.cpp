/* Standalone Darwin feasibility test for a translated VM range whose EA and PA
 * numerically overlap.  No emulator code is linked: this proves only the host
 * mapping transaction required before wiring the authenticated selector-4 seam. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../include/vm_shadow_map.h"

static int test_route_predicate()
{
	NsVmShadowHostPlan aligned = {};
	if (!NsVmShadowHostPlanFor(0x00378000u, 0x0037c000u, 0x00100000u,
	                           0x1000u, 0x4000u, &aligned)) return 1;
	if (aligned.kind != NS_VM_SHADOW_HOST_ALIAS ||
	    aligned.geometry.tail_lo != 0x00478000u ||
	    aligned.geometry.tail_size != 0x4000u ||
	    aligned.host_lo != 0x00378000u || aligned.host_end != 0x00478000u ||
	    aligned.prefix_size != 0 || aligned.suffix_size != 0) return 2;
	NsVmShadowHostPlan subpage = {};
	if (!NsVmShadowHostPlanFor(0x00381000u, 0x00385000u, 0x00100000u,
	                           0x1000u, 0x4000u, &subpage)) return 3;
	if (subpage.kind != NS_VM_SHADOW_SUBPAGE_REQUIRED ||
	    subpage.geometry.tail_lo != 0x00481000u ||
	    subpage.geometry.tail_size != 0x4000u ||
	    subpage.host_lo != 0x00380000u || subpage.host_end != 0x00484000u ||
	    subpage.prefix_lo != 0x00380000u || subpage.prefix_size != 0x1000u ||
	    subpage.suffix_lo != 0x00481000u || subpage.suffix_size != 0x3000u)
		return 4;
	/* Rounding this request to host pages would wrongly translate the 4 KiB
	 * prefix and alias 12 KiB of the physical-only tail. */
	if (NsVmShadowGeometryFor(0x00381000u, 0x00385000u, 0x00100000u,
	                          0x4000u, &subpage.geometry)) return 5;
	NsVmShadowHostPlan invalid = {};
	if (NsVmShadowHostPlanFor(0x004000u, 0x005000u, 0x004000u,
	                          0x1000u, 0x4000u, &invalid)) return 6;
	if (NsVmShadowHostPlanFor(0x004000u, 0x008000u, 0x004000u,
	                          0x1800u, 0x4000u, &invalid)) return 7;
	if (NsVmShadowHostPlanFor(0xffff0000u, 0xffff4000u, 0x00010000u,
	                          0x1000u, 0x4000u, &invalid)) return 8;
	if (NsVmShadowHostPlanFor(0xfffe8000u, 0xfffec000u, 0x00014000u,
	                          0x1000u, 0x4000u, &invalid)) return 9;
	/* Asymmetric host offsets cannot acquire alias authority even if a future
	 * caller relaxes the exact +host-page contract. */
	if (NsVmShadowHostPlanFor(0x004000u, 0x009000u, 0x008000u,
	                          0x1000u, 0x4000u, &invalid)) return 129;
	if (NsVmArenaInstructionPc(0x67ffffffu)) return 10;
	if (!NsVmArenaInstructionPc(0x68000000u)) return 11;
	if (!NsVmArenaInstructionPc(0x6806a9bcu)) return 12;
	if (!NsVmArenaInstructionPc(0x680fffffu)) return 13;
	if (NsVmArenaInstructionPc(0x68100000u)) return 14;
	if (!NsVmForgeDataContains(0x68fff778u, 4u)) return 16;
	if (!NsVmEmuLowmemContains(0x2b6u, 4u)) return 17;
	if (!NsVmDirectRamContains(0x50000000u, 0x00400000u, 0x5000bbb8u, 2u)) return 18;
	if (!NsVmDirectRamContains(0u, 0x10000000u, 0x0fffdfd0u, 4u)) return 19;
	const uint32_t ram_base = 0x10000000u;
	const uint32_t ram_size = 0x10000000u;
	const uint32_t widths[] = {1u, 2u, 4u, 8u, 16u, 32u, 128u};
	if (!NsVmDirectRamContains(ram_base, ram_size, 0x1006c62au, 1u)) return 15;
	for (unsigned i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
		const uint32_t w = widths[i];
		if (!NsVmForgeDataContains(0x68ff0000u, w)) return 130 + i;
		if (!NsVmForgeDataContains(0x69000000u - w, w)) return 140 + i;
		if (NsVmForgeDataContains(0x68feffffu, w)) return 150 + i;
		if (NsVmForgeDataContains(0x69000000u - (w - 1u), w)) return 160 + i;
		if (!NsVmEmuLowmemContains(0u, w)) return 170 + i;
		if (!NsVmEmuLowmemContains(0x3000u - w, w)) return 180 + i;
		if (NsVmEmuLowmemContains(0x3000u - (w - 1u), w)) return 190 + i;
		if (!NsVmDirectRamContains(0x50000000u, 0x00400000u,
		                              0x50000000u, w)) return 200 + i;
		if (!NsVmDirectRamContains(0x50000000u, 0x00400000u,
		                              0x50400000u - w, w)) return 210 + i;
		if (NsVmDirectRamContains(0x50000000u, 0x00400000u,
		                             0x4fffffffu, w)) return 220 + i;
		if (NsVmDirectRamContains(0x50000000u, 0x00400000u,
		                             0x50400000u - (w - 1u), w)) return 230 + i;
		if (!NsVmDirectRamContains(0u, 0x10000000u, 0u, w)) return 240 + i;
		if (!NsVmDirectRamContains(0u, 0x10000000u,
		                              0x10000000u - w, w)) return 250 + i;
		if (NsVmDirectRamContains(0u, 0x10000000u,
		                             0x10000000u - (w - 1u), w)) return 260 + i;
		if (!NsVmDirectRamContains(ram_base, ram_size, ram_base, w)) return 80 + i;
		if (!NsVmDirectRamContains(ram_base, ram_size,
		                              ram_base + ram_size - w, w)) return 90 + i;
		if (NsVmDirectRamContains(ram_base, ram_size, ram_base - 1u, w)) return 100 + i;
		if (NsVmDirectRamContains(ram_base, ram_size,
		                             ram_base + ram_size - (w - 1u), w)) return 110 + i;
	}
	if (NsVmDirectRamContains(0xfffffff0u, 0x20u, 0xfffffff0u, 1u)) return 120;
	const NsVmShadowActiveGeometry g = {0x10358000u, 0x1035c000u,
	        0x00100000u, 0x1045c000u};
	if (NsVmShadowUseEmu(g, 0x0000d032u, 0x10358000u, 1u) != true) return 20;
	if (NsVmShadowUseEmu(g, 0x0000d022u, 0x10358000u, 1u) != false) return 21;
	if (NsVmShadowUseEmu(g, 0x0000d032u, 0x10357fffu, 1u) != false) return 22;
	if (NsVmShadowUseEmu(g, 0x0000d032u, 0x1045bfffu, 1u) != true) return 23;
	if (NsVmShadowUseEmu(g, 0x0000d032u, 0x1045bfffu, 2u) != true) return 24;
	if (NsVmShadowUseEmu(g, 0x0000d032u, 0xffffffffu, 4u) != false) return 25;
	for (unsigned i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
		const uint32_t w = widths[i];
		/* First/last-byte overlap routes the complete access through EMU. */
		if (!NsVmShadowUseEmu(g, 0x10u, g.ea - (w - 1u), w)) return 30 + i;
		if (!NsVmShadowUseEmu(g, 0x10u, g.union_end - 1u, w)) return 40 + i;
		/* Touching but not intersecting either half-open boundary stays legacy. */
		if (NsVmShadowUseEmu(g, 0x10u, g.ea - w, w)) return 50 + i;
		if (NsVmShadowUseEmu(g, 0x10u, g.union_end, w)) return 60 + i;
	}
	if (!NsVmShadowReservationMatches(g.ea, g.ea)) return 70;
	if (NsVmShadowReservationMatches(g.ea, g.pa)) return 71;
	const NsVmShadowActiveGeometry sg = {
		0x00381000u, 0x00385000u, 0x00100000u, 0x00485000u,
		NS_VM_SHADOW_ACTIVE_SUBPAGE, 0u, UINT64_C(0x123400000000)
	};
	NsVmArenaShadowByteRoute route[128];
	/* Body addresses translate by +0x4000, including the last body byte. */
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.ea, 1u, route) != NS_VM_ARENA_SHADOW_READY ||
	    route[0].owner != NS_VM_ARENA_SHADOW_BODY ||
	    route[0].offset != sg.pa) return 270;
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.ea + sg.size - 1u, 1u, route) != NS_VM_ARENA_SHADOW_READY ||
	    route[0].owner != NS_VM_ARENA_SHADOW_BODY ||
	    route[0].offset != sg.pa + sg.size - 1u) return 271;
	/* A scalar straddle is one preflighted body/tail transaction. */
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.ea + sg.size - 1u, 2u, route) != NS_VM_ARENA_SHADOW_READY ||
	    route[0].owner != NS_VM_ARENA_SHADOW_BODY ||
	    route[1].owner != NS_VM_ARENA_SHADOW_TAIL ||
	    route[1].offset != 0u) return 272;
	/* A cache-line/vector-sized span can cross both union edges; outside bytes
	 * retain EMU ownership instead of gaining shadow authority by overlap. */
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.ea - 1u, 32u, route) != NS_VM_ARENA_SHADOW_READY ||
	    route[0].owner != NS_VM_ARENA_SHADOW_EMU ||
	    route[1].owner != NS_VM_ARENA_SHADOW_BODY) return 273;
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.union_end - 1u, 2u, route) != NS_VM_ARENA_SHADOW_READY ||
	    route[0].owner != NS_VM_ARENA_SHADOW_TAIL ||
	    route[1].owner != NS_VM_ARENA_SHADOW_EMU) return 274;
	for (unsigned wi = 0; wi < sizeof(widths) / sizeof(widths[0]); ++wi) {
		if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.ea + 0x20u,
		                              widths[wi], route) != NS_VM_ARENA_SHADOW_READY) return 280 + wi;
	}
	/* DR changes body translation only; the detached EMU fringe has one owner
	 * across mode transitions. */
	if (NsVmArenaShadowPlanBytes(sg, 0u, sg.ea, 4u, route) != NS_VM_ARENA_SHADOW_READY ||
	    route[0].owner != NS_VM_ARENA_SHADOW_EMU || route[0].offset != sg.ea) return 290;
	if (NsVmArenaShadowPlanBytes(sg, 0u, sg.ea + sg.size, 4u, route) != NS_VM_ARENA_SHADOW_READY ||
	    route[0].owner != NS_VM_ARENA_SHADOW_TAIL || route[0].offset != 0u) return 293;
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, 0xfffffff0u, 32u, route) != NS_VM_ARENA_SHADOW_INVALID) return 291;
	NsVmShadowActiveGeometry bad = sg; bad.tail_host_base = 0;
	if (NsVmArenaShadowPlanBytes(bad, 0x10u, sg.ea, 4u, route) != NS_VM_ARENA_SHADOW_INVALID) return 292;
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, 0x00f00000u, 4u, route) !=
	    NS_VM_ARENA_SHADOW_NOT_APPLICABLE) return 294;
	/* A future fast rejection must preserve these exact planner verdicts for
	 * every interpreted span width and for malformed geometry. Merely testing
	 * the scalar 4-byte case would miss string/vector boundary crossings. */
	for (unsigned wi = 0; wi < sizeof(widths) / sizeof(widths[0]); ++wi) {
		const uint32_t w = widths[wi];
		if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.ea - w, w, route) !=
		    NS_VM_ARENA_SHADOW_NOT_APPLICABLE) return 330 + wi;
		if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.union_end, w, route) !=
		    NS_VM_ARENA_SHADOW_NOT_APPLICABLE) return 340 + wi;
		if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.ea - w + 1u, w, route) !=
		    NS_VM_ARENA_SHADOW_READY || route[w - 1u].owner != NS_VM_ARENA_SHADOW_BODY)
			return 350 + wi;
		if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.union_end - 1u, w, route) !=
		    NS_VM_ARENA_SHADOW_READY || route[0].owner != NS_VM_ARENA_SHADOW_TAIL ||
		    (w > 1u && route[1u].owner != NS_VM_ARENA_SHADOW_EMU)) return 360 + wi;
		if (w > 1u && NsVmArenaShadowPlanBytes(sg, 0x10u, 0xffffffffu, w, route) !=
		    NS_VM_ARENA_SHADOW_INVALID) return 370 + wi;
	}
	bad = sg; bad.union_end--;
	if (NsVmArenaShadowPlanBytes(bad, 0x10u, 0x00f00000u, 4u, route) !=
	    NS_VM_ARENA_SHADOW_INVALID) return 380;
	/* lmw/stmw can cover 128 bytes; both asymmetric union boundaries must be
	 * completely classified before the first scalar loop iteration. */
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.ea - 64u, 128u, route) !=
	    NS_VM_ARENA_SHADOW_READY || route[63].owner != NS_VM_ARENA_SHADOW_EMU ||
	    route[64].owner != NS_VM_ARENA_SHADOW_BODY) return 295;
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, sg.union_end - 64u, 128u, route) !=
	    NS_VM_ARENA_SHADOW_READY || route[63].owner != NS_VM_ARENA_SHADOW_TAIL ||
	    route[64].owner != NS_VM_ARENA_SHADOW_EMU) return 296;
	/* #1151 regression: the byte planner is SUBPAGE-only.  An aligned HOST_ALIAS
	 * publication installs its physical backing inside the NATMEM_EMU view, so
	 * arena operands must be declined here and served by the ordinary EMU base.
	 * Before NsVmArenaShadowPlanApplies existed, the interpreter reached
	 * NsVmArenaShadowPlanBytes with a HOST_ALIAS geometry, which classifies a
	 * non-subpage mode as INVALID and aborted the process on the first
	 * interpreted arena data access. */
	const NsVmShadowActiveGeometry hg = {
		0x00370000u, 0x00374000u, 0x00100000u, 0x00474000u,
		NS_VM_SHADOW_ACTIVE_HOST_ALIAS, 0u, 0u
	};
	const uint32_t arena_pc = 0x6806a9bcu;   /* the live #1151 faulting PC */
	const uint32_t nonarena_pc = 0x50312250u;
	/* The planner itself still rejects a non-subpage geometry: that is exactly
	 * why the caller must never hand it one. */
	if (NsVmArenaShadowPlanBytes(hg, 0x10u, hg.ea, 4u, route) !=
	    NS_VM_ARENA_SHADOW_INVALID) return 310;
	/* The gate declines HOST_ALIAS for an arena PC ... */
	if (NsVmArenaShadowPlanApplies(hg, 1u, arena_pc)) return 311;
	/* The live operand that aborted (ea=0x0008987a width=1) is far below the
	 * published window, so under a well-formed SUBPAGE geometry the planner
	 * would simply have declined it -- the abort was never about this EA. */
	if (NsVmArenaShadowPlanBytes(sg, 0x10u, 0x0008987au, 1u, route) !=
	    NS_VM_ARENA_SHADOW_NOT_APPLICABLE) return 312;
	/* A subpage publication at an arena PC is the one shape it admits. */
	if (!NsVmArenaShadowPlanApplies(sg, 1u, arena_pc)) return 313;
	if (!NsVmArenaShadowPlanApplies(sg, 1u, 0x68000000u)) return 314;
	if (!NsVmArenaShadowPlanApplies(sg, 1u, 0x680fffffu)) return 315;
	/* Inactive shadow and non-arena PCs are declined under both modes. */
	if (NsVmArenaShadowPlanApplies(sg, 0u, arena_pc)) return 316;
	if (NsVmArenaShadowPlanApplies(sg, 1u, nonarena_pc)) return 317;
	if (NsVmArenaShadowPlanApplies(sg, 1u, 0x67ffffffu)) return 318;
	if (NsVmArenaShadowPlanApplies(sg, 1u, 0x68100000u)) return 319;
	if (NsVmArenaShadowPlanApplies(hg, 0u, arena_pc)) return 320;
	if (NsVmArenaShadowPlanApplies(hg, 1u, nonarena_pc)) return 321;
	const uint8_t asymmetric[8] = {0x81,0x23,0x45,0x67,0x89,0xab,0xcd,0xef};
	if (NsVmArenaShadowAssembleScalar(asymmetric, 4u, false) !=
	    UINT64_C(0x81234567)) return 297;
	if (NsVmArenaShadowAssembleScalar(asymmetric, 4u, true) !=
	    UINT64_C(0x67452381)) return 298;
	uint8_t scattered[8] = {};
	if (!NsVmArenaShadowScatterScalar(UINT64_C(0x81234567), 4u, false, scattered) ||
	    memcmp(scattered, asymmetric, 4u) != 0) return 299;
	if (!NsVmArenaShadowScatterScalar(UINT64_C(0x67452381), 4u, true, scattered) ||
	    memcmp(scattered, asymmetric, 4u) != 0) return 300;
	const uint32_t vector_words[4] = {
		0x81234567u, 0x89abcdefu, 0x10213243u, 0x54657687u
	};
	uint8_t vector_bytes[16] = {};
	for (unsigned word = 0; word < 4; ++word)
		if (!NsVmArenaShadowScatterScalar(
		        vector_words[word], 4u, false, vector_bytes + word * 4u)) return 301;
	for (unsigned word = 0; word < 4; ++word)
		if (NsVmArenaShadowAssembleScalar(
		        vector_bytes + word * 4u, 4u, false) != vector_words[word]) return 302;
	return 0;
}

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
#include <mach/mach.h>
#include <mach/mach_vm.h>

static uint32_t rd(mach_vm_address_t p) { return *(volatile uint32_t *)p; }
static void wr(mach_vm_address_t p, uint32_t v) { *(volatile uint32_t *)p = v; }

int main()
{
	if (int rc = test_route_predicate()) return rc;
	const mach_vm_size_t page = 0x4000;
	const mach_vm_size_t span = 0x100000;
	const mach_vm_offset_t ea = 0x100000;
	const mach_vm_offset_t pa = ea + page;
	const mach_vm_offset_t logical_collision = ea + span;
	kern_return_t kr;

	mach_vm_address_t phys = 0;
	kr = mach_vm_allocate(mach_task_self(), &phys, 0x400000, VM_FLAGS_ANYWHERE);
	if (kr != KERN_SUCCESS) return 1;
	mach_vm_address_t emu = 0;
	vm_prot_t cur = 0, max = 0;
	kr = mach_vm_remap(mach_task_self(), &emu, 0x400000, 0, VM_FLAGS_ANYWHERE,
	                   mach_task_self(), phys, FALSE, &cur, &max, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) return 2;

	wr(phys + pa, 0x50485953);       // "PHYS"
	wr(phys + ea, 0x45414f4c);       // "EAOL"
	wr(phys + logical_collision, 0x4c4f4749); // "LOGI", first EA outside mapping

	/* Only the physical-only tail lies outside the translated EA destination.
	 * Detach that one host page; the overlapping body will be intentionally
	 * replaced by the PA alias.  The temporary mapping avoids same-source/dest
	 * FIXED|OVERWRITE. */
	memory_object_size_t private_size = page;
	mem_entry_name_port_t private_entry = MACH_PORT_NULL;
	kr = mach_make_memory_entry_64(mach_task_self(), &private_size, 0,
	        MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
	        &private_entry, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS) return 3;
	mach_vm_address_t saved = 0;
	kr = mach_vm_map(mach_task_self(), &saved, page, 0, VM_FLAGS_ANYWHERE,
	        private_entry, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE,
	        VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) return 3;
	memcpy((void *)saved, (void *)(emu + logical_collision), page);
	mach_vm_address_t dst = emu + logical_collision;
	kr = mach_vm_map(mach_task_self(), &dst, page, 0,
	        VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, private_entry, 0, FALSE,
	        VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) return 4;

	/* A physical write must no longer overwrite the same-numbered logical cell. */
	wr(phys + logical_collision, 0x50485932);
	if (rd(emu + logical_collision) != 0x4c4f4749 ||
	    rd(phys + logical_collision) != 0x50485932) return 5;

	/* Install the translated EA view from the persistent PHYS view.  Guest ranges
	 * overlap, host ranges do not: source=phys+PA, destination=emu+EA. */
	dst = emu + ea;
	kr = mach_vm_remap(mach_task_self(), &dst, span, 0,
	                   VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
	                   mach_task_self(), phys + pa, FALSE, &cur, &max,
	                   VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) return 6;
	if (rd(emu + ea) != 0x50485953 || rd(phys + pa) != 0x50485953) return 7;
	if (rd(phys + ea) != 0x45414f4c) return 12;
	wr(emu + ea + 4, 0x414c4941);    // "ALIA"
	if (rd(phys + pa + 4) != 0x414c4941) return 8;
	if (rd(emu + logical_collision) != 0x4c4f4749) return 9;

	/* Roll back before any modeled guest execution: restore the original shared
	 * same-offset mirror transactionally from persistent PHYS backing. */
	dst = emu + ea;
	kr = mach_vm_remap(mach_task_self(), &dst, span, 0,
	                   VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
	                   mach_task_self(), phys + ea, FALSE, &cur, &max,
	                   VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) return 10;
	dst = emu + logical_collision;
	kr = mach_vm_remap(mach_task_self(), &dst, page, 0,
	                   VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
	                   mach_task_self(), phys + logical_collision, FALSE, &cur, &max,
	                   VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) return 13;
	wr(phys + pa, 0x524f4c4c);       // "ROLL"
	if (rd(emu + pa) != 0x524f4c4c) return 11;

	mach_vm_deallocate(mach_task_self(), saved, page);
	mach_port_deallocate(mach_task_self(), private_entry);
	mach_vm_deallocate(mach_task_self(), emu, 0x400000);
	mach_vm_deallocate(mach_task_self(), phys, 0x400000);
	puts("test_vm_shadow_map_spike: PASS");
	return 0;
}
#else
int main() {
	if (int rc = test_route_predicate()) return rc;
	puts("test_vm_shadow_map_spike: SKIP (requires macOS arm64)"); return 0;
}
#endif
