#include "vm_instruction_realm.h"
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line=%d\n", __LINE__); return 1; } } while (0)

int main()
{
	VmInstructionRealmRequest r = {
		0x50000000u, 4u, 0x50000000u, 0x00400000u, false, true,
		false, false, 0x10000000u, 0x10000000u
	};
	VmInstructionRealmReceipt q = VmInstructionRealmClassify(r);
	CHECK(q.kind == VM_INSTRUCTION_SEALED_ROM_DIRECT && q.endpoint == 0 && q.family == 28);
	r.ea = 0x503ffffcu;
	q = VmInstructionRealmClassify(r);
	CHECK(q.kind == VM_INSTRUCTION_SEALED_ROM_DIRECT && q.endpoint == 0x003ffffcu);
	r.ea = 0x50400000u;
	CHECK(VmInstructionRealmClassify(r).kind == VM_INSTRUCTION_CANONICAL);
	r.ea = 0x4ffffffcu;
	CHECK(VmInstructionRealmClassify(r).kind == VM_INSTRUCTION_CANONICAL);
	r.ea = 0x50000000u; r.sealed_v0227 = true;
	CHECK(VmInstructionRealmClassify(r).kind == VM_INSTRUCTION_FATAL);
	r.sealed_v0228 = false;
	CHECK(VmInstructionRealmClassify(r).kind == VM_INSTRUCTION_SEALED_ROM_DIRECT);
	r.sealed_v0227 = false;
	CHECK(VmInstructionRealmClassify(r).kind == VM_INSTRUCTION_CANONICAL);
	r.sealed_v0227 = true;
	r.rom_size = 0; CHECK(VmInstructionRealmClassify(r).kind == VM_INSTRUCTION_FATAL);
	r.width = 2; CHECK(VmInstructionRealmClassify(r).kind == VM_INSTRUCTION_FATAL);
	r = {0x10058328u, 4u, 0x50000000u, 0x00400000u, false, true,
	     true, true, 0x10000000u, 0x10000000u};
	CHECK(VmInstructionRealmClassify(r).kind == VM_INSTRUCTION_MAIN_RAM_MISS_DIRECT);
	r.stable_translation_miss = false;
	CHECK(VmInstructionRealmClassify(r).kind == VM_INSTRUCTION_CANONICAL);
	/* #1366 -- the declared emulator-owned window.
	 *
	 * Undeclared (every case above) the classifier keeps the pre-#1366 extent,
	 * so 0x50400000 and 0x5058ffc8 are CANONICAL and take an architectural ISI
	 * under VM-on. Declared, both resolve directly against host bytes and the
	 * receipt carries the bound the caller must read with. */
	VmInstructionRealmRequest d = {
		0x5058ffc8u, 4u, 0x50000000u, 0x00400000u, false, true,
		false, false, 0x10000000u, 0x10000000u,
		0x00500000u, 0x50510000u, 0x00080000u
	};
	VmInstructionRealmReceipt e = VmInstructionRealmClassify(d);
	CHECK(e.kind == VM_INSTRUCTION_SEALED_ROM_DIRECT);
	CHECK(e.endpoint == 0x0058ffc8u && e.endpoint_limit == 0x00590000u);
	/* ROM file, ROM patch/mirror space and thunk region are all sealed, and
	 * each carries the limit of ITS OWN sub-range -- never rom_size. */
	d.ea = 0x50000000u;
	e = VmInstructionRealmClassify(d);
	CHECK(e.kind == VM_INSTRUCTION_SEALED_ROM_DIRECT &&
	      e.endpoint == 0 && e.endpoint_limit == 0x00500000u);
	d.ea = 0x504ffffcu;
	e = VmInstructionRealmClassify(d);
	CHECK(e.kind == VM_INSTRUCTION_SEALED_ROM_DIRECT &&
	      e.endpoint == 0x004ffffcu && e.endpoint_limit == 0x00500000u);
	/* The signal stack between the two declarations is NOT sealed. */
	d.ea = 0x50508000u;
	CHECK(VmInstructionRealmClassify(d).kind == VM_INSTRUCTION_CANONICAL);
	/* Neither is the word above the top of the thunk region. */
	d.ea = 0x50590000u;
	CHECK(VmInstructionRealmClassify(d).kind == VM_INSTRUCTION_CANONICAL);
	/* A thunk region overlapping the ROM area is ill-formed and declares
	 * nothing; the ROM area itself still seals. */
	d.host_thunk_base = 0x504f0000u;
	d.ea = 0x50560000u;
	CHECK(VmInstructionRealmClassify(d).kind == VM_INSTRUCTION_CANONICAL);
	d.ea = 0x504f0000u;
	CHECK(VmInstructionRealmClassify(d).kind == VM_INSTRUCTION_SEALED_ROM_DIRECT);
	d.host_thunk_base = 0x50510000u;
	/* A thunk region that wraps 32 bits declares nothing. */
	d.host_thunk_base = 0xfffff000u; d.host_thunk_size = 0x00002000u;
	d.ea = 0xfffff004u;
	CHECK(VmInstructionRealmClassify(d).kind == VM_INSTRUCTION_CANONICAL);
	d.host_thunk_base = 0x50510000u; d.host_thunk_size = 0x00080000u;
	/* A declared ROM area smaller than the ROM file would SHRINK the seal, so
	 * it is refused outright rather than silently ignored. */
	d.rom_area_size = 0x00100000u;
	d.ea = 0x50000000u;
	CHECK(VmInstructionRealmClassify(d).kind == VM_INSTRUCTION_FATAL);
	d.rom_area_size = 0x00500000u;
	/* Declaring the window does not widen the RAM-miss realm. */
	d.ea = 0x10058328u; d.shadow_active = true; d.stable_translation_miss = true;
	CHECK(VmInstructionRealmClassify(d).kind == VM_INSTRUCTION_MAIN_RAM_MISS_DIRECT);

	puts("vm-instruction-realm: PASS");
	return 0;
}
