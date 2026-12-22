/* #1151 -- OFFLINE ADJUDICATION of the JIT/interpreter data-view split.
 *
 * WHY THIS EXISTS.  `[NW-VM-SHADOW] INSTALLED ea=.. pa=.. hash=..` verifies the
 * PUBLICATION PARAMETERS of a VM shadow.  It does not verify PER-ACCESS
 * RESOLUTION, and cannot: data-address resolution is implemented TWICE, over
 * different variable sets, once per execution lane.
 *
 *   interpreter  ppc_data_shadow_address()   ppc-execute.cpp
 *                consults: arena instruction PC, the subpage tail, the forge
 *                aperture [68ff0000,69000000), the private EMU low-memory
 *                overlay [0,3000), and returns NULL under SUBPAGE to force the
 *                canonical DR1 composite route.
 *   legacy JIT   emit_shadow_base()          ppc-jit.cpp
 *                consults: the publication flag, MSR[DR], and ONE interval test
 *                [geometry.ea, union_end).  No arena-PC term, no forge term, no
 *                low-memory term, no SUBPAGE NULL case.  Its arena term lives one
 *                level up, in emit_load_mem_base(), which loads NATMEM_EMU into
 *                RMEMBASE for a block whose PC is in [68000000,68100000) -- so the
 *                JIT's *fallback* base is arena-dependent even though the shadow
 *                predicate is not.
 *
 * A control that changes WHICH lane runs therefore may change geometry IN EFFECT
 * while leaving geometry AS PUBLISHED bit-identical.  This test drives a corpus of
 * (instruction_pc, msr, ea, width) tuples through a faithful transcription of both
 * and enumerates the disagreement set -- zero boots, zero perturbation.
 *
 * MODEL VALIDATION (how the JIT model below was justified, not assumed).  The
 * emitter builds this exact A64 sequence; each line was read off ppc-jit.cpp
 * emit_shadow_base() and checked against the encoding it emits:
 *   MRS  x9,NZCV                               (NZCV preserved, no flag effect)
 *   LDR  W11,[&ns_m18_vm_shadow_active_flag] ; CBZ W11 -> fallback
 *   LDR  W11,[RSTATE,#PPCR_MSR]              ; TBZ W11,#4 -> fallback  (MSR[DR])
 *   ADD  X10,Xea,#width                        (64-bit: cannot wrap at 2^32)
 *   LDR  W11,[&geometry + 0]                   (geometry.ea)
 *   CMP  X10,X11 ; B.LS -> fallback            (require ea+width >  geometry.ea)
 *   LDR  W11,[&geometry + 12]                  (union_end; +12 is why the header
 *                                               pins the first four fields)
 *   CMP  Wea,W11 ; B.HS -> fallback            (require ea      <  union_end)
 *   selected: X10 = ns_m18_natmem_emu_base
 *   fallback: X10 = RMEMBASE  (NATMEM_EMU for an arena block, else NATMEM)
 * The model is written as that transcription, NOT as a call to NsVmShadowUseEmu,
 * so a future divergence between the emitted predicate and the shared helper is
 * caught rather than assumed away (test_emitted_predicate_matches_shared_helper).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../include/vm_shadow_map.h"
#include "../../include/ppc_legacy_jit_data_policy.h"
#include "../../include/vm_irp_aperture.h"

/* #2041: the interpreter router's collateral record; zero = unpublished. */
static NsVmAliasCollateral s_irp_collateral = {};

extern "C" volatile uint32_t ns_m18_vm_shadow_active_flag = 0;
extern "C" volatile uint32_t ns_m18_vm_shadow_jit_flush_pending = 0;
extern "C" NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry = {};

/* Symbolic host views.  Comparing view IDENTITY rather than host pointers is what
 * makes this runnable with no emulator, no mappings and no boot. */
enum LaneView {
	VIEW_EMU,        /* ns_m18_natmem_emu_base + ea */
	VIEW_TAIL,       /* geometry.tail_host_base + (ea - (ea+size)) : detached tail */
	VIEW_NATMEM,     /* plain NATMEM + ea (interp: the NULL / vm_read_memory_N path) */
	VIEW_CANONICAL   /* interp SUBPAGE NULL: deferred to the canonical DR1 route */
};

