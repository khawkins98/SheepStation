// Offline unit test for the guest_ptr_ok/guest_range_ok bounds predicates (#1157).
// No emulator, no cpu_emulation.h -- pure logic against passed-in RAMBase/RAMSize.
// Build+run: make -C SheepShaver guest-ptr-bounds-test
#include "guest_ptr_bounds.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char *what) {
	if (!ok) { printf("FAIL: %s\n", what); failures++; }
}

int main()
{
	// Default OldWorld-style geometry: RAMBase=0x10000000, RAMSize=0x08000000.
	const uint32_t kRB = 0x10000000u, kRS = 0x08000000u;

	// The bug this fixes: an address in the gap below RAMBase (but >= the old literal 0x100
	// floor) must NOT pass -- it is not mapped Mac RAM.
	check(!guest_ptr_ok(0x00080000u, kRB, kRS), "gap below RAMBase must be rejected (ptr)");
	check(!guest_range_ok(0x00080000u, kRB, kRS), "gap below RAMBase must be rejected (range)");
	check(!guest_ptr_ok(kRB - 2, kRB, kRS), "address just below RAMBase must be rejected");

	// Just-in-range and just-out-of-range at both ends.
	check(guest_ptr_ok(kRB, kRB, kRS), "RAMBase itself is a valid pointer");
	check(guest_ptr_ok(kRB + kRS - 2, kRB, kRS), "last even word before RAMEnd is valid");
	check(!guest_ptr_ok(kRB + kRS, kRB, kRS), "RAMBase+RAMSize itself is out of range");
	check(guest_range_ok(kRB + kRS - 1, kRB, kRS), "last byte before RAMEnd is a valid range end (odd ok)");
	check(!guest_range_ok(kRB + kRS, kRB, kRS), "RAMBase+RAMSize is out of range (range)");

	// Alignment: guest_ptr_ok requires even; guest_range_ok does not.
	check(!guest_ptr_ok(kRB + 1, kRB, kRS), "odd address is never a valid pointer");
	check(guest_range_ok(kRB + 1, kRB, kRS), "odd address is a valid range end");

	// Near-zero / nil must always be rejected, including under the phys-0 rebase where
	// RAMBase can be 0 -- this is the case the fix must not accidentally break.
	check(!guest_ptr_ok(0, 0, kRS), "address 0 must be rejected even when RAMBase=0");
	check(!guest_ptr_ok(0x50, 0, kRS), "low-memory globals must be rejected when RAMBase=0");
	check(!guest_range_ok(0, 0, kRS), "address 0 must be rejected (range) even when RAMBase=0");

	// Under RAMBase=0, ordinary in-RAM addresses at/above the 0x100 floor must still work.
	check(guest_ptr_ok(0x100, 0, kRS), "0x100 is valid when RAMBase=0");
	check(guest_ptr_ok(kRS - 2, 0, kRS), "last even word before RAMEnd is valid when RAMBase=0");
	check(!guest_ptr_ok(kRS, 0, kRS), "RAMEnd itself is out of range when RAMBase=0");

	// 4 GiB boundary: ram_base + ram_size == 0x100000000ULL must not wrap to 0.
	const uint32_t kHighBase = 0x80000000u, kHighSize = 0x80000000u;
	check(guest_ptr_ok(kHighBase, kHighBase, kHighSize), "4 GiB boundary base is valid");
	check(guest_ptr_ok(0xfffffffeu, kHighBase, kHighSize), "4 GiB boundary last even addr is valid");
	check(guest_range_ok(0xffffffffu, kHighBase, kHighSize), "4 GiB boundary last byte is valid");
	check(!guest_ptr_ok(0x7ffffffeu, kHighBase, kHighSize), "below 4 GiB ram_base is rejected");

	// Paged VM-on: reject unmapped < RAMSize, accept mapped >= RAMSize, keep 0x100 floor and even alignment.
	check(!guest_ptr_ok_vm(0x10000u, 0, kRS, true, false), "VM-on rejects unmapped < RAMSize (ptr)");
	check(!guest_range_ok_vm(0x10000u, 0, kRS, true, false), "VM-on rejects unmapped < RAMSize (range)");
	check(guest_ptr_ok_vm(kRS + 0x1000u, 0, kRS, true, true), "VM-on accepts mapped >= RAMSize (ptr)");
	check(guest_range_ok_vm(kRS + 0x1001u, 0, kRS, true, true), "VM-on accepts odd mapped >= RAMSize (range)");
	check(!guest_ptr_ok_vm(kRS + 0x1001u, 0, kRS, true, true), "VM-on enforces even alignment (ptr)");
	check(!guest_ptr_ok_vm(0x00feu, 0, kRS, true, true), "VM-on enforces 0x100 floor even when mapped (ptr)");
	check(!guest_range_ok_vm(0x00ffu, 0, kRS, true, true), "VM-on enforces 0x100 floor even when mapped (range)");
	check(guest_ptr_ok_vm(0x0100u, 0, kRS, true, true), "VM-on accepts 0x100 when mapped");
	check(!guest_ptr_ok_vm(kRS + 0x1000u, 0, kRS, false, true), "VM-off ignores logical_mapped above RAMSize");
	check(guest_ptr_ok_vm(0x10000u, 0, kRS, false, false), "VM-off uses physical RAM bounds");

	if (failures == 0) printf("guest_ptr_bounds: ALL OK\n");
	return failures ? 1 : 0;
}
