/*
 *  ns_altivec_fallback_census.h -- #3239 Phase 1: default-off dynamic per-form
 *  census for AltiVec instructions taking the AArch64 JIT -> interpreter bridge
 *  (powerpc_cpu::jit_interp_one).
 *
 *  WHY (technical): docs/newworld-boot/ALTIVEC-SEMANTICS-INVENTORY.md maps 172
 *  implemented AltiVec forms across native NEON (95 + 2 pinned-site + 3 hint
 *  NOPs), explicit interpreter fallback (48), and implicit interpreter fallback
 *  (24).  Before nativising any fallback family, #3239 requires dynamic counts
 *  on real Mac OS 9.2.2 workloads so engineering effort targets genuinely hot
 *  forms rather than guessing.  Pure POD state: zero allocation on the hot path
 *  and no emulator dependency, so classification, counting, and top-N formatting
 *  are unit-testable off-target (test_ns_altivec_fallback_census.cpp).
 *  WHY (plain): count which AltiVec instructions actually fall back to the
 *  interpreter on real workloads before writing new NEON codegen for them.
 *
 *  WHAT THIS DOES NOT ESTABLISH: counts only instructions executing through
 *  powerpc_cpu::jit_interp_one() while NS_ALTIVEC_FALLBACK_CENSUS=1 is armed.
 *  It does NOT count native NEON execution, forced-interpreter runs
 *  (NS_USE_JIT=0), whole-block interpreter fallbacks, XLATE data-miss slow
 *  exits that bypass jit_interp_one(), or exception deliveries.
 */

#ifndef NEWSHEEP_NS_ALTIVEC_FALLBACK_CENSUS_H
#define NEWSHEEP_NS_ALTIVEC_FALLBACK_CENSUS_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum {
	NS_ALTIVEC_FORM_COUNT = 172,
	NS_ALTIVEC_CENSUS_DEFAULT_TOP_N = 32
};

enum NsAltivecFallbackRoute {
	NS_ALTIVEC_ROUTE_EXPLICIT = 0,
	NS_ALTIVEC_ROUTE_IMPLICIT = 1,
	NS_ALTIVEC_ROUTE_NATIVE_FORCED = 2,
	NS_ALTIVEC_ROUTE_COUNT = 3
};

enum NsAltivecFormKind {
	NS_ALTIVEC_KIND_X31 = 0,
	NS_ALTIVEC_KIND_VA = 1,
	NS_ALTIVEC_KIND_VX = 2
};

struct NsAltivecFormDesc {
	uint8_t primary;
	uint16_t xo;
	uint8_t kind;
	uint8_t route;
	const char *name;
};

struct NsAltivecFallbackCensus {
	uint64_t total_bridge_insns;
	uint64_t total_altivec_fallbacks;
	uint64_t by_route[NS_ALTIVEC_ROUTE_COUNT];
	uint64_t unknown_op4_hits;
	uint32_t first_unknown_op4;
	uint32_t first_unknown_pc;
	uint64_t form_hits[NS_ALTIVEC_FORM_COUNT];
	uint32_t form_first_pc[NS_ALTIVEC_FORM_COUNT];
};