static const char *view_name(LaneView v)
{
	switch (v) {
	case VIEW_EMU:       return "EMU";
	case VIEW_TAIL:      return "TAIL";
	case VIEW_NATMEM:    return "NATMEM";
	default:             return "CANONICAL";
	}
}

/* Both NULL returns land on vm_read_memory_N(ea) at the call site unless the
 * canonical DR1 pre-check consumed the access first.  For the purpose of "do the
 * two lanes touch the same host bytes", CANONICAL and NATMEM are only equivalent
 * when the canonical route is not engaged; the strict comparison keeps them
 * distinct and the report says which kind of disagreement each tuple is. */
static bool views_equal(LaneView a, LaneView b) { return a == b; }

/* ---- INTERPRETER: transcription of ppc_data_shadow_address() ---- */
static LaneView interp_view(const NsVmShadowActiveGeometry &g, uint32_t shadow_active,
                            bool emu_realm_active, uint32_t pc, uint32_t msr,
                            uint32_t ea, uint32_t width)
{
	if (shadow_active) {
		if (NsVmArenaInstructionPc(pc) &&
		    NsVmShadowSubpageTailContains(g, msr, ea, width))
			return VIEW_TAIL;
	}
	if (emu_realm_active && NsVmArenaInstructionPc(pc))
		return VIEW_EMU;
	/* #2041 IRP-alias collateral: non-arena operands go to NATMEM, the legacy JIT's
	 * view.  Inactive in this corpus (no widened alias), so it adds no disagreement. */
	if (emu_realm_active && NsVmAliasCollateralContains(s_irp_collateral, ea, width))
		return VIEW_NATMEM;
	if (emu_realm_active && NsVmForgeDataContains(ea, width))
		return VIEW_EMU;
	if (emu_realm_active && NsVmEmuLowmemContains(ea, width))
		return VIEW_EMU;
	if (shadow_active) {
		if (g.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE &&
		    NsVmShadowUseEmu(g, msr, ea, width))
			return VIEW_CANONICAL;
		if (NsVmShadowUseEmu(g, msr, ea, width))
			return VIEW_EMU;
	}
	return VIEW_NATMEM;
}

/* ---- LEGACY JIT: transcription of the emitted emit_shadow_base() predicate ---- */
static bool jit_emitted_selects_shadow(const NsVmShadowActiveGeometry &g,
                                       uint32_t shadow_active, uint32_t msr,
                                       uint32_t ea, uint32_t width)
{
	if (shadow_active == 0) return false;              /* CBZ W11 */
	if (!(msr & 0x10u)) return false;                  /* TBZ W11,#4 */
	const uint64_t end = (uint64_t)ea + width;         /* ADD X10,Xea,#width */
	if (end <= (uint64_t)g.ea) return false;           /* B.LS */
	if (ea >= g.union_end) return false;               /* B.HS */
	return true;
}

static LaneView jit_view(const NsVmShadowActiveGeometry &g, uint32_t shadow_active,
                         bool emu_realm_active, uint32_t pc, uint32_t msr,
                         uint32_t ea, uint32_t width)
{
	if (jit_emitted_selects_shadow(g, shadow_active, msr, ea, width))
		return VIEW_EMU;
	/* emit_load_mem_base(): arena blocks carry NATMEM_EMU in RMEMBASE. */
	if (emu_realm_active && NsVmArenaInstructionPc(pc))
		return VIEW_EMU;
	return VIEW_NATMEM;
}

/* ---- The lane as actually executed.  The legacy JIT does not natively compile
 * an opcode with architectural data access while a shadow is published: the block
 * planner replaces it with an inline interpreter call (NsPpcLegacyJitDataMustDeopt,
 * ppc-jit.cpp), which resolves through ppc_data_shadow_address.  So a router
 * disagreement is only OBSERVABLE for an opcode outside that deopt set. ---- */
