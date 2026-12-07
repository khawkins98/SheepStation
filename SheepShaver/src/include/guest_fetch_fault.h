// Pure attribution predicate for a fatal host fault that IS the interpreter's flat instruction
// fetch of the guest PC (#1884). No emulator dependency: every input is passed in, so the
// predicate is standalone-testable -- see guest_fetch_fault_test.cpp.
// Build/run: make -C SheepShaver guest-fetch-fault-test
//
// WHY (technical): with guest VM off, the interpreter fetches the next opcode with a plain
// flat read, vm_read_memory_4(pc) == *(NATMEM_OFFSET + pc). A guest control transfer to a PC
// with no host backing (#1882: pc = lr = r15 = 0x291928f8, 657 MiB past a 256 MiB RAM) makes
// that read take a host SIGSEGV. sigsegv_handler then printed a generic "SIGSEGV" block and
// exited 70, the same shape as any emulator bug.
// WHY (plain): the harness could not tell "the guest jumped somewhere with nothing there"
// from "the emulator crashed", so a guest-side wild branch looked like our bug.
//
// DESIGN: this is a classifier for an access that has ALREADY faulted, not a guard in front of
// the fetch. The authority for "is this PC backed?" is the host MMU at the moment of the fault,
// i.e. the exact set of pages the emulator mapped readable -- so there is no hand-maintained
// region list here that could turn a working fetch into a fault, and the interpreter's fast
// path is untouched (the predicate only runs inside the already-fatal handler branch).
//
// The match is deliberately EXACT: guest fault address == guest PC, fault not in JIT code.
// Why that identifies the fetch: the interpreter reads the word at PC before it can execute
// the instruction at PC, so if that word is unreadable the first fault at address PC is the
// fetch (or the decode-cache predecode's first word, which reads the same address). Any
// instruction that did execute at PC had a readable PC, so its own data LOAD from PC could not
// fault. A STORE to its own PC can fault only where the page is readable but not writable --
// the ROM area, which the host maps READ|EXEC -- so the caller passes that fact in and the
// predicate refuses there (a fetch from the readable ROM area cannot fault in the first place).
//
// What this does NOT establish (keep it that way; do not widen it):
//  * It does not say the GUEST has no translation for PC. On a VM-on run the flat fetch ignores
//    the guest page table (#1621/#1760 class), so a mapped guest-logical PC can also land here.
//    The caller prints the VM-shadow state so a reader can tell those regimes apart.
//  * It does not catch a decode-cache predecode that walks PAST the block's first word into an
//    unmapped page (fault address > PC). Such a fault keeps the generic SIGSEGV report; the
//    predicate refuses rather than guessing, because an in-block data load to PC+k looks
//    identical from the handler.
//  * It does not attribute JIT-cache faults: compiled code never fetches guest opcodes at run
//    time (jit_fetch_ptr() refuses unbacked PCs at compile time, #1882), so an ea == PC fault
//    from JIT code is some other access and stays generic.
//  * It does not make the guest survive. It names the outcome; delivering an architectural ISI
//    would need the guest translation state this VM-off lane does not model.
#ifndef GUEST_FETCH_FAULT_H
#define GUEST_FETCH_FAULT_H

#include <cstdint>

// True iff a fatal host fault at `host_fault_addr` is the flat read of the 32-bit guest address
// `guest_pc` through the guest window based at `natmem_base`, from non-JIT code.
// `pc_in_read_only_area` must be true when PC lies in a region mapped readable but not
// writable (the ROM area); see the STORE note above.
static inline bool guest_fetch_fault_is_pc_fetch(uint64_t host_fault_addr, uint64_t natmem_base,
                                                 uint32_t guest_pc, bool host_pc_in_jit_cache,
                                                 bool pc_in_read_only_area)
{
	if (host_pc_in_jit_cache || pc_in_read_only_area)
		return false;
	if (host_fault_addr < natmem_base)
		return false;
	const uint64_t guest_ea = host_fault_addr - natmem_base;
	// Outside the 4 GiB guest window: e.g. the 68k emulator's NATMEM_EMU arena
	// (0x440000000000) or an unrelated host pointer. Not a flat guest read at all.
	if (guest_ea > 0xffffffffull)
		return false;
	return (uint32_t)guest_ea == guest_pc;
}

// Descriptive label for WHERE the PC sat relative to the regions the fault handler already
// treats as guest code (the same RAM / DR-cache predicates as sigsegv_handler's `mac_fault`
// test, plus the relocated HEAVY 68k arena; the ROM area never reaches here, see above). It is
// a reader aid only: the fault itself is the proof that the page was unreadable, and this
// label never decides anything. The last label means "outside every one of those regions", not
// "outside every host mapping" -- other apertures (0x5fff/0x68ff, MMIO, framebuffer) are not
// named because the handler has no single owner for their bounds, and a label is not a census.
static inline const char *guest_fetch_fault_region_label(bool in_ram, bool in_dr_cache,
                                                         bool in_arena)
{
	if (in_ram) return "inside-RAM";
	if (in_dr_cache) return "inside-DR-cache";
	if (in_arena) return "inside-68k-arena";
	return "outside-RAM-DRcache-arena";
}

#endif // GUEST_FETCH_FAULT_H
