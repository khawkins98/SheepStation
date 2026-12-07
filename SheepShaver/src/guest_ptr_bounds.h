// Pure guest-pointer-bounds predicates for the guest_ptr_ok/guest_range_ok guards in
// ui_introspect.h. No emulator dependency (RAMBase/RAMSize are passed in, not read from
// cpu_emulation.h), so this header is standalone-testable -- see guest_ptr_bounds_test.cpp.
// Build/run: make -C SheepShaver guest-ptr-bounds-test
#ifndef GUEST_PTR_BOUNDS_H
#define GUEST_PTR_BOUNDS_H

#include <cstdint>

// Lower bound of mapped guest RAM for the checks below. Normally ram_base itself; under the
// #1151 phys-0 rebase ram_base can be 0, in which case 0 and the low-memory globals below it
// are still never a valid handle/pointer target, so the floor stays at 0x100 rather than
// collapsing to 0.
static inline uint32_t guest_min_valid_addr(uint32_t ram_base)
{
	return ram_base > 0x100u ? ram_base : 0x100u;
}

// Is `a` a guest pointer we can safely dereference? Valid Mac pointers/handles are even-aligned
// and live in mapped Mac RAM ([guest_min_valid_addr(ram_base), ram_base+ram_size)); a wild
// handle outside that range would SIGSEGV under DIRECT_ADDRESSING. This validates only the
// single byte AT `a` -- for a multi-byte read, pair this with
// guest_range_ok(a + extent, ram_base, ram_size) to prove the whole extent is in RAM;
// guest_ptr_ok/guest_range_ok do not own extent checking themselves.
static inline bool guest_ptr_ok(uint32_t a, uint32_t ram_base, uint32_t ram_size)
{
	// Wide 64-bit sum avoids 32-bit wrap when ram_base + ram_size == 0x100000000ULL.
	const uint64_t ram_end = (uint64_t)ram_base + (uint64_t)ram_size;
	return (a & 1u) == 0 && a >= guest_min_valid_addr(ram_base) && (uint64_t)a < ram_end;
}

// Is the guest BYTE at `a` inside mapped Mac RAM? Range-only (no even-alignment requirement):
// unlike guest_ptr_ok, this is for the END of an in-RAM extent (a title/item string's last byte),
// which legitimately lands on an ODD address. Those bytes are read via Mac2HostAddr, never deref'd
// as a pointer, so alignment is irrelevant -- and requiring it wrongly rejected odd extents.
static inline bool guest_range_ok(uint32_t a, uint32_t ram_base, uint32_t ram_size)
{
	const uint64_t ram_end = (uint64_t)ram_base + (uint64_t)ram_size;
	return a >= guest_min_valid_addr(ram_base) && (uint64_t)a < ram_end;
}

// Logical-address-aware bounds predicates for guest Virtual Memory (Coherent XLATE or Routed
// VM-on). Under paged VM, valid guest pointers can sit >= ram_base + ram_size while unmapped
// addresses < RAMSize must still be rejected; the caller supplies `paged_vm_active` and
// `logical_mapped` from the active MMU/page-list without mutating [HLE-GUEST-SPAN] refusal
// counters. Low-memory addresses below 0x100 remain invalid targets even when mapped.
static inline bool guest_range_ok_vm(uint32_t a, uint32_t ram_base, uint32_t ram_size,
                                     bool paged_vm_active, bool logical_mapped)
{
	if (!paged_vm_active)
		return guest_range_ok(a, ram_base, ram_size);
	return a >= 0x100u && logical_mapped;
}

static inline bool guest_ptr_ok_vm(uint32_t a, uint32_t ram_base, uint32_t ram_size,
                                   bool paged_vm_active, bool logical_mapped)
{
	return (a & 1u) == 0 && guest_range_ok_vm(a, ram_base, ram_size, paged_vm_active, logical_mapped);
}

#endif // GUEST_PTR_BOUNDS_H