static LaneView legacy_lane_view(const NsVmShadowActiveGeometry &g,
                                 uint32_t shadow_active, bool emu_realm_active,
                                 uint32_t pc, uint32_t msr, uint32_t ea,
                                 uint32_t width, uint32_t op)
{
	const bool subpage = shadow_active &&
	                     g.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE;
	if (NsPpcLegacyJitDataMustDeopt(shadow_active != 0, subpage,
	                                NsVmArenaInstructionPc(pc), op))
		return interp_view(g, shadow_active, emu_realm_active, pc, msr, ea, width);
	return jit_view(g, shadow_active, emu_realm_active, pc, msr, ea, width);
}

struct Tuple { const char *what; uint32_t pc, msr, ea, width; };

/* The LIVE published geometry from a #1151 VM-on boot: ea=00375000 pa=00379000.
 * 0x375000 % 0x4000 == 0x1000, so this is a sub-host-page publication and
 * SUBPAGE is the live mode.  pa-ea == 0x4000 == one Darwin host page, exactly
 * what NsVmShadowHostPlanFor requires. */
static NsVmShadowActiveGeometry live_subpage(uint32_t size)
{
	NsVmShadowActiveGeometry g = {};
	g.ea = 0x00375000u; g.pa = 0x00379000u; g.size = size;
	g.union_end = g.pa + size;
	g.mode = NS_VM_SHADOW_ACTIVE_SUBPAGE;
	g.tail_host_base = 0x7000000000ull;   /* non-zero: a tail snapshot exists */
	return g;
}

static NsVmShadowActiveGeometry host_alias(uint32_t size)
{
	NsVmShadowActiveGeometry g = {};
	g.ea = 0x00374000u; g.pa = 0x00378000u; g.size = size;
	g.union_end = g.pa + size;
	g.mode = NS_VM_SHADOW_ACTIVE_HOST_ALIAS;
	g.tail_host_base = 0;
	return g;
}

static int g_disagree = 0, g_checked = 0;

static void sweep(const char *label, const NsVmShadowActiveGeometry &g,
                  const Tuple *corpus, unsigned n, bool report)
{
	static const uint32_t msrs[2] = { 0x0000u, 0x0010u };   /* DR off / DR on */
	for (unsigned i = 0; i < n; ++i) {
		for (unsigned m = 0; m < 2; ++m) {
			const uint32_t msr = corpus[i].msr ? corpus[i].msr : msrs[m];
			const LaneView a = interp_view(g, 1, true, corpus[i].pc, msr,
			                               corpus[i].ea, corpus[i].width);
			const LaneView b = jit_view(g, 1, true, corpus[i].pc, msr,
			                            corpus[i].ea, corpus[i].width);
			++g_checked;
			if (!views_equal(a, b)) {
				++g_disagree;
				if (report)
					printf("  DISAGREE %-22s %-28s pc=%08x msr=%04x ea=%08x w=%u "
					       "interp=%-9s jit=%s\n", label, corpus[i].what,
					       corpus[i].pc, msr, corpus[i].ea, corpus[i].width,
					       view_name(a), view_name(b));
			}
			if (corpus[i].msr) break;   /* pinned MSR: do not sweep it */
		}
	}
}

/* The emitted predicate and the shared NsVmShadowUseEmu helper must agree on every
 * geometry a real publication can produce.  They differ only on a DEGENERATE one
 * (union_end <= ea), which ns_m18_vm_shadow_publish cannot emit; asserting that
 * boundary explicitly is what makes the transcription above a validated model
 * rather than a restatement of the helper. */
