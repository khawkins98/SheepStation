// #2620 NS_PAST_RAM_UNASSIGNED: emulate a JIT guest data access to unbacked guest-physical space
// (past RAM, outside ROM and MMIO) as an unassigned bus access instead of a fatal host SIGSEGV.
// Pure classifier: every input is passed in, so it is standalone-testable
// (src/past_ram_unassigned_test.cpp, `make past-ram-unassigned-test`).
//
// WHY (technical): on the VM-off lane a JIT load/store addresses guest memory as
// NATMEM base + (uint32)EA with no guest translation step. A wild guest pointer
// (#2620: lbz from 0xdedce9db on a 256 MiB guest, 9.2.2 v02.28, VM off) reaches a host page
// nothing mapped, and sigsegv_handler had no owner for it: the MMIO bus claims only its hull
// (0xf2800000-0xf3080000 plus the display aperture), the ROM-write skip only the ROM area, and
// the legacy skips are paravirtual-only. So it fell through to the fatal dump and exit 70.
// WHY (plain): one stray guest pointer killed the whole emulator, where the real machine would
// have kept running.
//
// SEMANTICS (oracle, QEMU master fetched 2026-10-24): an access that decodes to no device is
// routed to the unassigned region, whose read returns 0 and whose write is dropped
// (system/memory.c unassigned_mem_read `return 0;`, unassigned_mem_write is empty). The
// failed-transaction hook QEMU installs for PowerPC raises a machine check only for the
// POWER8..POWER11 models; for every other excp_model, including the 74xx G4 of mac99, it is
// `default: /* TODO: Check behaviour for other CPUs, for now do nothing. */ return;`
// (target/ppc/tcg-excp_helper.c ppc_cpu_do_transaction_failed). mac99's 0x80000000+0x70000000
// unin-pci-hole is a bare container (hw/pci-host/uninorth.c), so 0xdedce9db is unassigned
// there. So: loads read 0 (zero-extended), stores are dropped, execution continues at the
// next host instruction. Zero is byte-order invariant, so the JIT's paired REV is harmless.
//
// Alternative not taken: delivering a guest DSI. With guest VM on, Mac OS would take a DSI for
// an unmapped logical address, but this lane models no guest translation (the same limit
// guest_fetch_fault.h states for ISI), and a precise mid-block JIT exception needs PPC state
// the fault context does not hold. Real UniNorth PCI master-abort data (often all-ones on PCI)
// is UNVERIFIED; QEMU's 0 is the quotable oracle.
//
// What this does NOT cover (keep it that way; do not widen it):
//  * Interpreter or other host C++ accesses: only the JIT's register-offset UXTW load/store
//    forms (A64DecodeMMIOAccess) are decoded, so the destination register is known.
//  * Any base other than the NATMEM base itself: NATMEM_EMU (0x4400...), logical shadows and
//    selector-56 realms stay fatal; the base register's live value must equal natmem_base and
//    base + (uint32)index must equal the fault address exactly.
//  * VM on (guest VM shadow active): there a logical EA may be mapped by the guest, so reading 0
//    would be silent wrong data. The caller refuses and the fault stays fatal.
//  * RAM and the ROM area: a fault there is a protected page with its own owner, never "past RAM".
//  * A page the host mapped but protected: the caller passes the host MMU's verdict and the
//    predicate claims only a page with no mapping at all.
#ifndef PAST_RAM_UNASSIGNED_H
#define PAST_RAM_UNASSIGNED_H

#include <cstdint>
#include "a64_mmio_decode.h"

enum PastRamRefusal {
	PRU_CLAIM = 0,
	PRU_NOT_JIT,          // host pc outside the JIT cache
	PRU_UNDECODED,        // not a JIT register-offset UXTW load/store
	PRU_FOREIGN_BASE,     // base register is not the NATMEM base, or base+index != fault address
	PRU_IN_RAM_OR_ROM,    // access overlaps RAM or the ROM area
	PRU_HOST_MAPPED,      // host page exists (protection fault, not an unbacked one)
	PRU_VM_ON,            // guest VM shadow active: translation unknown here
};

