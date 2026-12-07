#include "ppc_memory_realm.h"
#include "ppc_legacy_jit_data_policy.h"

#include <assert.h>
#include <stdio.h>

int main()
{
	/* Exact shape of the observed legacy arena owner at 0x68067640. Under a
	 * subpage shadow the first lhau is the terminating interpreter barrier;
	 * prepublication and default-off HOST_ALIAS retain native arena compilation. */
	const uint32_t legacy_arena_block[] = {
		(43u << 26) | (7u << 21) | (24u << 16) | 2u, /* lhau r7,2(r24) */
		(43u << 26) | (5u << 21) | (24u << 16) | 2u, /* lhau r5,2(r24) */
		(31u << 26) | (4u << 21) | (3u << 16) | (7u << 11) |
			(87u << 1),                              /* lbzx r4,r3,r7 */
		0x4bffffb8u                                 /* b */
	};
	const size_t legacy_count = sizeof(legacy_arena_block) /
	                            sizeof(legacy_arena_block[0]);
	assert(NsPpcLegacyJitFirstDataDeopt(legacy_arena_block, legacy_count,
	                                   true, true, true) == 0);
	assert(NsPpcLegacyJitFirstDataDeopt(legacy_arena_block, legacy_count,
	                                   false, false, true) == legacy_count);
	assert(NsPpcLegacyJitFirstDataDeopt(legacy_arena_block, legacy_count,
	                                   true, false, true) == legacy_count);
	assert(NsPpcLegacyJitFirstDataDeopt(legacy_arena_block, legacy_count,
	                                   true, false, false) == 0);
	assert(!NsPpcLegacyJitDataMustDeopt(false, false, true,
	                                   legacy_arena_block[0]));
	assert(!NsPpcLegacyJitDataMustDeopt(true, false, true,
	                                   legacy_arena_block[0]));
	assert(NsPpcLegacyJitDataMustDeopt(true, true, true,
	                                  legacy_arena_block[2]));
	assert(!NsPpcLegacyJitDataMustDeopt(true, true, true,
	                                   legacy_arena_block[3]));
	assert(NsPpcLegacyJitDataMustDeopt(true, false, false,
	                                  legacy_arena_block[2]));
	/* The optional post-publish arena JIT cannot use flat NATMEM_EMU for
	 * HOST_ALIAS data; non-data and the default-off route remain native. */
	assert(NsPpcLegacyJitArenaHostAliasDataMustDeopt(
	       true, true, true, true, legacy_arena_block[0]));
	assert(NsPpcLegacyJitArenaHostAliasDataMustDeopt(
	       true, true, true, true, legacy_arena_block[2]));
	assert(!NsPpcLegacyJitArenaHostAliasDataMustDeopt(
	        true, true, true, true, legacy_arena_block[3]));
	assert(!NsPpcLegacyJitArenaHostAliasDataMustDeopt(
	        true, true, true, false, legacy_arena_block[0]));
	assert(!NsPpcLegacyJitArenaHostAliasDataMustDeopt(
	        false, true, true, true, legacy_arena_block[0]));
	assert(!NsPpcLegacyJitArenaHostAliasDataMustDeopt(
	        true, true, false, true, legacy_arena_block[0]));
	/* Same-page operands are not interchangeable provenance: a completed LINK
	 * store covers its matching RTS pop, but not a nearby physical stack slot. */
	assert(NsPpcArenaProvenanceStoreCovers(0x07e1eabeu, 4,
	                                     0x07e1eabeu, 4));
	assert(!NsPpcArenaProvenanceStoreCovers(0x07e1eabeu, 4,
	                                      0x07e1e88cu, 4));
	assert(!NsPpcArenaProvenanceStoreCovers(0xfffffffEu, 4,
	                                      0xfffffffEu, 2));
	assert(NsPpcArenaSemanticFetchForm(0x68067da0u, 0xab780000u, true));
	assert(!NsPpcArenaSemanticFetchForm(0x50067da0u, 0xab780000u, true));
	assert(!NsPpcArenaSemanticFetchForm(0x68067da0u, 0xaf780002u, true));
	assert(!NsPpcArenaSemanticFetchForm(0x68067da0u, 0xab780000u, false));
	assert(NsPpcSelectDataRealm(0x00f10000u, 0x0000u, true, false, true) ==
	       NS_PPC_DATA_PHYSICAL);
	/* Capability alone: early OF DR1 stays identity/physical. */
	assert(NsPpcSelectDataRealm(0x0020f120u, 0x0010u, true, false, true) ==
	       NS_PPC_DATA_PHYSICAL);
	assert(NsPpcSelectDataRealm(0x00f10000u, 0x0010u, true, true, true) ==
	       NS_PPC_DATA_LOGICAL);
	assert(NsPpcSelectDataRealm(0x00f10000u, 0x0010u, false, false, true) ==
	       NS_PPC_DATA_PHYSICAL);
	assert(NsPpcSelectDataRealm(0x00f10000u, 0x0010u, false, true, true) ==
	       NS_PPC_DATA_UNAVAILABLE);
	/* Arena is an instruction context, not a blanket operand realm. */
	assert(NsPpcIsArenaInstruction(0x68000100u, true));
	assert(!NsPpcIsArenaInstruction(0x68100000u, true));
	/* Exact-v02.13 arena execution selects the completed-only live-MMU route;
	 * ordinary code retains exact-v02.27/v02.28 DSI authority. */
	assert(NsPpcCanonicalTransactionFor(0x68000100u, true) ==
	       NS_PPC_CANONICAL_ARENA_COMPLETED_ONLY);
	assert(NsPpcCanonicalTransactionFor(0x50000100u, true) ==
	       NS_PPC_CANONICAL_DSI);
	assert(NsPpcCanonicalDataAuthority(0x68000100u, true, false));
	assert(NsPpcCanonicalDataAuthority(0x50000100u, true, true));
	assert(!NsPpcCanonicalDataAuthority(0x50000100u, true, false));
	/* #1151 Rung 1: the fourth argument (namespace_installed) is an ADDITIVE
	 * OR-term.  Omitting it (the three-argument call sites above) must stay
	 * byte-identical to the pre-Rung-1 predicate -- the two asserts just above
	 * already pin that.  Passing false explicitly must be identical to
	 * omitting it; passing true must open authority even when neither
	 * shadow_published nor the arena carve-out would have. */
	assert(!NsPpcCanonicalDataAuthority(0x50000100u, true, false, false));
	assert(NsPpcCanonicalDataAuthority(0x50000100u, true, false, true));
	assert(NsPpcCanonicalDataAuthority(0x50000100u, true, true, true));
	assert(NsPpcCanonicalDataAuthority(0x68000100u, true, false, true));
	/* Non-arena, pre-publish PC: this is exactly the phase window Rung 1
	 * exists to open -- namespace_installed=true is the ONLY thing granting
	 * authority here. */
	assert(!NsPpcCanonicalDataAuthority(0x00f10604u, true, false, false));
	assert(NsPpcCanonicalDataAuthority(0x00f10604u, true, false, true));
	/* Family policy matrix: every non-generic arena data family deopts in DR0
	 * and DR1; ordinary real-mode code retains its historical native path. */
	assert(NsPpcCanonicalDataMustDeopt(true, false, true));
	assert(NsPpcCanonicalDataMustDeopt(true, false, false));
	assert(!NsPpcCanonicalDataMustDeopt(true, true, true));
	assert(!NsPpcCanonicalDataMustDeopt(true, true, false));
	assert(!NsPpcCanonicalDataMustDeopt(false, false, true));
	assert(NsPpcCanonicalDataMustDeopt(false, false, false));
	uint8_t mode_cell = 0;
	const uint64_t synthetic_base =
		(uint64_t)(uintptr_t)&mode_cell - 0x0cb2u;
	NsPpcArenaMmu32Snapshot mode = NsPpcArenaMmu32ModeSnapshot(
		0x68001000u, true, synthetic_base);
	assert(mode.available && !mode.enabled && mode.raw == 0);
	mode_cell = 1;
	mode = NsPpcArenaMmu32ModeSnapshot(0x68001000u, true, synthetic_base);
	assert(mode.available && mode.enabled && mode.raw == 1);
	mode_cell = 0;
	mode = NsPpcArenaMmu32ModeSnapshot(0x68001000u, true, synthetic_base);
	assert(mode.available && !mode.enabled);
	assert(!NsPpcArenaMmu32ModeSnapshot(
		0x50001000u, true, synthetic_base).available);
	assert(NsPpcArenaCompletedOnlyAccepts(true, true));
	assert(!NsPpcArenaCompletedOnlyAccepts(true, false));
	assert(!NsPpcArenaCompletedOnlyAccepts(false, true));
	assert(!NsPpcArenaCompletedOnlyAccepts(false, false));
	assert(NsPpcSelectDataRealm(0x68000100u, 0x0010u, true, false, true) ==
	       NS_PPC_DATA_PHYSICAL);
	assert(NsPpcSelectDataRealm(0x68000100u, 0x0000u, true, true, true) ==
	       NS_PPC_DATA_PHYSICAL);
	/* A PC-shaped value grants no arena ownership until the EMU view exists. */
	assert(NsPpcSelectDataRealm(0x68000100u, 0x0010u, true, true, false) ==
	       NS_PPC_DATA_LOGICAL);
	assert(!NsPpcPackedInstructionNeedsCanonical(0x00f10000u, 0, true, true));
	assert(!NsPpcPackedInstructionNeedsCanonical(0x00f10000u, 0x20u, true, false));
	assert(NsPpcPackedInstructionNeedsCanonical(0x00f10000u, 0x20u, true, true));
	assert(!NsPpcPackedInstructionNeedsCanonical(
		NS_VM_PACKED_AMBIGUITY_LO - 1u, 0x20u, true, true));
	assert(NsPpcPackedInstructionNeedsCanonical(
		NS_VM_PACKED_AMBIGUITY_LO, 0x20u, true, true));
	assert(!NsPpcPackedInstructionNeedsCanonical(0x00effffcu, 0x20u, true, true));
	assert(NsPpcPackedInstructionNeedsCanonical(
		NS_VM_PACKED_AMBIGUITY_HI - 1u, 0x20u, true, true));
	assert(!NsPpcPackedInstructionNeedsCanonical(
		NS_VM_PACKED_AMBIGUITY_HI, 0x20u, true, true));
	assert(!NsPpcPackedInstructionNeedsCanonical(0x00f10000u, 0x20u, false, true));
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true, true,
	       0x0fbfff8au, 4) == NS_PPC_ARENA_PACKED_LOGICAL);
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true, true,
	       NS_VM_PACKED_AMBIGUITY_LO, 1) == NS_PPC_ARENA_PACKED_LOGICAL);
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true, true,
	       NS_VM_PACKED_AMBIGUITY_LO, 0) ==
	       NS_PPC_ARENA_PACKED_NOT_APPLICABLE);
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true, true,
	       UINT32_MAX, 2) == NS_PPC_ARENA_PACKED_NOT_APPLICABLE);
	/* Exact runtime shape: authenticated arena active while VM shadow remains off. */
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true,
	       NsPpcCanonicalDataAuthority(0x68068910u, true, false),
	       0x0fbfff8au, 4) == NS_PPC_ARENA_PACKED_LOGICAL);
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true, true,
	       0x00efffffu, 2) == NS_PPC_ARENA_PACKED_MIXED);
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true, true,
	       NS_VM_PACKED_AMBIGUITY_HI - 1u, 2) == NS_PPC_ARENA_PACKED_MIXED);
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true, true,
	       NS_VM_PACKED_AMBIGUITY_HI, 1) ==
	       NS_PPC_ARENA_PACKED_NOT_APPLICABLE);
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, false, true,
	       0x0fbfff8au, 4) == NS_PPC_ARENA_PACKED_UNAVAILABLE);
	/* VM-shadow publication is sufficient authority even before the legacy
	 * packed-translation latch is raised; the caller passes that publication as
	 * mapping_authenticated. */
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true, true,
	       0x0fbfff8au, 4) == NS_PPC_ARENA_PACKED_LOGICAL);
	assert(NsPpcArenaPackedScalarClassify(0x68068910u, true, true, false,
	       0x0fbfff8au, 4) == NS_PPC_ARENA_PACKED_UNAVAILABLE);
	puts("test_ppc_memory_realm: PASS");
	return 0;
}