static int test_emitted_predicate_matches_shared_helper()
{
	const uint32_t sizes[3] = { 0x00008000u, 0x00100000u, 0x00400000u };
	for (unsigned s = 0; s < 3; ++s) {
		const NsVmShadowActiveGeometry g = live_subpage(sizes[s]);
		for (uint32_t ea = g.ea - 0x8000u; ea < g.union_end + 0x8000u; ea += 0x400u) {
			for (uint32_t w = 1; w <= 8; w <<= 1) {
				if (jit_emitted_selects_shadow(g, 1, 0x10u, ea, w) !=
				    NsVmShadowUseEmu(g, 0x10u, ea, w)) {
					printf("  emitted-vs-helper mismatch ea=%08x w=%u\n", ea, w);
					return 1;
				}
				if (jit_emitted_selects_shadow(g, 1, 0x00u, ea, w) ||
				    NsVmShadowUseEmu(g, 0x00u, ea, w)) {
					printf("  DR-off must never select ea=%08x\n", ea);
					return 1;
				}
			}
		}
	}
	/* Documented model boundary: a degenerate geometry the publisher cannot emit
	 * is the ONE input on which the emitted code and the helper part ways. */
	NsVmShadowActiveGeometry d = {};
	d.ea = 0x20u; d.union_end = 0x14u; d.size = 4; d.pa = 0x20u;
	if (!jit_emitted_selects_shadow(d, 1, 0x10u, 0x10u, 0x20u)) return 1;
	if (NsVmShadowUseEmu(d, 0x10u, 0x10u, 0x20u)) return 1;
	return 0;
}

/* The observability filter: with a SUBPAGE shadow published, every opcode that
 * carries architectural data access deopts to the interpreter regardless of PC,
 * so no native emit_shadow_base resolution survives for it. */
static int test_deopt_filter_absorbs_the_split()
{
	static const uint32_t data_ops[] = {
		0x80000000u,             /* lwz   (opc 32) */
		0x90000000u,             /* stw   (opc 36) */
		0x88000000u,             /* lbz   (opc 34) */
		0x7c00002eu,             /* lwzx  (opc 31 xo 23) */
		0x7c00012eu,             /* stwx  (opc 31 xo 151) */
		0x7c0000ceu,             /* lvx   (opc 31 xo 103) */
		0x7c0001ceu,             /* stvx  (opc 31 xo 231) */
	};
	static const uint32_t non_data_ops[] = {
		0x7c000214u,             /* add   (opc 31 xo 266) */
		0x38000000u,             /* addi  (opc 14) */
		0x48000000u,             /* b     (opc 18) */
	};
	const uint32_t pcs[2] = { 0x68050000u /* arena */, 0x00f20000u /* non-arena */ };
	for (unsigned p = 0; p < 2; ++p) {
		for (unsigned i = 0; i < sizeof(data_ops)/sizeof(data_ops[0]); ++i)
			if (!NsPpcLegacyJitDataMustDeopt(true, true,
			        NsVmArenaInstructionPc(pcs[p]), data_ops[i])) {
				printf("  data op %08x NOT deopted at pc=%08x\n", data_ops[i], pcs[p]);
				return 1;
			}
		for (unsigned i = 0; i < sizeof(non_data_ops)/sizeof(non_data_ops[0]); ++i)
			if (NsPpcLegacyJitDataMustDeopt(true, true,
			        NsVmArenaInstructionPc(pcs[p]), non_data_ops[i])) {
				printf("  non-data op %08x deopted at pc=%08x\n", non_data_ops[i], pcs[p]);
				return 1;
			}
	}
	/* A HOST_ALIAS shadow is the case where an ARENA opcode is NOT deopted -- the
	 * one shape in which emit_shadow_base's resolution is live for a data op. */
	const NsVmShadowActiveGeometry h = host_alias(0x00100000u);
	(void)h;
	if (NsPpcLegacyJitDataMustDeopt(true, false, true, 0x80000000u)) return 1;
	if (!NsPpcLegacyJitDataMustDeopt(true, false, false, 0x80000000u)) return 1;
	return 0;
}

