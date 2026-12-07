#include "vm_first_interp_shadow_scalar_load_receipt.h"
#include "vm_shadow_map.h"

#include <assert.h>
#include <stdio.h>

int main()
{
	NsVmFirstInterpShadowScalarLoadReceipt r;
	assert(!r.claim(false, true, true, true));
	assert(!r.claim(true, false, true, true));
	assert(!r.claim(true, true, false, true));
	assert(!r.claim(true, true, true, false));
	assert(r.claim(true, true, true, true));
	assert(!r.claim(true, true, true, true));
	const uint8_t w2[] = {0x12, 0x34};
	const uint8_t w4[] = {0x12, 0x34, 0x56, 0x78};
	const uint8_t w8[] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
	assert(NsVmArenaShadowAssembleScalar(w2, 2, false) == 0x1234u);
	assert(NsVmArenaShadowAssembleScalar(w2, 2, true) == 0x3412u);
	assert(NsVmArenaShadowAssembleScalar(w4, 4, false) == 0x12345678u);
	assert(NsVmArenaShadowAssembleScalar(w4, 4, true) == 0x78563412u);
	assert(NsVmArenaShadowAssembleScalar(w8, 8, false) == 0x0123456789abcdefull);
	assert(NsVmArenaShadowAssembleScalar(w8, 8, true) == 0xefcdab8967452301ull);
	uint8_t ram[8] = {0x4e, 0x75, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
	const uintptr_t emu = (uintptr_t)ram - 0x1000u;
	NsVmFirstInterpShadowScalarClientCapture c =
		NsVmFirstInterpShadowScalarCapture(0x11u, 0x1002u, 0x680a5080u,
			0x88900000u, emu, 0x1000u, sizeof(ram));
	assert(c.status == NS_VM_FIRST_SCALAR_CLIENT_AUTHENTICATED);
	assert(c.raw_r16 == 0x11u && c.raw_r24 == 0x1002u);
	assert(c.canonical_68k_pc == 0x1000u && c.opcode_68k == 0x4e75u);
	c = NsVmFirstInterpShadowScalarCapture(1u, 0x100au, 0x680a5080u,
		0x88900000u, emu, 0x1000u, sizeof(ram));
	assert(c.status == NS_VM_FIRST_SCALAR_CLIENT_UNAVAILABLE_OUTSIDE_RAM);
	/* A deliberately invalid host base proves rejected spans do not read. */
	c = NsVmFirstInterpShadowScalarCapture(1u, 1u, 0x680a5080u,
		0x88900000u, 1u, 0x1000u, sizeof(ram));
	assert(c.status == NS_VM_FIRST_SCALAR_CLIENT_UNAVAILABLE_R24_UNDERFLOW);
	c = NsVmFirstInterpShadowScalarCapture(1u, 0x1002u, 0x680a5084u,
		0x88900000u, 1u, 0x1000u, sizeof(ram));
	assert(c.status == NS_VM_FIRST_SCALAR_CLIENT_RAW_ONLY_HANDLER_MISMATCH);
	c = NsVmFirstInterpShadowScalarCapture(1u, 0x1002u, 0x680a5080u,
		0x88900001u, 1u, 0x1000u, sizeof(ram));
	assert(c.status == NS_VM_FIRST_SCALAR_CLIENT_RAW_ONLY_HANDLER_MISMATCH);
	c = NsVmFirstInterpShadowScalarCapture(1u, 0x1008u, 0x680a5080u,
		0x88900000u, emu, 0x1000u, sizeof(ram));
	assert(c.status == NS_VM_FIRST_SCALAR_CLIENT_AUTHENTICATED &&
	       c.opcode_68k == 0xeeffu);
	puts("vm first interpreter shadow scalar load receipt: 21 checks passed");
	return 0;
}