struct PastRamDecision {
	PastRamRefusal verdict;
	A64MemAccess   acc;       // valid when verdict == PRU_CLAIM
	uint32_t       guest_ea;  // valid when verdict == PRU_CLAIM
};

static inline const char *past_ram_refusal_name(PastRamRefusal r)
{
	switch (r) {
	case PRU_CLAIM:         return "claim";
	case PRU_NOT_JIT:       return "not-jit";
	case PRU_UNDECODED:     return "undecoded";
	case PRU_FOREIGN_BASE:  return "foreign-base";
	case PRU_IN_RAM_OR_ROM: return "in-ram-or-rom";
	case PRU_HOST_MAPPED:   return "host-mapped";
	case PRU_VM_ON:         return "vm-on";
	}
	return "?";
}

static inline bool range_overlaps(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen)
{
	return a < b + blen && b < a + alen;
}

// x: the faulting thread's x0..x30. x[31] is never read: register 31 in the Rm field is XZR.
static inline PastRamDecision past_ram_unassigned_classify(
	uint32_t insn, uint64_t host_fault_addr, uint64_t natmem_base, const uint64_t *x,
	bool host_pc_in_jit_cache, bool host_page_unmapped, bool guest_vm_on,
	uint32_t ram_base, uint32_t ram_size, uint32_t rom_base, uint32_t rom_area_size)
{
	PastRamDecision d;
	d.verdict = PRU_CLAIM;
	d.acc.is_load = false; d.acc.size_log2 = 0; d.acc.rt = d.acc.rn = d.acc.rm = 0;
	d.guest_ea = 0;
	if (!host_pc_in_jit_cache) { d.verdict = PRU_NOT_JIT; return d; }
	if (!A64DecodeMMIOAccess(insn, &d.acc)) { d.verdict = PRU_UNDECODED; return d; }
	// rn == 31 would be SP as a base: never a JIT guest base.
	if (d.acc.rn == 31 || x[d.acc.rn] != natmem_base) { d.verdict = PRU_FOREIGN_BASE; return d; }
	const uint32_t ea = d.acc.rm == 31 ? 0u : (uint32_t)x[d.acc.rm];
	if (natmem_base + (uint64_t)ea != host_fault_addr) { d.verdict = PRU_FOREIGN_BASE; return d; }
	d.guest_ea = ea;
	const uint64_t bytes = 1ull << d.acc.size_log2;
	if (range_overlaps(ea, bytes, ram_base, ram_size) ||
	    range_overlaps(ea, bytes, rom_base, rom_area_size)) {
		d.verdict = PRU_IN_RAM_OR_ROM; return d;
	}
	if (!host_page_unmapped) { d.verdict = PRU_HOST_MAPPED; return d; }
	if (guest_vm_on) { d.verdict = PRU_VM_ON; return d; }
	return d;
}

// NS_PAST_RAM_UNASSIGNED value -> enabled. Unset/empty/"1" = on (default), "0" = off (the
// retained rollback control, #1955/#2606). Anything else is refused and keeps the default,
// because the alternative to this guard is a host crash, not a different emulation.
static inline bool past_ram_unassigned_enabled(const char *env, bool *refused)
{
	*refused = false;
	if (!env || !*env) return true;
	if (env[0] == '1' && env[1] == 0) return true;
	if (env[0] == '0' && env[1] == 0) return false;
	*refused = true;
	return true;
}

// Receipt rate limit: print the first 8 claims, then each power-of-two count, so a guest that
// loops through a wild pointer cannot flood the log yet the running total stays visible.
static inline bool past_ram_should_report(uint64_t count)
{
	return count <= 8 || (count & (count - 1)) == 0;
}

#endif // PAST_RAM_UNASSIGNED_H