/* THE OBSERVABILITY CLOSURE.  The two lists below are the complete set of guest
 * opcodes for which ppc-jit.cpp's compile_one() emits a native guest access (i.e.
 * calls emit_shadow_base, directly or through emit_lvx_words/emit_stvx_words).
 * They were derived by scanning every emit_guest_ldr / emit_guest_str call site
 * inside compile_one and reading back its enclosing case label -- not assumed.
 * The only OTHER emit_shadow_base caller in the whole file is emit_a0_watch(),
 * a default-off diagnostic restricted to arena PCs.
 *
 * If every one of these is also in NsPpcOpcodeHasArchitecturalDataAccess, then a
 * published shadow deopts all of them and the router split proven above is
 * UNOBSERVABLE in steady state -- which is what makes the lane-latch control
 * single-variable.  A new native memory opcode added to the JIT without a matching
 * deopt entry would break that, and this test is where it gets caught. */
static const uint32_t k_jit_native_primary[] = {
	32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,
	56,58,62
};
static const uint32_t k_jit_native_xo31[] = {
	20,21,23,53,55,84,87,103,119,149,150,151,181,183,214,215,247,279,311,343,
	359,375,407,439,534,535,567,597,599,631,662,663,695,725,727,759,790,918
};

static int test_every_jit_native_access_is_deopted()
{
	for (unsigned i = 0; i < sizeof(k_jit_native_primary)/sizeof(uint32_t); ++i) {
		const uint32_t op = k_jit_native_primary[i] << 26;
		if (!NsPpcOpcodeHasArchitecturalDataAccess(op)) {
			printf("  JIT-native primary opcode %u is NOT in the deopt set\n",
			       k_jit_native_primary[i]);
			return 1;
		}
	}
	for (unsigned i = 0; i < sizeof(k_jit_native_xo31)/sizeof(uint32_t); ++i) {
		const uint32_t op = (31u << 26) | (k_jit_native_xo31[i] << 1);
		if (!NsPpcOpcodeHasArchitecturalDataAccess(op)) {
			printf("  JIT-native opcode 31 xo %u is NOT in the deopt set\n",
			       k_jit_native_xo31[i]);
			return 1;
		}
	}
	return 0;
}

/* The lane-level statement the boot experiment actually needs: under the LIVE
 * SUBPAGE publication, an ordinary load resolves identically on both lanes,
 * because the legacy lane does not resolve it natively at all. */
static int test_lane_level_equivalence_under_subpage()
{
	const NsVmShadowActiveGeometry g = live_subpage(0x00100000u);
	static const uint32_t eas[] = {
		0x00000210u, 0x00000352u, 0x0000016au, 0x00002ffcu, 0x00003000u,
		0x68ff0000u, 0x68ffffffu, 0x00374fffu, 0x00375000u, 0x00375004u,
		0x00376000u, 0x00474ffcu, 0x00475000u, 0x00478ffcu, 0x0047a000u,
		0x0fc00000u, 0x10000000u
	};
	static const uint32_t pcs[] = { 0x68050000u, 0x00f20000u, 0x50312250u };
	for (unsigned p = 0; p < sizeof(pcs)/sizeof(pcs[0]); ++p)
		for (unsigned e = 0; e < sizeof(eas)/sizeof(eas[0]); ++e)
			for (uint32_t w = 1; w <= 4; w <<= 1) {
				const LaneView a = interp_view(g, 1, true, pcs[p], 0x10u, eas[e], w);
				const LaneView b = legacy_lane_view(g, 1, true, pcs[p], 0x10u,
				                                    eas[e], w, 0x80000000u /* lwz */);
				if (!views_equal(a, b)) {
					printf("  LANE-LEVEL SPLIT pc=%08x ea=%08x w=%u interp=%s legacy=%s\n",
					       pcs[p], eas[e], w, view_name(a), view_name(b));
					return 1;
				}
			}
	return 0;
}

