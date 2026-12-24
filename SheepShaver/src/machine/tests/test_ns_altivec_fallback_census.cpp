// test_ns_altivec_fallback_census.cpp -- offline unit tests for #3239
// NS_ALTIVEC_FALLBACK_CENSUS (ns_altivec_fallback_census.h).

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <fstream>
#include <sstream>

#include "../../include/ns_altivec_fallback_census.h"

static uint32_t encode_form(const struct NsAltivecFormDesc &d)
{
	if (d.primary == 31u)
		return (31u << 26) | ((uint32_t)d.xo << 1);
	if (d.kind == NS_ALTIVEC_KIND_VA)
		return (4u << 26) | (1u << 21) | (2u << 16) | (3u << 11) | (4u << 6) | (uint32_t)d.xo;
	return (4u << 26) | (1u << 21) | (2u << 16) | (3u << 11) | (uint32_t)d.xo;
}

static int find_form_index(const char *name)
{
	const struct NsAltivecFormDesc *t = ns_altivec_form_table();
	for (unsigned i = 0; i < NS_ALTIVEC_FORM_COUNT; i++) {
		if (strcmp(t[i].name, name) == 0)
			return (int)i;
	}
	return -1;
}

static std::string capture_dump(const struct NsAltivecFallbackCensus *c,
                                const char *phase, uint64_t epoch,
                                uint64_t cpu_ns, int cpu_valid,
                                uint64_t ri_insns, int ri_valid,
                                unsigned top_n)
{
	FILE *f = tmpfile();
	assert(f != NULL);
	ns_altivec_fallback_census_dump(c, f, phase, epoch, cpu_ns, cpu_valid,
	                                ri_insns, ri_valid, top_n);
	rewind(f);
	std::string out;
	char buf[512];
	while (fgets(buf, sizeof(buf), f) != NULL)
		out += buf;
	fclose(f);
	return out;
}

static void test_inventory_completeness_and_routes()
{
	const struct NsAltivecFormDesc *t = ns_altivec_form_table();
	unsigned by_route[NS_ALTIVEC_ROUTE_COUNT] = {0, 0, 0};
	for (unsigned i = 0; i < NS_ALTIVEC_FORM_COUNT; i++) {
		assert(t[i].name != NULL && t[i].name[0] != '\0');
		assert(t[i].route < NS_ALTIVEC_ROUTE_COUNT);
		by_route[t[i].route]++;
		const uint32_t op = encode_form(t[i]);
		const int got = ns_altivec_fallback_classify(op);
		assert(got == (int)i);
	}
	/* Keep the route totals in the NS_ALTIVEC_FALLBACK_CENSUS index in sync. */
	assert(NS_ALTIVEC_FORM_COUNT == 172);
	assert(by_route[NS_ALTIVEC_ROUTE_EXPLICIT] == 36);
	assert(by_route[NS_ALTIVEC_ROUTE_IMPLICIT] == 24);
	assert(by_route[NS_ALTIVEC_ROUTE_NATIVE_FORCED] == 112);
}

