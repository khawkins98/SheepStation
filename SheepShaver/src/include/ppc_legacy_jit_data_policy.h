#ifndef PPC_LEGACY_JIT_DATA_POLICY_H
#define PPC_LEGACY_JIT_DATA_POLICY_H

#include <stddef.h>
#include <stdint.h>

static inline bool NsPpcOpcodeHasArchitecturalDataAccess(uint32_t op)
{
	const uint32_t opc = op >> 26;
	if ((opc >= 32u && opc <= 58u) || opc == 62u)
		return true;
	if (opc != 31u)
		return false;
	const uint32_t xo = (op >> 1) & 0x3ffu;
	switch (xo) {
	case 7: case 20: case 21: case 23: case 39: case 52: case 53: case 54:
	case 55: case 71: case 84: case 103:
	case 86: case 87: case 116: case 119: case 149: case 150: case 151:
	case 135: case 167: case 181: case 182: case 183: case 199: case 214:
	case 215: case 231: case 246:
	case 247: case 276: case 278: case 279: case 311: case 341: case 343:
	case 359: case 373: case 375: case 407: case 439: case 470: case 487:
	case 532: case 533: case 534: case 535: case 567: case 597: case 599:
	case 631: case 660: case 661: case 662: case 663: case 694: case 695:
	case 725: case 726: case 727: case 758: case 759: case 790: case 918:
	case 982: case 983: case 1014:
		return true;
	default:
		return false;
	}
}

/* The legacy arena compiler normally owns the EMU namespace directly. A
 * sub-host-page shadow is different: body, detached tail, and boundary
 * transactions require the interpreter's exact routing and cannot use the
 * legacy compiler's coarse EMU base. */
static inline bool NsPpcLegacyJitDataMustDeopt(bool shadow_active,
	bool subpage_shadow, bool arena_instruction, uint32_t op)
{
	return shadow_active && (!arena_instruction || subpage_shadow) &&
	       NsPpcOpcodeHasArchitecturalDataAccess(op);
}

/* #2162: the legacy arena JIT uses a flat NATMEM_EMU data base, while a
 * published HOST_ALIAS shadow gives the interpreter authority to classify
 * each guest data address. When the post-publish arena route is enabled,
 * bridge these opcodes so a mapped access or fault cannot become a flat host
 * load. This does not establish that arithmetic, branches, or other native
 * arena instructions are correct. The route flag keeps the default-off arena
 * path unchanged. */
static inline bool NsPpcLegacyJitArenaHostAliasDataMustDeopt(
	bool shadow_active, bool host_alias_shadow, bool arena_instruction,
	bool postpublish_arena_jit, uint32_t op)
{
	return shadow_active && host_alias_shadow && arena_instruction &&
	       postpublish_arena_jit && NsPpcOpcodeHasArchitecturalDataAccess(op);
}

/* Test seam for the legacy block planner: the production loop applies the
 * predicate instruction-by-instruction and terminates after this instruction
 * is emitted through the inline-interpreter barrier. */
static inline size_t NsPpcLegacyJitFirstDataDeopt(const uint32_t *ops,
	size_t count, bool shadow_active, bool subpage_shadow,
	bool arena_instruction)
{
	for (size_t i = 0; i < count; ++i) {
		if (NsPpcLegacyJitDataMustDeopt(shadow_active, subpage_shadow,
		                                      arena_instruction, ops[i]))
			return i;
	}
	return count;
}

#endif