static inline const struct NsAltivecFormDesc *ns_altivec_form_table(void)
{
	static const struct NsAltivecFormDesc kTable[NS_ALTIVEC_FORM_COUNT] = {
	{ 31u, 822u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "dss" }, /* 0 */
	{ 31u, 342u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "dst" }, /* 1 */
	{ 31u, 374u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "dstst" }, /* 2 */
	{ 31u, 7u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "lvebx" }, /* 3 */
	{ 31u, 39u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "lvehx" }, /* 4 */
	{ 31u, 71u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "lvewx" }, /* 5 */
	{ 31u, 6u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "lvsl" }, /* 6 */
	{ 31u, 38u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "lvsr" }, /* 7 */
	{ 31u, 103u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "lvx" }, /* 8 */
	{ 31u, 359u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "lvxl" }, /* 9 */
	{ 4u, 1540u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "mfvscr" }, /* 10 */
	{ 4u, 1604u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "mtvscr" }, /* 11 */
	{ 31u, 135u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "stvebx" }, /* 12 */
	{ 31u, 167u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "stvehx" }, /* 13 */
	{ 31u, 199u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "stvewx" }, /* 14 */
	{ 31u, 231u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "stvx" }, /* 15 */
	{ 31u, 487u, NS_ALTIVEC_KIND_X31, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "stvxl" }, /* 16 */
	{ 4u, 384u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vaddcuw" }, /* 17 */
	{ 4u, 10u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vaddfp" }, /* 18 */
	{ 4u, 768u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vaddsbs" }, /* 19 */
	{ 4u, 832u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vaddshs" }, /* 20 */
	{ 4u, 896u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vaddsws" }, /* 21 */
	{ 4u, 0u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vaddubm" }, /* 22 */
	{ 4u, 512u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vaddubs" }, /* 23 */
	{ 4u, 64u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vadduhm" }, /* 24 */
	{ 4u, 576u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vadduhs" }, /* 25 */
	{ 4u, 128u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vadduwm" }, /* 26 */
	{ 4u, 640u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vadduws" }, /* 27 */
	{ 4u, 1028u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vand" }, /* 28 */
	{ 4u, 1092u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vandc" }, /* 29 */
	{ 4u, 1282u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vavgsb" }, /* 30 */
	{ 4u, 1346u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vavgsh" }, /* 31 */
	{ 4u, 1410u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vavgsw" }, /* 32 */
	{ 4u, 1026u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vavgub" }, /* 33 */
	{ 4u, 1090u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vavguh" }, /* 34 */
	{ 4u, 1154u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vavguw" }, /* 35 */
	{ 4u, 842u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcfsx" }, /* 36 */
	{ 4u, 778u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcfux" }, /* 37 */
	{ 4u, 966u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpbfp" }, /* 38 */
	{ 4u, 1990u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpbfp." }, /* 39 */
	{ 4u, 198u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vcmpeqfp" }, /* 40 */
	{ 4u, 1222u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpeqfp." }, /* 41 */
	{ 4u, 6u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpequb" }, /* 42 */
	{ 4u, 1030u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpequb." }, /* 43 */
	{ 4u, 70u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpequh" }, /* 44 */
	{ 4u, 1094u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpequh." }, /* 45 */
	{ 4u, 134u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpequw" }, /* 46 */
	{ 4u, 1158u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpequw." }, /* 47 */
	{ 4u, 454u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpgefp" }, /* 48 */
	{ 4u, 1478u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpgefp." }, /* 49 */
	{ 4u, 710u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpgtfp" }, /* 50 */
	{ 4u, 1734u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpgtfp." }, /* 51 */
	{ 4u, 774u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpgtsb" }, /* 52 */
	{ 4u, 1798u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpgtsb." }, /* 53 */
	{ 4u, 838u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpgtsh" }, /* 54 */
	{ 4u, 1862u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpgtsh." }, /* 55 */
	{ 4u, 902u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpgtsw" }, /* 56 */
	{ 4u, 1926u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpgtsw." }, /* 57 */
	{ 4u, 518u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpgtub" }, /* 58 */
	{ 4u, 1542u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpgtub." }, /* 59 */
	{ 4u, 582u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpgtuh" }, /* 60 */
	{ 4u, 1606u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpgtuh." }, /* 61 */
	{ 4u, 646u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vcmpgtuw" }, /* 62 */
	{ 4u, 1670u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vcmpgtuw." }, /* 63 */
	{ 4u, 970u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vctsxs" }, /* 64 */
	{ 4u, 906u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vctuxs" }, /* 65 */
	{ 4u, 394u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vexptefp" }, /* 66 */
	{ 4u, 458u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vlogefp" }, /* 67 */
	{ 4u, 46u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmaddfp" }, /* 68 */
	{ 4u, 1034u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmaxfp" }, /* 69 */
	{ 4u, 258u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmaxsb" }, /* 70 */
	{ 4u, 322u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmaxsh" }, /* 71 */
	{ 4u, 386u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmaxsw" }, /* 72 */
	{ 4u, 2u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmaxub" }, /* 73 */
	{ 4u, 66u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmaxuh" }, /* 74 */
	{ 4u, 130u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmaxuw" }, /* 75 */
	{ 4u, 32u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_EXPLICIT, "vmhaddshs" }, /* 76 */
	{ 4u, 33u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmhraddshs" }, /* 77 */
	{ 4u, 1098u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vminfp" }, /* 78 */
	{ 4u, 770u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vminsb" }, /* 79 */
	{ 4u, 834u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vminsh" }, /* 80 */
	{ 4u, 898u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vminsw" }, /* 81 */
	{ 4u, 514u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vminub" }, /* 82 */
	{ 4u, 578u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vminuh" }, /* 83 */
	{ 4u, 642u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vminuw" }, /* 84 */
	{ 4u, 34u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_EXPLICIT, "vmladduhm" }, /* 85 */
	{ 4u, 12u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmrghb" }, /* 86 */
	{ 4u, 76u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmrghh" }, /* 87 */
	{ 4u, 140u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmrghw" }, /* 88 */
	{ 4u, 268u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmrglb" }, /* 89 */
	{ 4u, 332u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmrglh" }, /* 90 */
	{ 4u, 396u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmrglw" }, /* 91 */
	{ 4u, 37u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_EXPLICIT, "vmsummbm" }, /* 92 */
	{ 4u, 40u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_EXPLICIT, "vmsumshm" }, /* 93 */
	{ 4u, 41u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_EXPLICIT, "vmsumshs" }, /* 94 */
	{ 4u, 36u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_EXPLICIT, "vmsumubm" }, /* 95 */
	{ 4u, 38u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmsumuhm" }, /* 96 */
	{ 4u, 39u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_IMPLICIT, "vmsumuhs" }, /* 97 */
	{ 4u, 776u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmulesb" }, /* 98 */
	{ 4u, 840u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmulesh" }, /* 99 */
	{ 4u, 520u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmuleub" }, /* 100 */
	{ 4u, 584u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmuleuh" }, /* 101 */
	{ 4u, 264u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmulosb" }, /* 102 */
	{ 4u, 328u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmulosh" }, /* 103 */
	{ 4u, 8u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmuloub" }, /* 104 */
	{ 4u, 72u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vmulouh" }, /* 105 */
	{ 4u, 47u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vnmsubfp" }, /* 106 */
	{ 4u, 1284u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vnor" }, /* 107 */
	{ 4u, 1156u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vor" }, /* 108 */
	{ 4u, 43u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vperm" }, /* 109 */
	{ 4u, 782u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vpkpx" }, /* 110 */
	{ 4u, 398u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vpkshss" }, /* 111 */
	{ 4u, 270u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vpkshus" }, /* 112 */
	{ 4u, 462u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vpkswss" }, /* 113 */
	{ 4u, 334u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vpkswus" }, /* 114 */
	{ 4u, 14u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vpkuhum" }, /* 115 */
	{ 4u, 142u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vpkuhus" }, /* 116 */
	{ 4u, 78u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vpkuwum" }, /* 117 */
	{ 4u, 206u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vpkuwus" }, /* 118 */
	{ 4u, 266u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vrefp" }, /* 119 */
	{ 4u, 714u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vrfim" }, /* 120 */
	{ 4u, 522u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vrfin" }, /* 121 */
	{ 4u, 650u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vrfip" }, /* 122 */
	{ 4u, 586u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vrfiz" }, /* 123 */
	{ 4u, 4u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vrlb" }, /* 124 */
	{ 4u, 68u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vrlh" }, /* 125 */
	{ 4u, 132u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vrlw" }, /* 126 */
	{ 4u, 330u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vrsqrtefp" }, /* 127 */
	{ 4u, 42u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsel" }, /* 128 */
	{ 4u, 452u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsl" }, /* 129 */
	{ 4u, 260u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vslb" }, /* 130 */
	{ 4u, 44u, NS_ALTIVEC_KIND_VA, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsldoi" }, /* 131 */
	{ 4u, 324u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vslh" }, /* 132 */
	{ 4u, 1036u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vslo" }, /* 133 */
	{ 4u, 388u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vslw" }, /* 134 */
	{ 4u, 524u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vspltb" }, /* 135 */
	{ 4u, 588u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsplth" }, /* 136 */
	{ 4u, 780u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vspltisb" }, /* 137 */
	{ 4u, 844u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vspltish" }, /* 138 */
	{ 4u, 908u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vspltisw" }, /* 139 */
	{ 4u, 652u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vspltw" }, /* 140 */
	{ 4u, 708u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vsr" }, /* 141 */
	{ 4u, 772u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsrab" }, /* 142 */
	{ 4u, 836u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsrah" }, /* 143 */
	{ 4u, 900u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsraw" }, /* 144 */
	{ 4u, 516u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsrb" }, /* 145 */
	{ 4u, 580u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsrh" }, /* 146 */
	{ 4u, 1100u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsro" }, /* 147 */
	{ 4u, 644u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsrw" }, /* 148 */
	{ 4u, 1408u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vsubcuw" }, /* 149 */
	{ 4u, 74u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsubfp" }, /* 150 */
	{ 4u, 1792u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsubsbs" }, /* 151 */
	{ 4u, 1856u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsubshs" }, /* 152 */
	{ 4u, 1920u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsubsws" }, /* 153 */
	{ 4u, 1024u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsububm" }, /* 154 */
	{ 4u, 1536u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsububs" }, /* 155 */
	{ 4u, 1088u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsubuhm" }, /* 156 */
	{ 4u, 1600u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsubuhs" }, /* 157 */
	{ 4u, 1152u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsubuwm" }, /* 158 */
	{ 4u, 1664u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsubuws" }, /* 159 */
	{ 4u, 1928u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsumsws" }, /* 160 */
	{ 4u, 1672u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsum2sws" }, /* 161 */
	{ 4u, 1800u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsum4sbs" }, /* 162 */
	{ 4u, 1608u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_EXPLICIT, "vsum4shs" }, /* 163 */
	{ 4u, 1544u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vsum4ubs" }, /* 164 */
	{ 4u, 846u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vupkhpx" }, /* 165 */
	{ 4u, 526u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vupkhsb" }, /* 166 */
	{ 4u, 590u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vupkhsh" }, /* 167 */
	{ 4u, 974u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vupklpx" }, /* 168 */
	{ 4u, 654u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vupklsb" }, /* 169 */
	{ 4u, 718u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_IMPLICIT, "vupklsh" }, /* 170 */
	{ 4u, 1220u, NS_ALTIVEC_KIND_VX, NS_ALTIVEC_ROUTE_NATIVE_FORCED, "vxor" }, /* 171 */
	};
	return kTable;
}

static inline const char *ns_altivec_route_name(uint8_t route)
{
	switch (route) {
	case NS_ALTIVEC_ROUTE_EXPLICIT:      return "explicit";
	case NS_ALTIVEC_ROUTE_IMPLICIT:      return "implicit";
	case NS_ALTIVEC_ROUTE_NATIVE_FORCED: return "native-forced";
	default:                             return "unknown";
	}
}

/* O(1) classifier over the 172 inventory forms.
 * Returns:
 *   0..171  exact form index in ns_altivec_form_table()
 *   -2      unrecognized primary-4 word (counted in unknown_op4_hits)
 *   -1      non-AltiVec instruction
 */
static inline int ns_altivec_fallback_classify(uint32_t opcode)
{
	const uint32_t primary = opcode >> 26;
	if (primary == 4u) {
		const uint32_t vao = opcode & 0x3fu;
		if (vao >= 32u && vao <= 47u) {
			switch (vao) {
			case 46u: return 68; /* vmaddfp */
			case 32u: return 76; /* vmhaddshs */
			case 33u: return 77; /* vmhraddshs */
			case 34u: return 85; /* vmladduhm */
			case 37u: return 92; /* vmsummbm */
			case 40u: return 93; /* vmsumshm */
			case 41u: return 94; /* vmsumshs */
			case 36u: return 95; /* vmsumubm */
			case 38u: return 96; /* vmsumuhm */
			case 39u: return 97; /* vmsumuhs */
			case 47u: return 106; /* vnmsubfp */
			case 43u: return 109; /* vperm */
			case 42u: return 128; /* vsel */
			case 44u: return 131; /* vsldoi */
			default: return -2;
			}
		}
		switch (opcode & 0x7ffu) {
		case 1540u: return 10; /* mfvscr */
		case 1604u: return 11; /* mtvscr */
		case 384u: return 17; /* vaddcuw */
		case 10u: return 18; /* vaddfp */
		case 768u: return 19; /* vaddsbs */
		case 832u: return 20; /* vaddshs */
		case 896u: return 21; /* vaddsws */
		case 0u: return 22; /* vaddubm */
		case 512u: return 23; /* vaddubs */
		case 64u: return 24; /* vadduhm */
		case 576u: return 25; /* vadduhs */
		case 128u: return 26; /* vadduwm */
		case 640u: return 27; /* vadduws */
		case 1028u: return 28; /* vand */
		case 1092u: return 29; /* vandc */
		case 1282u: return 30; /* vavgsb */
		case 1346u: return 31; /* vavgsh */
		case 1410u: return 32; /* vavgsw */
		case 1026u: return 33; /* vavgub */
		case 1090u: return 34; /* vavguh */
		case 1154u: return 35; /* vavguw */
		case 842u: return 36; /* vcfsx */
		case 778u: return 37; /* vcfux */
		case 966u: return 38; /* vcmpbfp */
		case 1990u: return 39; /* vcmpbfp. */
		case 198u: return 40; /* vcmpeqfp */
		case 1222u: return 41; /* vcmpeqfp. */
		case 6u: return 42; /* vcmpequb */
		case 1030u: return 43; /* vcmpequb. */
		case 70u: return 44; /* vcmpequh */
		case 1094u: return 45; /* vcmpequh. */
		case 134u: return 46; /* vcmpequw */
		case 1158u: return 47; /* vcmpequw. */
		case 454u: return 48; /* vcmpgefp */
		case 1478u: return 49; /* vcmpgefp. */
		case 710u: return 50; /* vcmpgtfp */
		case 1734u: return 51; /* vcmpgtfp. */
		case 774u: return 52; /* vcmpgtsb */
		case 1798u: return 53; /* vcmpgtsb. */
		case 838u: return 54; /* vcmpgtsh */
		case 1862u: return 55; /* vcmpgtsh. */
		case 902u: return 56; /* vcmpgtsw */
		case 1926u: return 57; /* vcmpgtsw. */
		case 518u: return 58; /* vcmpgtub */
		case 1542u: return 59; /* vcmpgtub. */
		case 582u: return 60; /* vcmpgtuh */
		case 1606u: return 61; /* vcmpgtuh. */
		case 646u: return 62; /* vcmpgtuw */
		case 1670u: return 63; /* vcmpgtuw. */
		case 970u: return 64; /* vctsxs */
		case 906u: return 65; /* vctuxs */
		case 394u: return 66; /* vexptefp */
		case 458u: return 67; /* vlogefp */
		case 1034u: return 69; /* vmaxfp */
		case 258u: return 70; /* vmaxsb */
		case 322u: return 71; /* vmaxsh */
		case 386u: return 72; /* vmaxsw */
		case 2u: return 73; /* vmaxub */
		case 66u: return 74; /* vmaxuh */
		case 130u: return 75; /* vmaxuw */
		case 1098u: return 78; /* vminfp */
		case 770u: return 79; /* vminsb */
		case 834u: return 80; /* vminsh */
		case 898u: return 81; /* vminsw */
		case 514u: return 82; /* vminub */
		case 578u: return 83; /* vminuh */
		case 642u: return 84; /* vminuw */
		case 12u: return 86; /* vmrghb */
		case 76u: return 87; /* vmrghh */
		case 140u: return 88; /* vmrghw */
		case 268u: return 89; /* vmrglb */
		case 332u: return 90; /* vmrglh */
		case 396u: return 91; /* vmrglw */
		case 776u: return 98; /* vmulesb */
		case 840u: return 99; /* vmulesh */
		case 520u: return 100; /* vmuleub */
		case 584u: return 101; /* vmuleuh */
		case 264u: return 102; /* vmulosb */
		case 328u: return 103; /* vmulosh */
		case 8u: return 104; /* vmuloub */
		case 72u: return 105; /* vmulouh */
		case 1284u: return 107; /* vnor */
		case 1156u: return 108; /* vor */
		case 782u: return 110; /* vpkpx */
		case 398u: return 111; /* vpkshss */
		case 270u: return 112; /* vpkshus */
		case 462u: return 113; /* vpkswss */
		case 334u: return 114; /* vpkswus */
		case 14u: return 115; /* vpkuhum */
		case 142u: return 116; /* vpkuhus */
		case 78u: return 117; /* vpkuwum */
		case 206u: return 118; /* vpkuwus */
		case 266u: return 119; /* vrefp */
		case 714u: return 120; /* vrfim */
		case 522u: return 121; /* vrfin */
		case 650u: return 122; /* vrfip */
		case 586u: return 123; /* vrfiz */
		case 4u: return 124; /* vrlb */
		case 68u: return 125; /* vrlh */
		case 132u: return 126; /* vrlw */
		case 330u: return 127; /* vrsqrtefp */
		case 452u: return 129; /* vsl */
		case 260u: return 130; /* vslb */
		case 324u: return 132; /* vslh */
		case 1036u: return 133; /* vslo */
		case 388u: return 134; /* vslw */
		case 524u: return 135; /* vspltb */
		case 588u: return 136; /* vsplth */
		case 780u: return 137; /* vspltisb */
		case 844u: return 138; /* vspltish */
		case 908u: return 139; /* vspltisw */
		case 652u: return 140; /* vspltw */
		case 708u: return 141; /* vsr */
		case 772u: return 142; /* vsrab */
		case 836u: return 143; /* vsrah */
		case 900u: return 144; /* vsraw */
		case 516u: return 145; /* vsrb */
		case 580u: return 146; /* vsrh */
		case 1100u: return 147; /* vsro */
		case 644u: return 148; /* vsrw */
		case 1408u: return 149; /* vsubcuw */
		case 74u: return 150; /* vsubfp */
		case 1792u: return 151; /* vsubsbs */
		case 1856u: return 152; /* vsubshs */
		case 1920u: return 153; /* vsubsws */
		case 1024u: return 154; /* vsububm */
		case 1536u: return 155; /* vsububs */
		case 1088u: return 156; /* vsubuhm */
		case 1600u: return 157; /* vsubuhs */
		case 1152u: return 158; /* vsubuwm */
		case 1664u: return 159; /* vsubuws */
		case 1928u: return 160; /* vsumsws */
		case 1672u: return 161; /* vsum2sws */
		case 1800u: return 162; /* vsum4sbs */
		case 1608u: return 163; /* vsum4shs */
		case 1544u: return 164; /* vsum4ubs */
		case 846u: return 165; /* vupkhpx */
		case 526u: return 166; /* vupkhsb */
		case 590u: return 167; /* vupkhsh */
		case 974u: return 168; /* vupklpx */
		case 654u: return 169; /* vupklsb */
		case 718u: return 170; /* vupklsh */
		case 1220u: return 171; /* vxor */
		default: return -2;
		}
	}
	if (primary == 31u) {
		if ((opcode & 1u) != 0u)
			return -1;
		switch ((opcode >> 1) & 0x3ffu) {
		case 822u: return 0; /* dss */
		case 342u: return 1; /* dst */
		case 374u: return 2; /* dstst */
		case 7u: return 3; /* lvebx */
		case 39u: return 4; /* lvehx */
		case 71u: return 5; /* lvewx */
		case 6u: return 6; /* lvsl */
		case 38u: return 7; /* lvsr */
		case 103u: return 8; /* lvx */
		case 359u: return 9; /* lvxl */
		case 135u: return 12; /* stvebx */
		case 167u: return 13; /* stvehx */
		case 199u: return 14; /* stvewx */
		case 231u: return 15; /* stvx */
		case 487u: return 16; /* stvxl */
		default: return -1;
		}
	}
	return -1;
}

static inline void ns_altivec_fallback_census_reset(struct NsAltivecFallbackCensus *c)
{
	memset(c, 0, sizeof(*c));
}

static inline int ns_altivec_fallback_census_note(struct NsAltivecFallbackCensus *c,
                                                  uint32_t opcode, uint32_t pc)
{
	c->total_bridge_insns++;
	const int idx = ns_altivec_fallback_classify(opcode);
	if (idx >= 0) {
		const struct NsAltivecFormDesc *table = ns_altivec_form_table();
		c->total_altivec_fallbacks++;
		c->by_route[table[idx].route]++;
		if (c->form_hits[idx] == 0)
			c->form_first_pc[idx] = pc;
		c->form_hits[idx]++;
		return idx;
	}
	if (idx == -2) {
		if (c->unknown_op4_hits == 0) {
			c->first_unknown_op4 = opcode;
			c->first_unknown_pc = pc;
		}
		c->unknown_op4_hits++;
	}
	return idx;
}

static inline void ns_altivec_fallback_census_dump(
	const struct NsAltivecFallbackCensus *c, FILE *out,
	const char *phase, uint64_t epoch,
	uint64_t cpu_ns, int cpu_time_valid,
	uint64_t ri_instructions, int ri_valid,
	unsigned top_n)
{
	if (!c || !out)
		return;
	if (!phase || !*phase)
		phase = "unknown";
	uint16_t order[NS_ALTIVEC_FORM_COUNT];
	unsigned distinct = 0;
	for (unsigned i = 0; i < NS_ALTIVEC_FORM_COUNT; i++) {
		if (c->form_hits[i] > 0)
			order[distinct++] = (uint16_t)i;
	}
	/* Insertion sort descending by hits, tie-break ascending by form index (zero heap). */
	for (unsigned i = 1; i < distinct; i++) {
		const uint16_t key = order[i];
		const uint64_t key_hits = c->form_hits[key];
		unsigned j = i;
		while (j > 0 && (c->form_hits[order[j - 1]] < key_hits ||
		                 (c->form_hits[order[j - 1]] == key_hits && order[j - 1] > key))) {
			order[j] = order[j - 1];
			j--;
		}
		order[j] = key;
	}

	fprintf(out,
	        "[ALTIVEC-CENSUS] phase=%s epoch=%llu bridge_total=%llu altivec_total=%llu"
	        " explicit=%llu implicit=%llu native_forced=%llu unknown_op4=%llu"
	        " distinct_forms=%u cpu_ns=%llu cpu_time_valid=%d"
	        " ri_instructions=%llu ri_valid=%d\n",
	        phase,
	        (unsigned long long)epoch,
	        (unsigned long long)c->total_bridge_insns,
	        (unsigned long long)c->total_altivec_fallbacks,
	        (unsigned long long)c->by_route[NS_ALTIVEC_ROUTE_EXPLICIT],
	        (unsigned long long)c->by_route[NS_ALTIVEC_ROUTE_IMPLICIT],
	        (unsigned long long)c->by_route[NS_ALTIVEC_ROUTE_NATIVE_FORCED],
	        (unsigned long long)c->unknown_op4_hits,
	        distinct,
	        (unsigned long long)cpu_ns,
	        cpu_time_valid ? 1 : 0,
	        (unsigned long long)ri_instructions,
	        ri_valid ? 1 : 0);

	const struct NsAltivecFormDesc *table = ns_altivec_form_table();
	const unsigned limit = (top_n == 0 || top_n > distinct) ? distinct : top_n;
	for (unsigned r = 0; r < limit; r++) {
		const uint16_t idx = order[r];
		const uint64_t hits = c->form_hits[idx];
		const double pct_av = c->total_altivec_fallbacks > 0
			? (100.0 * (double)hits / (double)c->total_altivec_fallbacks)
			: 0.0;
		const double pct_br = c->total_bridge_insns > 0
			? (100.0 * (double)hits / (double)c->total_bridge_insns)
			: 0.0;
		fprintf(out,
		        "[ALTIVEC-CENSUS] top rank=%u form=%s route=%s encoding=%u/%u"
		        " hits=%llu pct_altivec=%.2f pct_bridge=%.2f first_pc=%08x\n",
		        r + 1u,
		        table[idx].name,
		        ns_altivec_route_name(table[idx].route),
		        (unsigned)table[idx].primary,
		        (unsigned)table[idx].xo,
		        (unsigned long long)hits,
		        pct_av,
		        pct_br,
		        c->form_first_pc[idx]);
	}
	if (c->unknown_op4_hits > 0) {
		fprintf(out,
		        "[ALTIVEC-CENSUS] unknown_op4 hits=%llu first_op=%08x first_pc=%08x\n",
		        (unsigned long long)c->unknown_op4_hits,
		        c->first_unknown_op4,
		        c->first_unknown_pc);
	}
	fflush(out);
}

#endif /* NEWSHEEP_NS_ALTIVEC_FALLBACK_CENSUS_H */