static void test_route_classification_and_vxr_record_split()
{
	const struct NsAltivecFormDesc *t = ns_altivec_form_table();

	const int i_vnmsubfp = find_form_index("vnmsubfp");
	assert(i_vnmsubfp >= 0 && t[i_vnmsubfp].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	const int i_vcmpgtfp = find_form_index("vcmpgtfp");
	assert(i_vcmpgtfp >= 0 && t[i_vcmpgtfp].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	const int i_vcmpgtfp_rc = find_form_index("vcmpgtfp.");
	assert(i_vcmpgtfp_rc >= 0 && t[i_vcmpgtfp_rc].route == NS_ALTIVEC_ROUTE_IMPLICIT);
	const int i_vrsqrtefp = find_form_index("vrsqrtefp");
	assert(i_vrsqrtefp >= 0 && t[i_vrsqrtefp].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);

	for (const char *name : {"vaddshs", "vsubshs", "vmhraddshs"}) {
		const int i = find_form_index(name);
		assert(i >= 0 && t[i].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	}

	/* Explicit fallbacks */
	const int i_vaddubs = find_form_index("vaddubs");
	const int i_vpkshus = find_form_index("vpkshus");
	const int i_vsum2sws = find_form_index("vsum2sws");
	const int i_vsum4sbs = find_form_index("vsum4sbs");
	const int i_vsum4shs = find_form_index("vsum4shs");
	const int i_mfvscr = find_form_index("mfvscr");
	assert(i_vaddubs >= 0 && t[i_vaddubs].route == NS_ALTIVEC_ROUTE_EXPLICIT);
	assert(i_vpkshus >= 0 && t[i_vpkshus].route == NS_ALTIVEC_ROUTE_EXPLICIT);
	assert(i_vsum2sws >= 0 && t[i_vsum2sws].route == NS_ALTIVEC_ROUTE_EXPLICIT);
	assert(i_vsum4sbs >= 0 && t[i_vsum4sbs].route == NS_ALTIVEC_ROUTE_EXPLICIT);
	assert(i_vsum4shs >= 0 && t[i_vsum4shs].route == NS_ALTIVEC_ROUTE_EXPLICIT);
	assert(i_mfvscr >= 0 && t[i_mfvscr].route == NS_ALTIVEC_ROUTE_EXPLICIT);

	/* Implicit fallbacks */
	const int i_vavgub = find_form_index("vavgub");
	const int i_vupkhsb = find_form_index("vupkhsb");
	const int i_vmsumuhs = find_form_index("vmsumuhs");
	assert(i_vavgub >= 0 && t[i_vavgub].route == NS_ALTIVEC_ROUTE_IMPLICIT);
	assert(i_vupkhsb >= 0 && t[i_vupkhsb].route == NS_ALTIVEC_ROUTE_IMPLICIT);
	assert(i_vmsumuhs >= 0 && t[i_vmsumuhs].route == NS_ALTIVEC_ROUTE_IMPLICIT);

	/* Native / pinned / hint forced onto bridge */
	const int i_lvx = find_form_index("lvx");
	const int i_stvx = find_form_index("stvx");
	const int i_lvebx = find_form_index("lvebx");
	const int i_lvehx = find_form_index("lvehx");
	const int i_lvewx = find_form_index("lvewx");
	const int i_stvebx = find_form_index("stvebx");
	const int i_stvehx = find_form_index("stvehx");
	const int i_stvewx = find_form_index("stvewx");
	const int i_vcfsx = find_form_index("vcfsx");
	const int i_vcfux = find_form_index("vcfux");
	const int i_vctsxs = find_form_index("vctsxs");
	const int i_vctuxs = find_form_index("vctuxs");
	const int i_vaddfp = find_form_index("vaddfp");
	const int i_vsubfp = find_form_index("vsubfp");
	const int i_vmaddfp = find_form_index("vmaddfp");
	const int i_vmaxfp = find_form_index("vmaxfp");
	const int i_vminfp = find_form_index("vminfp");
	const int i_vcmpgefp = find_form_index("vcmpgefp");
	const int i_vperm = find_form_index("vperm");
	const int i_dst = find_form_index("dst");
	const int i_vsum4ubs = find_form_index("vsum4ubs");
	const int i_vsumsws = find_form_index("vsumsws");
	assert(i_lvx >= 0 && t[i_lvx].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_stvx >= 0 && t[i_stvx].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_lvebx >= 0 && t[i_lvebx].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_lvehx >= 0 && t[i_lvehx].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_lvewx >= 0 && t[i_lvewx].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_stvebx >= 0 && t[i_stvebx].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_stvehx >= 0 && t[i_stvehx].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_stvewx >= 0 && t[i_stvewx].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vcfsx >= 0 && t[i_vcfsx].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vcfux >= 0 && t[i_vcfux].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vctsxs >= 0 && t[i_vctsxs].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vctuxs >= 0 && t[i_vctuxs].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vaddfp >= 0 && t[i_vaddfp].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vsubfp >= 0 && t[i_vsubfp].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vmaddfp >= 0 && t[i_vmaddfp].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vmaxfp >= 0 && t[i_vmaxfp].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vminfp >= 0 && t[i_vminfp].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vcmpgefp >= 0 && t[i_vcmpgefp].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vperm >= 0 && t[i_vperm].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_dst >= 0 && t[i_dst].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vsum4ubs >= 0 && t[i_vsum4ubs].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_vsumsws >= 0 && t[i_vsumsws].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);

	/* VXR record vs non-record split */
	const int i_eq_ub = find_form_index("vcmpequb");
	const int i_eq_ub_rc = find_form_index("vcmpequb.");
	const int i_eq_uw_rc = find_form_index("vcmpequw.");
	const int i_eq_fp = find_form_index("vcmpeqfp");
	const int i_eq_fp_rc = find_form_index("vcmpeqfp.");
	assert(i_eq_ub >= 0 && i_eq_ub_rc >= 0 && i_eq_ub != i_eq_ub_rc);
	assert(t[i_eq_ub].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(t[i_eq_ub_rc].route == NS_ALTIVEC_ROUTE_IMPLICIT);
	assert(i_eq_uw_rc >= 0 && t[i_eq_uw_rc].route == NS_ALTIVEC_ROUTE_NATIVE_FORCED);
	assert(i_eq_fp >= 0 && t[i_eq_fp].route == NS_ALTIVEC_ROUTE_EXPLICIT);
	assert(i_eq_fp_rc >= 0 && t[i_eq_fp_rc].route == NS_ALTIVEC_ROUTE_IMPLICIT);

	/* Non-AltiVec opcodes return -1 */
	assert(ns_altivec_fallback_classify(0x60000000u) == -1); /* nop (ori) */
	assert(ns_altivec_fallback_classify(0x4e800020u) == -1); /* blr */
	assert(ns_altivec_fallback_classify((31u << 26) | (23u << 1)) == -1); /* lwzx */
	assert(ns_altivec_fallback_classify((31u << 26) | (103u << 1) | 1u) == -1); /* lvx with Rc=1 invalid */

	/* Unrecognized primary-4 opcodes return -2 */
	assert(ns_altivec_fallback_classify((4u << 26) | 35u) == -2);  /* unused VA XO 35 */
	assert(ns_altivec_fallback_classify((4u << 26) | 2047u) == -2); /* unused VX XO */
}

static void test_counting_sorting_and_dump_format()
{
	struct NsAltivecFallbackCensus c;
	ns_altivec_fallback_census_reset(&c);

	/* Empty census prints summary only, no top or unknown_op4 lines */
	const std::string empty = capture_dump(&c, "ready", 0, 12345, 1, 9999, 1, 32);
	assert(empty.find("[ALTIVEC-CENSUS] phase=ready epoch=0 bridge_total=0 altivec_total=0"
	                  " explicit=0 implicit=0 native_forced=0 unknown_op4=0 distinct_forms=0"
	                  " cpu_ns=12345 cpu_time_valid=1 ri_instructions=9999 ri_valid=1\n") != std::string::npos);
	assert(empty.find("[ALTIVEC-CENSUS] top") == std::string::npos);
	assert(empty.find("[ALTIVEC-CENSUS] unknown_op4") == std::string::npos);

	const struct NsAltivecFormDesc *t = ns_altivec_form_table();
	const uint32_t op_vaddubs = encode_form(t[find_form_index("vaddubs")]);
	const uint32_t op_vavgub  = encode_form(t[find_form_index("vavgub")]);
	const uint32_t op_lvx     = encode_form(t[find_form_index("lvx")]);
	const uint32_t op_nop     = 0x60000000u;
	const uint32_t op_bad4    = (4u << 26) | 35u;

	/* 2 non-vector bridge ops, 5 vaddubs (explicit), 3 vavgub (implicit), 1 lvx (native-forced), 2 unknown op4 */
	ns_altivec_fallback_census_note(&c, op_nop, 0x1000u);
	ns_altivec_fallback_census_note(&c, op_nop, 0x1004u);
	for (unsigned k = 0; k < 5; k++)
		ns_altivec_fallback_census_note(&c, op_vaddubs, 0x2000u + k * 4u);
	for (unsigned k = 0; k < 3; k++)
		ns_altivec_fallback_census_note(&c, op_vavgub, 0x3000u + k * 4u);
	ns_altivec_fallback_census_note(&c, op_lvx, 0x500f5108u);
	ns_altivec_fallback_census_note(&c, op_bad4, 0x4000u);
	ns_altivec_fallback_census_note(&c, op_bad4, 0x4004u);

	assert(c.total_bridge_insns == 13);
	assert(c.total_altivec_fallbacks == 9);
	assert(c.by_route[NS_ALTIVEC_ROUTE_EXPLICIT] == 5);
	assert(c.by_route[NS_ALTIVEC_ROUTE_IMPLICIT] == 3);
	assert(c.by_route[NS_ALTIVEC_ROUTE_NATIVE_FORCED] == 1);
	assert(c.unknown_op4_hits == 2);
	assert(c.first_unknown_op4 == op_bad4);
	assert(c.first_unknown_pc == 0x4000u);
	assert(c.form_first_pc[find_form_index("vaddubs")] == 0x2000u);
	assert(c.form_first_pc[find_form_index("vavgub")] == 0x3000u);
	assert(c.form_first_pc[find_form_index("lvx")] == 0x500f5108u);

	/* Full dump verifies descending sort order and unknown_op4 receipt */
	const std::string full = capture_dump(&c, "exit", 7, 500000, 1, 1000000, 1, 32);
	assert(full.find("[ALTIVEC-CENSUS] phase=exit epoch=7 bridge_total=13 altivec_total=9"
	                 " explicit=5 implicit=3 native_forced=1 unknown_op4=2 distinct_forms=3") != std::string::npos);
	const size_t p1 = full.find("top rank=1 form=vaddubs route=explicit encoding=4/512 hits=5");
	const size_t p2 = full.find("top rank=2 form=vavgub route=implicit encoding=4/1026 hits=3");
	const size_t p3 = full.find("top rank=3 form=lvx route=native-forced encoding=31/103 hits=1");
	assert(p1 != std::string::npos && p2 != std::string::npos && p3 != std::string::npos);
	assert(p1 < p2 && p2 < p3);
	assert(full.find("first_pc=00002000") != std::string::npos);
	assert(full.find("first_pc=500f5108") != std::string::npos);
	assert(full.find("[ALTIVEC-CENSUS] unknown_op4 hits=2 first_op=10000023 first_pc=00004000\n") != std::string::npos);

	/* top_n cap bounds emitted top lines */
	const std::string capped = capture_dump(&c, "profile-stop", 1, 0, 0, 0, 0, 2);
	assert(capped.find("top rank=1 form=vaddubs") != std::string::npos);
	assert(capped.find("top rank=2 form=vavgub") != std::string::npos);
	assert(capped.find("top rank=3 ") == std::string::npos);
}

static void test_production_wiring()
{
	std::ifstream f("../kpx_cpu/src/cpu/ppc/ppc-cpu.cpp");
	if (!f.good())
		f.open("SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp");
	assert(f.good());
	std::ostringstream ss;
	ss << f.rdbuf();
	const std::string src = ss.str();

	assert(src.find("ns_altivec_fallback_census.h") != std::string::npos);
	assert(src.find("getenv(\"NS_ALTIVEC_FALLBACK_CENSUS\")") != std::string::npos);
	assert(src.find("NS_EXIT_DUMP(exit_dump_cb)") != std::string::npos);
	assert(src.find("ns_altivec_census::ns_altivec_fallback_record(opcode, pc_val)") != std::string::npos);
}

int main()
{
	test_inventory_completeness_and_routes();
	test_route_classification_and_vxr_record_split();
	test_counting_sorting_and_dump_format();
	test_production_wiring();
	printf("test_ns_altivec_fallback_census: ALL PASS\n");
	return 0;
}
