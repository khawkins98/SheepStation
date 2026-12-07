#ifndef NEWSHEEP_VM_FIRST_INTERP_SHADOW_SCALAR_LOAD_RECEIPT_H
#define NEWSHEEP_VM_FIRST_INTERP_SHADOW_SCALAR_LOAD_RECEIPT_H

#include <stdint.h>

enum NsVmFirstInterpShadowScalarClientStatus {
	NS_VM_FIRST_SCALAR_CLIENT_RAW_ONLY_HANDLER_MISMATCH = 0,
	NS_VM_FIRST_SCALAR_CLIENT_UNAVAILABLE_NATMEM_EMU = 1,
	NS_VM_FIRST_SCALAR_CLIENT_UNAVAILABLE_R24_UNDERFLOW = 2,
	NS_VM_FIRST_SCALAR_CLIENT_UNAVAILABLE_OUTSIDE_RAM = 3,
	NS_VM_FIRST_SCALAR_CLIENT_AUTHENTICATED = 4
};

struct NsVmFirstInterpShadowScalarClientCapture {
	uint32_t raw_r16;
	uint32_t raw_r24;
	uint32_t ppc_opcode;
	uint32_t canonical_68k_pc;
	uint16_t opcode_68k;
	NsVmFirstInterpShadowScalarClientStatus status;
};

/* Only the exact generic byte-load handler may promote the raw registers to
 * DR A0/prefetch semantics.  Copy the optional 68k word from the canonical
 * NATMEM_EMU execution view only after a checked two-byte RAM span; callers
 * can therefore validate context before consuming the one-shot receipt. */
static inline NsVmFirstInterpShadowScalarClientCapture
NsVmFirstInterpShadowScalarCapture(uint32_t raw_r16, uint32_t raw_r24,
	uint32_t instruction_pc, uint32_t ppc_opcode, uintptr_t natmem_emu_base,
	uint32_t ram_base, uint32_t ram_size)
{
	NsVmFirstInterpShadowScalarClientCapture c = {};
	c.raw_r16 = raw_r16;
	c.raw_r24 = raw_r24;
	c.ppc_opcode = ppc_opcode;
	if (instruction_pc != 0x680a5080u || ppc_opcode != 0x88900000u) {
		c.status = NS_VM_FIRST_SCALAR_CLIENT_RAW_ONLY_HANDLER_MISMATCH;
		return c;
	}
	if (!natmem_emu_base) {
		c.status = NS_VM_FIRST_SCALAR_CLIENT_UNAVAILABLE_NATMEM_EMU;
		return c;
	}
	if (raw_r24 < 2u) {
		c.status = NS_VM_FIRST_SCALAR_CLIENT_UNAVAILABLE_R24_UNDERFLOW;
		return c;
	}
	c.canonical_68k_pc = raw_r24 - 2u;
	const uint64_t ram_end = (uint64_t)ram_base + ram_size;
	if (c.canonical_68k_pc < ram_base ||
	    (uint64_t)c.canonical_68k_pc + 2u > ram_end) {
		c.status = NS_VM_FIRST_SCALAR_CLIENT_UNAVAILABLE_OUTSIDE_RAM;
		return c;
	}
	const uint8_t *p = (const uint8_t *)(natmem_emu_base + c.canonical_68k_pc);
	c.opcode_68k = (uint16_t)((uint16_t(p[0]) << 8) | p[1]);
	c.status = NS_VM_FIRST_SCALAR_CLIENT_AUTHENTICATED;
	return c;
}

/* One authenticated publication may authorize exactly one read receipt.  Keep
 * this policy separate from the logger so tests prove that retries and stores
 * cannot turn a diagnostic into a generic memory trace. */
struct NsVmFirstInterpShadowScalarLoadReceipt {
	bool emitted;

	NsVmFirstInterpShadowScalarLoadReceipt() : emitted(false) {}

	bool claim(bool enabled, bool transaction_owns_shadow, bool is_load,
	           bool plan_ready) {
		if (emitted || !enabled || !transaction_owns_shadow || !is_load ||
		    !plan_ready)
			return false;
		emitted = true;
		return true;
	}
};

#endif