int main()
{
	static const Tuple corpus[] = {
		{ "lowmem-BootDrive-$210",   0x00f20000u, 0, 0x00000210u, 2 },
		{ "lowmem-DefVCBPtr-$352",   0x00f20000u, 0, 0x00000352u, 4 },
		{ "lowmem-Ticks-$16a",       0x00f20000u, 0, 0x0000016au, 4 },
		{ "lowmem-last-word",        0x00f20000u, 0, 0x00002ffcu, 4 },
		{ "lowmem-straddle-3000",    0x00f20000u, 0, 0x00002ffeu, 4 },
		{ "just-above-lowmem",       0x00f20000u, 0, 0x00003000u, 4 },
		{ "lowmem-arena-pc",         0x68050000u, 0, 0x00000210u, 2 },
		{ "forge-aperture-lo",       0x00f20000u, 0, 0x68ff0000u, 4 },
		{ "forge-aperture-hi",       0x00f20000u, 0, 0x68fffffcu, 4 },
		{ "forge-straddle-top",      0x00f20000u, 0, 0x68fffffeu, 4 },
		{ "geom-fringe-below",       0x00f20000u, 0, 0x00374ff0u, 4 },
		{ "geom-fringe-straddle",    0x00f20000u, 0, 0x00374ffeu, 4 },
		{ "geom-ea-exact",           0x00f20000u, 0, 0x00375000u, 4 },
		{ "geom-subhostpage-fringe", 0x00f20000u, 0, 0x00375100u, 4 },
		{ "geom-interior",           0x00f20000u, 0, 0x00380000u, 4 },
		{ "geom-body-end",           0x00f20000u, 0, 0x00474ffcu, 4 },
		{ "subpage-tail-lo",         0x00f20000u, 0, 0x00475000u, 4 },
		{ "subpage-tail-arena-pc",   0x68050000u, 0, 0x00475000u, 4 },
		{ "subpage-tail-hi",         0x68050000u, 0, 0x00478ffcu, 4 },
		{ "union-end-exact",         0x00f20000u, 0, 0x00479000u, 4 },
		{ "above-union",             0x00f20000u, 0, 0x00500000u, 4 },
		{ "packed-ambiguity",        0x00f20000u, 0, 0x0fbffffcu, 4 },
		{ "rambase",                 0x00f20000u, 0, 0x10000000u, 4 },
		{ "nk-pc-lowmem",            0x50312250u, 0, 0x00000210u, 2 },
	};
	const unsigned n = sizeof(corpus)/sizeof(corpus[0]);

	if (test_emitted_predicate_matches_shared_helper()) {
		printf("FAIL: emitted predicate does not match the shared helper\n");
		return 1;
	}
	if (test_deopt_filter_absorbs_the_split()) {
		printf("FAIL: legacy-JIT data deopt policy is not what the model assumes\n");
		return 1;
	}
	if (test_every_jit_native_access_is_deopted()) {
		printf("FAIL: a JIT-native guest access opcode escapes the data deopt set\n");
		return 1;
	}
	if (test_lane_level_equivalence_under_subpage()) {
		printf("FAIL: lane-level split under the LIVE subpage publication\n");
		return 1;
	}

	printf("[ROUTER-DIFF] router-level disagreement set, LIVE SUBPAGE geometry\n");
	const NsVmShadowActiveGeometry sub = live_subpage(0x00100000u);
	sweep("SUBPAGE(live)", sub, corpus, n, true);
	const int sub_disagree = g_disagree;
	printf("[ROUTER-DIFF] router-level disagreement set, HOST_ALIAS geometry\n");
	const NsVmShadowActiveGeometry ha = host_alias(0x00100000u);
	sweep("HOST_ALIAS", ha, corpus, n, true);
	printf("[ROUTER-DIFF] checked=%d disagree=%d (subpage=%d host_alias=%d)\n",
	       g_checked, g_disagree, sub_disagree, g_disagree - sub_disagree);

	/* The router-level split is EXPECTED and is not a regression: it is the whole
	 * point of the adjudication.  What the test PINS is that it is absorbed by the
	 * deopt filter at lane level (asserted above).  A change that makes the two
	 * routers agree, or that lets a router split reach the lane, must update this. */
	if (g_disagree == 0) {
		printf("FAIL: expected a non-empty router-level disagreement set; the "
		       "corpus or one of the two routers changed\n");
		return 1;
	}
	printf("PASS test_vm_lane_router_equivalence\n");
	return 0;
}
