#include "vm_data_realm.h"
#include <assert.h>
#include <stdio.h>
static unsigned checks;
#define CHECK(x) do { assert(x); ++checks; } while (0)
static VmDataRealmRequest base()
{
	VmDataRealmRequest r = {};
	r.ea=0x30000000; r.width=4; r.instruction_pc=0x50000000; r.msr=0x10;
	r.access=VM_DATA_READ; r.mmio=MMIO_SPAN_ABSENT;
	r.logical_ready=true;
	r.arena_mmu32_available=true;
	r.ram_base=0x10000000; r.ram_size=0x10000000;
	r.rom_base=0x50000000; r.rom_size=0x00400000;
	r.dr0_backing_valid=true; r.dr1_bat_identity_span=true;
	return r;
}
static void verified_packed_geometry(VmDataRealmRequest &r)
{
	r.ram_base=0u;
	r.ram_size=0x10000000u;
}
int main()
{
	/* #1603 arena_fault_past_ram, narrowed to the guest VM extension.
	 * base(): RAM [0x10000000,0x20000000), ROM at 0x50000000; extension end
	 * 0x20900000 (the #1603 arm's shape: 9 MiB of logical pages above RAM).
	 * Gate OFF is the control: the same past-RAM operand stays EMU_DIRECT (the bug). */
	{
		VmDataRealmRequest p=base(); p.instruction_pc=0x6806e3f8u; p.arena_context=true;
		p.ea=0x20000080u; p.width=1; p.dr1_bat_identity_span=false;
		p.vm_extension_end=0x20900000u;
		CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);            /* gate off */
		p.arena_fault_past_ram=true;
		CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW);        /* the fix */
		p.ea=0x20000000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW); /* first byte past RAM */
		p.ea=0x208fffffu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW); /* last extension byte */
		p.ea=0x20900000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);     /* first byte past extension */
		p.ea=0x208fffffu; p.width=2; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* straddles extension end */
		p.ea=0x1fffffffu; p.width=2; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* straddles RAM end */
		p.ea=0x1ffffffcu; p.width=4; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* in RAM */
		/* Any EA above the bound stays EMU_DIRECT.  ⚠ #1653 NARROWS WHAT THIS PROVES: it is
		 * a statement about the bound, NOT about 0x3f8c2000 in particular.  The earlier
		 * version of this case pinned "0x3f8c2000 must be EMU_DIRECT" as an invariant under
		 * `(advisor review 1)`, as though [0x3f8c2000,0x3fef9000) were a bounded object with
		 * a rightful flat owner.  It is not: 0x3fef9000 is the TOP OF LOGICAL SPACE
		 * (VMGlobals+0x17c = 0x3fef9 pages on the measured arm) and 0x3f8c2 is merely where
		 * that one run's CFM containers happened to begin.  With the #1653 bound those EAs
		 * are INSIDE the extension; see the bound=logical block below. */
		p.ea=0x3f8c2000u; p.width=4; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);
		p.ea=0x3fef8ffcu; p.width=4; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);
		p.ea=0x4fffffffu; p.width=1; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* below ROM, past ext */
		p.ea=0x20000080u; p.width=1;
		p.msr=0; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);  /* DR=0 */
		p.msr=0x10; p.dr1_bat_identity_span=true;
		CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);            /* BAT-covered */
		p.dr1_bat_identity_span=false;
		/* Extension end unavailable or implausible: fail closed, nothing rerouted. */
		p.vm_extension_end=0; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);
		p.vm_extension_end=0x20000000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* == RAM end */
		p.vm_extension_end=0x50000001u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* past ROM base */
		p.vm_extension_end=0x20900000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW);
		/* #1621 T14 floor: [floor, RAM end) joins the reroute; RAM below the floor,
		 * a floor-straddling span, and an out-of-range floor keep #1609's shape. */
		p.ea=0x1fc00000u; p.width=4; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* floor 0 = RAM end */
		p.past_ram_floor=0x1fc00000u;
		CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW);        /* first floor byte */
		p.ea=0x1fffbd40u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW); /* the ring slot */
		p.ea=0x1ffffffeu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW); /* straddles RAM end, ext ok */
		p.ea=0x1fbffffeu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);     /* straddles floor */
		p.ea=0x1fbffffcu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);     /* below floor */
		p.ea=0x20000080u; p.width=1; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW); /* ext unchanged */
		p.ea=0x3f8c2000u; p.width=4; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);     /* above this bound (see the #1653 block) */
		p.vm_extension_end=0; p.ea=0x1fc00010u;
		CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW);        /* band without extension */
		p.ea=0x1ffffffeu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);     /* straddle, no ext */
		p.ea=0x20000080u; p.width=1; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* no ext: no past-RAM */
		p.vm_extension_end=0x20900000u; p.ea=0x1fc00010u; p.width=4;
		p.past_ram_floor=0x0fc00000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* floor below ram_base: ignored */
		p.past_ram_floor=0x20000000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* floor == RAM end */
		p.past_ram_floor=0x1fc00000u; p.msr=0; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* DR=0 */
		p.msr=0x10; p.dr1_bat_identity_span=true; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* BAT */
		p.dr1_bat_identity_span=false; p.arena_fault_past_ram=false;
		CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);            /* gate off: floor inert */
		p.arena_fault_past_ram=true; p.past_ram_floor=0; p.ea=0x20000080u; p.width=1;
	}
	/* #1653: the bound is the guest's LOGICAL page count, not its CONFIGURED page count.
	 * Shape = the measured VM-on arm, so the numbers here are the ones in the dump
	 * (/Users/Shared/macemu/dumps/i1653-dumpfix-20260917/T3-ram-at-exit.bin.gz, VERIFIED):
	 * RAMBase 0, RAMSize 0x10000000, ROM 0x50000000; VMGlobals+0x00 = 0x10900 pages
	 * (configured / backing store -> 0x10900000, the PRE-#1653 bound) and
	 * VMGlobals+0x17c = 0x3fef9 pages (top of logical space -> 0x3fef9000, the new bound,
	 * cross-checked against KDP+0x6a8 VMLogicalPages = 0x3ff00).
	 * WHAT THIS BLOCK DOES NOT ESTABLISH: that anything in the widened range is mapped, or
	 * that widening fixes the #1653 fault.  It fixes the RANGE ARITHMETIC only. */
	{
		VmDataRealmRequest p=base(); p.instruction_pc=0x6806e3f8u; p.arena_context=true;
		p.ram_base=0; p.ram_size=0x10000000u; p.rom_base=0x50000000u;
		p.dr1_bat_identity_span=false; p.arena_fault_past_ram=true;
		p.vm_extension_end=0x3fef9000u; p.width=1;
		p.ea=0x3f8c2b30u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW); /* the #1653 fault EA */
		p.ea=0x10900000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW); /* first byte the OLD bound missed */
		p.ea=0x10000000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW); /* first byte past RAM end */
		p.ea=0x3fef8fffu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW); /* last byte of logical space */
		p.ea=0x3fef9000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);     /* first byte past it */
		p.ea=0x4fffffffu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);     /* below ROM, past logical end */
		p.ea=0x0fffffffu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);     /* last RAM byte: unchanged */
		p.ea=0x3fef8fffu; p.width=2; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* straddles logical end */
		p.ea=0x0fffffffu; p.width=2; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);     /* straddles RAM end: still refused */
		p.ea=0x0ffffffcu; p.width=4; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);    /* wholly in RAM */
		p.ea=0x3f8c2b30u; p.width=1;
		p.msr=0; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);             /* DR=0 */
		p.msr=0x10; p.dr1_bat_identity_span=true;
		CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);                       /* BAT-covered */
		p.dr1_bat_identity_span=false;
		/* The bound still fails closed on an implausible end, and the old bound still
		 * classifies the same way it did (a C arm is unchanged). */
		p.vm_extension_end=0; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);
		p.vm_extension_end=0x50000001u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);
		p.vm_extension_end=0x10900000u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT); /* old bound: the bug */
		p.ea=0x108fffffu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW);           /* old bound still works */
		/* The #1621 bank0 floor composes with the wider bound: the band below RAM end and
		 * the logical space above it are one contiguous rerouted range. */
		p.vm_extension_end=0x3fef9000u; p.past_ram_floor=0x0fc00000u;
		p.ea=0x0fc00200u; CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW);
		p.ea=0x0fbfffffu; CHECK(VmDataRealmClassify(p).kind==VM_DATA_EMU_DIRECT);  /* below the floor */
	}
	{
		VmDataRealmRequest p=base(); p.instruction_pc=0x6806e3f8u;
		p.dr1_bat_identity_span=false; p.arena_fault_past_ram=true;
		p.vm_extension_end=0x20900000u; p.ea=0x20000080u; p.width=1;
		p.arena_context=false; p.instruction_pc=0x00f15ed8u;
		CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW);        /* non-arena: unchanged route */
		p.arena_fault_past_ram=false;
		CHECK(VmDataRealmClassify(p).kind==VM_DATA_CANONICAL_SLOW);        /* ...and gate-independent */
	}
	VmDataRealmRequest r=base();
	r.mmio=MMIO_SPAN_RESOLVED; CHECK(VmDataRealmClassify(r).kind==VM_DATA_MMIO_SLOW);
	/* Device ownership wins for an arena PC too. */
	r.instruction_pc=0x68065f28u; r.ea=0xf3050320u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_MMIO_SLOW);
	r.atomic=true; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r=base(); r.mmio=MMIO_SPAN_INVALID; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r=base(); r.instruction_pc=0x6806a9bc; r.arena_context=true; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.dr1_bat_identity_span=true; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.msr=0; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r=base(); r.instruction_pc=0x6806a9bc; r.arena_context=true; r.ea=0x2b6; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.arena_mmu32_available=false; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.msr=0; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r=base(); r.instruction_pc=0x6806a9bc; r.arena_context=true; r.ea=0x68fff778; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r=base(); r.instruction_pc=0x6806a9bc; r.arena_context=true; r.ea=0x68ff4f80;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.arena_mmu32_available=false; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.arena_mmu32_available=true;
	r.msr=0; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0x68ff4fffu; r.width=2; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r=base(); r.ea=0x68ff4f80;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* #2041: the IRP alias's 16 KiB-host collateral.  A non-arena operand wholly
	 * inside it (table[0]'s word 0x68ff6080, run at ROM 0x50429d00) is served from
	 * NATMEM, the view host C++ and the legacy JIT share; the arena keeps EMU; the
	 * requested IRP page, straddles, and an unpublished record keep the forge rule. */
	{
		const NsVmAliasCollateral c = {0x68ff4000u, 0x68ff8000u, 0x68ff4000u, 0x68ff5000u};
		VmDataRealmRequest q = base(); q.instruction_pc = 0x50429d00u; q.ea = 0x68ff6080u;
		CHECK(VmDataRealmClassify(q).kind == VM_DATA_EMU_DIRECT);          /* unpublished */
		q.irp_collateral = c;
		CHECK(VmDataRealmClassify(q).kind == VM_DATA_NATMEM_DIRECT);
		q.msr = 0; CHECK(VmDataRealmClassify(q).kind == VM_DATA_NATMEM_DIRECT);  /* DR=0 too */
		q.access = VM_DATA_WRITE; CHECK(VmDataRealmClassify(q).kind == VM_DATA_NATMEM_DIRECT);
		q.ea = 0x68ff4f28u; CHECK(VmDataRealmClassify(q).kind == VM_DATA_EMU_DIRECT);   /* the IRP itself */
		q.ea = 0x68ff4ffeu; CHECK(VmDataRealmClassify(q).kind == VM_DATA_EMU_DIRECT);   /* straddle */
		q.ea = 0x68ff8000u; CHECK(VmDataRealmClassify(q).kind == VM_DATA_EMU_DIRECT);   /* next granule */
		q.mmio = MMIO_SPAN_RESOLVED; q.ea = 0x68ff6080u;
		CHECK(VmDataRealmClassify(q).kind == VM_DATA_MMIO_SLOW);                     /* device wins */
		q = base(); q.irp_collateral = c; q.instruction_pc = 0x6806a9bcu; q.arena_context = true;
		q.ea = 0x68ff6080u; CHECK(VmDataRealmClassify(q).kind == VM_DATA_EMU_DIRECT);  /* arena: unchanged */
	}
	r=base(); r.instruction_pc=0x6806e9d8; r.arena_context=true; r.ea=0x5000002a; r.width=2; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.access=VM_DATA_WRITE; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r=base(); r.instruction_pc=0x6806e9d8; r.arena_context=true; r.ea=0xfffffffc; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0xfffffffe; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r=base(); r.instruction_pc=0x68061a94; r.arena_context=true; r.ea=0x6403c4b6; r.width=1; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.access=VM_DATA_WRITE; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r=base(); verified_packed_geometry(r); r.instruction_pc=0x68061000; r.arena_context=true; r.ea=0x00efffffu; r.width=1; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.width=2; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.ea=NS_VM_PACKED_AMBIGUITY_HI-1u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	/* Diagnostic overlap treatments cannot override a mixed-owner span. */
	r.arena_overlap_treatment=VM_ARENA_OVERLAP_LOGICAL; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.arena_overlap_treatment=VM_ARENA_OVERLAP_PHYSICAL; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.arena_overlap_treatment=VM_ARENA_OVERLAP_CANONICAL;
	r.ea=0x00f00000u; r.width=1; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* The packed decision precedes ordinary BAT identity fallback.  This is the
	 * provenance the #1685 runtime receipt must use; excluding this access would
	 * make a real packed-band decision look unobserved. */
	CHECK(VmDataRealmClassify(r).packed_policy_consulted);
	r.arena_mmu32_enabled=true; CHECK(VmDataRealmClassify(r).kind==VM_DATA_LOGICAL_DIRECT);
	r.ea=0x0fbfffffu; CHECK(VmDataRealmClassify(r).kind==VM_DATA_LOGICAL_DIRECT);
	r.msr=0; CHECK(VmDataRealmClassify(r).kind==VM_DATA_LOGICAL_DIRECT);
	r.arena_mmu32_enabled=false; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.arena_mmu32_enabled=true; r.logical_ready=false; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.logical_ready=true;
	r.arena_mmu32_available=false; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.arena_mmu32_available=true;
	r.ea=0x0fc00000u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* The packed interval is an observed base-0/256 MiB layout, not a formula
	 * for other machines.  Unsupported geometry falls through to ordinary arena
	 * routing: level 2 still walks, but level 3 grants no extra special case. */
	CHECK(NsVmPackedAmbiguityOverlaps(0u, 0x10000000u,
	                                  NS_VM_PACKED_AMBIGUITY_LO, 1u));
	CHECK(!NsVmPackedAmbiguityOverlaps(0u, 0x08000000u,
	                                   NS_VM_PACKED_AMBIGUITY_LO, 1u));
	CHECK(!NsVmPackedAmbiguityOverlaps(0x01000000u, 0x10000000u,
	                                   NS_VM_PACKED_AMBIGUITY_LO, 1u));
	CHECK(!NsVmPackedAmbiguityOverlaps(0u, 0x10000000u,
	                                   NS_VM_PACKED_AMBIGUITY_LO, 0u));
	r=base(); r.instruction_pc=0x68061000u; r.arena_context=true;
	r.ea=NS_VM_PACKED_AMBIGUITY_LO; r.width=1u;
	r.dr1_bat_identity_span=false; r.arena_mmu32_enabled=true;
	r.ram_base=0u; r.ram_size=0x08000000u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	VmDataRealmResult provenance=VmDataRealmClassify(r);
	CHECK(provenance.packed_policy_consulted && !provenance.packed_policy_applies);
	r.ea=NS_VM_PACKED_AMBIGUITY_LO-1u; r.width=2u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=NS_VM_PACKED_AMBIGUITY_HI-1u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=NS_VM_PACKED_AMBIGUITY_LO; r.width=1u;
	r.arena_walk_htab=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.ea=NS_VM_PACKED_AMBIGUITY_LO-1u; r.width=2u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.ea=NS_VM_PACKED_AMBIGUITY_HI-1u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.ea=NS_VM_PACKED_AMBIGUITY_LO; r.width=1u;
	r.arena_walk_htab_packed=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	verified_packed_geometry(r);
	provenance=VmDataRealmClassify(r);
	CHECK(provenance.packed_policy_consulted && provenance.packed_policy_applies);
	r=base(); r.instruction_pc=0x68061000u; r.arena_context=true; r.ea=0x2b6u;
	provenance=VmDataRealmClassify(r);
	CHECK(!provenance.packed_policy_consulted);
	r.ram_base=0x01000000u; r.ram_size=0x10000000u;
	r.arena_walk_htab=false; r.arena_walk_htab_packed=false;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r=base(); r.ea=0x68fff778; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* Exact V1 boot fatal: a non-arena NK helper consumes the forge ECB with
	 * DR=0, but that semantic aperture still precedes ordinary physical RAM. */
	r=base(); r.instruction_pc=0x00f143dcu; r.ea=0x68fff45cu; r.width=4;
	r.msr=0; r.atomic=false; r.mmio=MMIO_SPAN_ABSENT;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* Full-span boundaries are authority: neighbors and straddles cannot inherit
	 * the semantic realm merely by touching it. */
	r.dr0_backing_valid=false; r.ea=0x68feffffu; r.width=1;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.ea=0x68ffffffu; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0x68ffffffu; r.width=2; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.ea=0x69000000u; r.width=1; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.ea=0x00002fffu; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.width=2; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.ea=0x00003000u; r.width=1; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r=base(); r.ea=0x2b6; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r=base(); r.shadow_active=true; r.shadow={0x10358000,0x1035c000,0x100000,0x1045c000}; r.ea=0x10358000;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* A 4 KiB-aligned selector mapping on a 16 KiB host cannot use EMU aliases.
	 * Its body and boundary straddles take the canonical PTE route; only a fully
	 * contained physical-only tail operand uses the private retained bytes. */
	r=base(); r.shadow_active=true;
	r.shadow={0x00381000u,0x00385000u,0x00100000u,0x00485000u,
	          NS_VM_SHADOW_ACTIVE_SUBPAGE,0u,0x123400000000ULL};
	r.ea=0x00381000u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.instruction_pc=0x6806a9bcu; r.arena_context=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0x00481000u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.width=32u; r.atomic=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT); /* dcbz/vector arena tail */
	r.width=4u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT); /* lwarx/stwcx arena tail */
	r.atomic=false;
	r.ea=0x00480fffu; r.width=2u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0x00480ff0u; r.width=32u; r.atomic=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT); /* vector/dcbz boundary */
	r.atomic=false;
	r.ea=0x00484fffu; r.width=2u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0x00485000u; r.width=1u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* The subpage planner owns only intersecting transactions. It must not mask
	 * the pre-existing packed-bank MMU32 policy elsewhere in the arena. */
	verified_packed_geometry(r); r.ea=0x00f00000u; r.arena_mmu32_enabled=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_LOGICAL_DIRECT);
	/* The detached tail is arena-owned. Ordinary PPC must consult the guest PTE
	 * path for mapped, missing and protected outcomes; it never reads the copy. */
	r.instruction_pc=0x50000000u; r.arena_context=false; r.ea=0x00481000u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.dr1_bat_identity_span=false;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.access=VM_DATA_WRITE;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r=base(); r.msr=0; r.ea=0x10001000; CHECK(VmDataRealmClassify(r).kind==VM_DATA_NATMEM_DIRECT);
	r.dr0_backing_valid=false; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r=base(); r.ea=0x1006c62a; CHECK(VmDataRealmClassify(r).kind==VM_DATA_NATMEM_DIRECT);
	r.dr1_bat_identity_span=false; CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r=base(); r.ea=0x5000bbb8; CHECK(VmDataRealmClassify(r).kind==VM_DATA_NATMEM_DIRECT);
	r.access=VM_DATA_WRITE; CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r=base(); r.ea=0x0fffffffu; r.width=2; CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r=base(); r.ea=0xffffffffu; r.width=4; CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	/* V1R regression: preserve the exact fatal report's real caller tuple,
	 * including the two classifier inputs that could legitimately make it fail. */
	r=base(); r.instruction_pc=0x00f143dcu; r.ea=0x68fff45cu; r.width=4u;
	r.atomic=false; r.mmio=MMIO_SPAN_ABSENT;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.mmio=MMIO_SPAN_INVALID;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	r.mmio=MMIO_SPAN_RESOLVED; r.atomic=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_FATAL);
	/* #1151: the OTHER publication shape.  When the guest picks a 16 KiB-aligned
	 * EA the publisher takes the HOST_ALIAS branch, which installs the physical
	 * backing inside the NATMEM_EMU view itself -- so every arena operand stays
	 * EMU_DIRECT, in the union and outside it alike, and no byte planner is
	 * involved.  This shape had ZERO coverage here, which is how the
	 * interpreter's inline pointer resolver came to disagree with this
	 * classifier and abort() on exactly the arena PC asserted at the top of this
	 * file.  Geometry is the live one from the aborting boot
	 * (ea=00370000 pa=00374000 union_end=00474000, tail_host_base=0). */
	const NsVmShadowActiveGeometry host_alias = {0x00370000u,0x00374000u,0x00100000u,
	                                      0x00474000u,
	                                      NS_VM_SHADOW_ACTIVE_HOST_ALIAS,0u,0ULL};
	r=base(); r.shadow_active=true; r.shadow=host_alias;
	r.arena_context=true; r.instruction_pc=0x6806a9bcu;
	/* The exact operand that aborted: below the published window entirely. */
	r.ea=0x0008987au; r.width=1u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* First and last byte of the logical body. */
	r.width=4u; r.ea=0x00370000u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0x0046fffcu; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* The physical-only fringe, and the first byte past the union. */
	r.ea=0x00470000u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0x00474000u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* Straddling the body/fringe boundary, and with DR clear. */
	r.ea=0x0046ffffu; r.width=2u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.msr=0u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* A wide atomic/vector arena access too: HOST_ALIAS has no split to straddle. */
	r.msr=0x10u; r.ea=0x0046fff0u; r.width=32u; r.atomic=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* The arena verdict is not a blanket EMU verdict: ordinary PPC touching the
	 * same window under the same HOST_ALIAS shadow keeps its own EMU route,
	 * while ordinary PPC well outside it does not become arena-owned. */
	r=base(); r.shadow_active=true; r.shadow=host_alias;
	r.ea=0x00370000u; r.width=4u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* ...while the same EA outside the window keeps ordinary PPC's BAT-identity
	 * route -- it does not become arena-owned just because a shadow is live. */
	r.ea=0x0008987au;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_NATMEM_DIRECT);
	/* And an inactive shadow with the same numbers grants nothing. */
	r=base(); r.shadow=host_alias; r.arena_context=true;
	r.instruction_pc=0x6806a9bcu; r.ea=0x00370000u; r.width=4u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* #1151 spike (NS_M18_HTAB_FAULT=2): arena_walk_htab sends an arena DR=1
	 * operand outside every emulator aperture to the canonical HTAB walk, and
	 * nothing else: DR=0, an identity-DBAT span, the EMU low-mem page and the
	 * forge aperture keep their EMU verdicts. Default-false is byte-identical. */
	r=base(); verified_packed_geometry(r); r.instruction_pc=0x6806a9bcu; r.arena_context=true;
	r.ea=0x000cccd8u; r.dr1_bat_identity_span=false;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.arena_walk_htab=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.dr1_bat_identity_span=true; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.dr1_bat_identity_span=false; r.msr=0u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.msr=0x10u; r.ea=0x2b6u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0x68fff778u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* The packed-ambiguity logical band keeps its own verdicts ahead of the walk. */
	r.ea=0x01000000u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.arena_mmu32_enabled=true; CHECK(VmDataRealmClassify(r).kind==VM_DATA_LOGICAL_DIRECT);
	/* #1151 level 3: arena_walk_htab_packed additionally routes the band through
	 * the architectural walk -- and only the band, and only with the level-2 flag
	 * also set, and only for a DR=1 span no identity DBAT covers. */
	r.arena_walk_htab_packed=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.arena_mmu32_enabled=false;      /* mmu32 mode is not a precondition now */
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.arena_walk_htab=false;          /* level 3 requires level 2 */
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.arena_walk_htab=true;
	r.dr1_bat_identity_span=true;     /* an identity DBAT still wins */
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.dr1_bat_identity_span=false; r.msr=0u;   /* DR=0 stays real-mode direct */
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.msr=0x10u;
	/* A band straddle that level 2 fails closed on is simply walked at level 3. */
	r.ea=0x00effffeu; r.width=4u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	/* Outside the band level 3 changes nothing: same verdict as level 2. */
	r.ea=0x000cccd8u; r.width=4u;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.ea=0x2b6u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.ea=0x68fff778u; CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	/* #1151 level 4 (subsumption test): the arena shadow-window short-circuits are
	 * dropped so the published window is answered by the walk instead of the alias.
	 * It requires level 3, and a non-arena PC is still unaffected. */
	r=base(); r.instruction_pc=0x6806a9bcu; r.arena_context=true;
	r.shadow_active=true; r.shadow=host_alias; r.ea=0x00370000u; r.width=4u;
	r.dr1_bat_identity_span=false;
	r.arena_walk_htab=true; r.arena_walk_htab_packed=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);   /* shadow still wins */
	r.arena_walk_htab_shadow=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_CANONICAL_SLOW);
	r.arena_walk_htab_packed=false;   /* level 4 requires level 3 */
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);
	r.arena_walk_htab_packed=true; r.dr1_bat_identity_span=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_EMU_DIRECT);   /* identity DBAT wins */
	/* And a non-arena PC is untouched by either arena flag. */
	r=base(); r.arena_walk_htab=true; r.arena_walk_htab_packed=true;
	r.ea=0x01000000u; r.width=4u; r.dr1_bat_identity_span=true;
	CHECK(VmDataRealmClassify(r).kind==VM_DATA_NATMEM_DIRECT);
	printf("test_vm_data_realm: PASS (%u checks)\n", checks); return 0;
}
