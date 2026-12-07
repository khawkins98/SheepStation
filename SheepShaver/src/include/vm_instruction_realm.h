#ifndef NS_VM_INSTRUCTION_REALM_H
#define NS_VM_INSTRUCTION_REALM_H

#include <stdint.h>

enum VmInstructionRealmKind {
	VM_INSTRUCTION_CANONICAL = 0,
	VM_INSTRUCTION_SEALED_ROM_DIRECT,
	VM_INSTRUCTION_MAIN_RAM_MISS_DIRECT,
	VM_INSTRUCTION_FATAL
};

struct VmInstructionRealmRequest {
	uint32_t ea;
	uint32_t width;
	uint32_t rom_base;
	uint32_t rom_size;
	bool sealed_v0227;
	bool sealed_v0228;
	bool shadow_active;
	bool stable_translation_miss;
	uint32_t ram_base;
	uint32_t ram_size;
	/* #1366 -- the rest of the emulator's own relocated R+X window.
	 *
	 * rom_size is the decoded ROM FILE and is the family IDENTITY, not the
	 * extent of what we own.  The real machine keeps its ROM at 0xffc00000
	 * behind DBAT0; SheepShaver relocates the whole window to rom_base and
	 * vm_protect()s ROM_AREA_SIZE (file + 1 MB patch/mirror space) READ|EXEC,
	 * then puts the SheepMem thunk/proc region just above it.  None of those
	 * addresses exist on the modelled machine, so the guest's own BAT/SR/HTAB
	 * never describes them and an IR=1 fetch there misses for a reason that is
	 * ours, not the guest's.  Declaring them here is what stops that miss from
	 * being delivered as an architectural ISI for a callback WE published.
	 *
	 * rom_area_size: the whole ROM AREA at rom_base (>= rom_size).
	 * host_thunk_base/size: the SheepMem region, which must sit entirely above
	 *   the ROM area (the signal stack in between stays UNDECLARED on purpose --
	 *   it is a stack, and a fetch into it is a real wild-branch signal).
	 * Both are optional: a zero size declares nothing and preserves the
	 * pre-#1366 behaviour exactly. */
	uint32_t rom_area_size;
	uint32_t host_thunk_base;
	uint32_t host_thunk_size;
};

/* Value-only receipt.  It is useful only while the caller independently owns
 * the committed ROM seal and host endpoint. */
struct VmInstructionRealmReceipt {
	VmInstructionRealmKind kind;
	uint32_t ea;
	uint32_t endpoint;
	uint32_t rom_base;
	uint32_t rom_size;
	uint32_t ram_base;
	uint32_t ram_size;
	bool shadow_active;
	uint8_t family;
	/* Exclusive upper bound, in the same rom_base-relative offset space as
	 * `endpoint`, of the sealed sub-range this receipt landed in.  The caller
	 * bounds its host read with this, never with rom_size: a SheepMem endpoint
	 * is legitimately past the end of the ROM file. */
	uint32_t endpoint_limit;
};

VmInstructionRealmReceipt VmInstructionRealmClassify(
	const VmInstructionRealmRequest &request);

#endif
