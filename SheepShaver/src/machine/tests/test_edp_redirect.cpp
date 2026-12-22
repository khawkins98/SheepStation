/* Unit tests for the #1620 T1a one-EmulatorData-page redirect (edp_redirect.cpp).
 * They pin what the four seams and the activation rely on:
 *   - the mapping: only operands wholly inside [0x68fff000,0x69000000) redirect, onto
 *     live_edp + offset; nothing redirects before activation; 68ffe/68ffc/68ffd and the
 *     5ffff alias never redirect; a page-end straddle is refused and flagged;
 *   - the hot-path filter used by the C seams agrees with the pure mapping on every edge;
 *   - the JIT tail's base arithmetic (base + ea == host(live) + offset) for every offset;
 *   - the seed rule: live non-zero wins, live zero takes forge, word (not byte) granular,
 *     conflicts recorded, CB-region seeds counted;
 *   - the refusal list catches NS_M18_EDP_PROPAGATE and friends, and NS_M18_LIVE_KDP=0;
 *   - the exit report prints NON-MEASUREMENT when armed but never activated. */
#include "edp_redirect.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <unistd.h>
#include "host_mapping_probe.h"

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static uint32_t get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static std::string report_text()
{
	FILE *f = tmpfile();
	assert(f);
	unsigned lines = ns_edp_redirect_report(f);
	assert(lines > 0);
	long n = ftell(f);
	rewind(f);
	std::string s((size_t)n, '\0');
	size_t got = fread(&s[0], 1, (size_t)n, f);
	assert(got == (size_t)n);
	fclose(f);
	return s;
}

static bool has(const std::string &s, const char *needle)
{
	if (s.find(needle) != std::string::npos) return true;
	fprintf(stderr, "MISSING: %s\n--- report ---\n%s\n", needle, s.c_str());
	return false;
}

static void test_mapping()
{
	const uint32_t live = 0x0fdff000u;
	uint32_t pa = 0;
	int straddle = -1;
	/* Inactive: nothing maps, even the page base. */
	assert(!ns_edp_redirect_map(0, 0x68fff000u, 4, &pa, &straddle) && straddle == 0);
	/* Page edges. */
	assert(ns_edp_redirect_map(live, 0x68fff000u, 4, &pa, &straddle) && pa == 0x0fdff000u);
	assert(ns_edp_redirect_map(live, 0x68fff070u, 2, &pa, &straddle) && pa == 0x0fdff070u);
	assert(ns_edp_redirect_map(live, 0x68fff15cu, 4, &pa, &straddle) && pa == 0x0fdff15cu);
	assert(ns_edp_redirect_map(live, 0x68fffffcu, 4, &pa, &straddle) && pa == 0x0fdffffcu);
	assert(ns_edp_redirect_map(live, 0x68ffffffu, 1, &pa, &straddle) && pa == 0x0fdfffffu);
	assert(ns_edp_redirect_map(live, 0x68ffffe0u, 32, &pa, &straddle) && pa == 0x0fdfffe0u);
	/* Width 0 = pointer: the start byte decides. */
	assert(ns_edp_redirect_map(live, 0x68fff000u, 0, &pa, &straddle) && pa == 0x0fdff000u);
	/* Straddles the page end: refused, flagged. */
	assert(!ns_edp_redirect_map(live, 0x68fffffeu, 4, &pa, &straddle) && straddle == 1);
	assert(!ns_edp_redirect_map(live, 0x68fffff0u, 32, &pa, &straddle) && straddle == 1);
	/* Starts below the page (in KDP): not redirected, not a straddle. */
	assert(!ns_edp_redirect_map(live, 0x68fffffeu - 0x1000u, 4, &pa, &straddle) && straddle == 0);
	assert(!ns_edp_redirect_map(live, 0x68ffeffeu, 4, &pa, &straddle) && straddle == 0);
	/* Never redirected: KDP, 68ffc/68ffd, the 5ffff alias, the page above, wrap. */
	const uint32_t never[] = { 0x68ffe000u, 0x68ffefd0u, 0x68ffc000u, 0x68ffd000u,
	                           0x5ffff000u, 0x5ffff070u, 0x69000000u, 0x00000000u,
	                           0x0fdff000u, 0xfffff000u };
	for (unsigned i = 0; i < sizeof(never) / sizeof(never[0]); i++)
		assert(!ns_edp_redirect_map(live, never[i], 4, &pa, &straddle) && straddle == 0);
}

static void test_filter_agrees_with_mapping()
{
	ns_edp_redirect_reset_for_test();
	/* Before activation the C-seam filter says -1 for everything. */
	assert(ns_edp_redirect_offset(0x68fff070u, 4) == -1);
	ns_edp_redirect_live_edp = 0x0fdff000u;
	const uint32_t widths[] = { 0, 1, 2, 4, 8, 32 };
	for (uint32_t ea = 0x68ffef00u; ea != 0x69000100u; ea++) {
		for (unsigned w = 0; w < sizeof(widths) / sizeof(widths[0]); w++) {
			uint32_t pa = 0;
			int straddle = 0;
			const int mapped = ns_edp_redirect_map(ns_edp_redirect_live_edp, ea, widths[w],
			                                       &pa, &straddle);
			const int off = ns_edp_redirect_offset(ea, widths[w]);
			if (mapped) {
				assert(off >= 0 && pa == ns_edp_redirect_live_edp + (uint32_t)off);
			} else if (straddle) {
				assert(off == -2);
			} else {
				assert(off == -1);
			}
		}
	}
	ns_edp_redirect_reset_for_test();
}

static void test_jit_base_arithmetic()
{
	/* The W-J tail and the W-B EMU arm compute host = base + (uint64)ea (zero-extended W).
	 * With base = VMBaseDiff + live - 0x68fff000 that must equal VMBaseDiff + live + offset,
	 * the pointer the C seams return. Checked with a realistic NATMEM offset. */
	const uint64_t vm_base_diff = 0x400000000000ull;
	const uint32_t live = 0x0fdff000u;
	const uint64_t base = vm_base_diff + (uint64_t)live - (uint64_t)NS_EDP_REDIRECT_FORGE_EDP;
	for (uint32_t off = 0; off < NS_EDP_REDIRECT_PAGE; off++) {
		const uint64_t ea = (uint64_t)(NS_EDP_REDIRECT_FORGE_EDP + off);
		assert(base + ea == vm_base_diff + live + off);
	}
	/* The emitted range check: d = ea - 0x68fff000 (W), redirect iff d <= 0x1000 - width. */
	for (uint32_t width = 1; width <= 32; width++) {
		for (uint32_t ea = 0x68ffef00u; ea != 0x69000100u; ea++) {
			const uint32_t d = ea - (uint32_t)NS_EDP_REDIRECT_FORGE_EDP;
			const bool emitted_redirects = !(d > (uint32_t)NS_EDP_REDIRECT_PAGE - width);
			const int mapped = ns_edp_redirect_map(live, ea, width, NULL, NULL);
			assert(emitted_redirects == (mapped != 0));
		}
	}
}

static void test_seed_rule()
{
	uint8_t live[NS_EDP_REDIRECT_PAGE], forge[NS_EDP_REDIRECT_PAGE];
	memset(live, 0, sizeof(live));
	memset(forge, 0, sizeof(forge));
	/* Live-owned CB word, forge differs -> conflict, live kept. */
	put_be32(live + 0x184, 0x6806e964u);
	put_be32(forge + 0x184, 0x6806e8b0u);
	/* Live-owned word, forge zero -> kept, no conflict. */
	put_be32(live + 0x15c, 0x6806e8c0u);
	/* Live-owned word, forge equal -> kept, no conflict. */
	put_be32(live + 0x194, 0x68fff000u);
	put_be32(forge + 0x194, 0x68fff000u);
	/* Forge-only words -> seeded (one in the CB region, one host P0 table word). */
	put_be32(forge + 0x140, 0xffffffffu);
	put_be32(forge + 0x800, 0x12345678u);
	/* Partially-zero live word: live 0x00000100 must NOT be spliced with forge bytes. */
	put_be32(live + 0x400, 0x00000100u);
	put_be32(forge + 0x400, 0xabcd0000u);
	NsEdpSeedResult r;
	uint32_t c_off[4], c_live[4], c_forge[4], s_off[8], s_val[8];
	ns_edp_redirect_seed_words(live, forge, &r, 4, c_off, c_live, c_forge, s_off, s_val, 8);
	assert(get_be32(live + 0x184) == 0x6806e964u);
	assert(get_be32(live + 0x15c) == 0x6806e8c0u);
	assert(get_be32(live + 0x194) == 0x68fff000u);
	assert(get_be32(live + 0x140) == 0xffffffffu);
	assert(get_be32(live + 0x800) == 0x12345678u);
	assert(get_be32(live + 0x400) == 0x00000100u);
	assert(r.seeded == 2 && r.seeded_cb == 1);
	assert(r.kept_live == 4);
	assert(r.conflicts == 2);
	assert(c_off[0] == 0x184 && c_live[0] == 0x6806e964u && c_forge[0] == 0x6806e8b0u);
	assert(c_off[1] == 0x400);
	assert(s_off[0] == 0x140 && s_val[0] == 0xffffffffu && s_off[1] == 0x800);
	assert(r.both_zero == NS_EDP_REDIRECT_PAGE / 4 - r.seeded - r.kept_live);
	/* The forge page is never written by the seed. */
	assert(get_be32(forge + 0x184) == 0x6806e8b0u && get_be32(forge + 0x15c) == 0);
	/* Idempotent: a second seed changes nothing and seeds nothing. */
	uint8_t again[NS_EDP_REDIRECT_PAGE];
	memcpy(again, live, sizeof(again));
	ns_edp_redirect_seed_words(live, forge, &r, 0, NULL, NULL, NULL, NULL, NULL, 0);
	assert(r.seeded == 0 && memcmp(again, live, sizeof(again)) == 0);
}

static void test_refusal_list()
{
	unsetenv("NS_M18_EDP_PROPAGATE");
	unsetenv("NS_M18_LIVE_KDP");
	assert(ns_edp_redirect_conflicting_env() == NULL);
	setenv("NS_M18_EDP_PROPAGATE", "0", 1);
	assert(ns_edp_redirect_conflicting_env() == NULL);          /* "0" is off */
	setenv("NS_M18_EDP_PROPAGATE", "1", 1);
	assert(strcmp(ns_edp_redirect_conflicting_env(), "NS_M18_EDP_PROPAGATE") == 0);
	unsetenv("NS_M18_EDP_PROPAGATE");
	setenv("NS_FAULT_HANDOFF_EXC_CB_TO_FORGE", "1", 1);
	assert(strcmp(ns_edp_redirect_conflicting_env(), "NS_FAULT_HANDOFF_EXC_CB_TO_FORGE") == 0);
	unsetenv("NS_FAULT_HANDOFF_EXC_CB_TO_FORGE");
	setenv("NS_M18_IPL_MIRROR", "1", 1);
	assert(strcmp(ns_edp_redirect_conflicting_env(), "NS_M18_IPL_MIRROR") == 0);
	/* #1620 T4 override lifts the IPL mirror refusal only, and only for exactly "1". */
	setenv("NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR", "yes", 1);
	assert(strcmp(ns_edp_redirect_conflicting_env(), "NS_M18_IPL_MIRROR") == 0);
	setenv("NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR", "1", 1);
	assert(ns_edp_redirect_conflicting_env() == NULL);
	setenv("NS_M18_EDP_PROPAGATE", "1", 1);
	assert(strcmp(ns_edp_redirect_conflicting_env(), "NS_M18_EDP_PROPAGATE") == 0);
	unsetenv("NS_M18_EDP_PROPAGATE");
	unsetenv("NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR");
	unsetenv("NS_M18_IPL_MIRROR");
	setenv("NS_M18_LIVE_KDP", "1", 1);
	assert(ns_edp_redirect_conflicting_env() == NULL);
	setenv("NS_M18_LIVE_KDP", "0", 1);
	assert(strcmp(ns_edp_redirect_conflicting_env(), "NS_M18_LIVE_KDP=0") == 0);
	unsetenv("NS_M18_LIVE_KDP");
}

static void test_report_and_activation()
{
	ns_edp_redirect_reset_for_test();
	std::string s = report_text();
	assert(has(s, "SUMMARY armed=0"));

	ns_edp_redirect_arm_for_test();
	s = report_text();
	assert(has(s, "activated=0"));
	assert(has(s, "NON-MEASUREMENT, which is NOT a count of 0"));

	uint8_t live[NS_EDP_REDIRECT_PAGE], forge[NS_EDP_REDIRECT_PAGE], emu[NS_EDP_REDIRECT_PAGE];
	memset(live, 0, sizeof(live));
	memset(forge, 0, sizeof(forge));
	memset(emu, 0, sizeof(emu));
	put_be32(live + 0x15c, 0x6806e8c0u);
	put_be32(forge + 0x140, 0xffffffffu);
	ns_edp_redirect_activate(0x0fdff000u, 0x400000000000ull, live, forge, emu, 0);
	assert(ns_edp_redirect_live_edp == 0x0fdff000u);
	assert(ns_edp_redirect_jit_base == 0x400000000000ull + 0x0fdff000ull - 0x68fff000ull);
	assert(get_be32(live + 0x140) == 0xffffffffu);
	/* Second activation is a no-op (one seed only). */
	put_be32(forge + 0x148, 0x11111111u);
	ns_edp_redirect_activate(0x0fdff000u, 0x400000000000ull, live, forge, emu, 1);
	assert(get_be32(live + 0x148) == 0);
	/* forge page written after activation -> witnessed at exit. */
	ns_edp_redirect_count[NS_EDP_REDIRECT_W_D][1] = 7;
	s = report_text();
	assert(has(s, "activated=1 live_edp=0fdff000"));
	assert(has(s, "natmem_words_changed=1"));
	assert(has(s, "emu_words_changed=0"));
	assert(has(s, "+15c=6806e8c0"));
	assert(has(s, "+140=ffffffff"));
	assert(has(s, "post_publish=7"));
	assert(has(s, "COPIER-SKIP republish_memcpy=0"));
	assert(has(s, "END lines="));
	ns_edp_redirect_reset_for_test();
}

static void test_ipl_mirror_override_counters()
{
	ns_edp_redirect_reset_for_test();
	/* Not armed: counts nothing. */
	ns_edp_redirect_note_ipl_mirror(0, NS_EDP_IPL_MIRROR_DEC_LIVE_TO_FORGE, 0x68fff070u, 0x68fff070u);
	ns_edp_redirect_arm_for_test();
	ns_edp_redirect_allow_ipl_mirror = 1;
	/* Before activation: distinct pages -> cross-page copy; equal-skip counted. */
	ns_edp_redirect_note_ipl_mirror(0, NS_EDP_IPL_MIRROR_DEC_LIVE_TO_FORGE, 0x0fdff070u, 0x68fff070u);
	ns_edp_redirect_note_ipl_mirror(0, -1, 0x0fdff070u, 0x68fff070u);
	uint8_t live[NS_EDP_REDIRECT_PAGE], forge[NS_EDP_REDIRECT_PAGE];
	memset(live, 0, sizeof(live));
	memset(forge, 0, sizeof(forge));
	ns_edp_redirect_activate(0x0fdff000u, 0x400000000000ull, live, forge, NULL, 1);
	/* After activation: forge cell resolves onto the live cell -> self-copy. */
	assert(ns_edp_redirect_resolve_cell(0x68fff070u) == 0x0fdff070u);
	ns_edp_redirect_note_ipl_mirror(1, NS_EDP_IPL_MIRROR_EXT_RFI, 0x0fdff070u, 0x68fff070u);
	ns_edp_redirect_note_ipl_mirror(1, -1, 0x0fdff070u, 0x68fff070u);
	std::string s = report_text();
	assert(has(s, "poll=dec_seam visits pre_activation=2 post_activation=0 no_copy(live==forge) pre=1 post=0"));
	assert(has(s, "poll=ext_rfi visits pre_activation=0 post_activation=2 no_copy(live==forge) pre=0 post=1"));
	assert(has(s, "site=dec_live_to_forge pre_activation copies=1 self=0 cross_page=1 | post_activation copies=0"));
	assert(has(s, "site=ext_rfi_live_to_forge pre_activation copies=0 self=0 cross_page=0 | post_activation copies=1 self=1 cross_page=0"));
	ns_edp_redirect_reset_for_test();
}

/* #1621: the exit report must not fault when the live EDP host page is gone by report time
 * (#1620 T10's second SIGSEGV at live_host+0x70 during a crash exit).  The page is mapped
 * for activation (which seeds it), then unmapped, then the report runs. */
static void test_report_survives_unmapped_live_page()
{
	ns_edp_redirect_reset_for_test();
	ns_edp_redirect_arm_for_test();
	const size_t pg = (size_t)getpagesize();
	uint8_t *live = (uint8_t *)mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	uint8_t *forge = (uint8_t *)mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	assert(live != MAP_FAILED && forge != MAP_FAILED);
	assert(ns_host_span_readable((uintptr_t)live, NS_EDP_REDIRECT_PAGE));
	ns_edp_redirect_activate(0x0fdff000u, 0x400000000000ull, live, forge, NULL, 1);
	munmap(live, pg);
	assert(!ns_host_span_readable((uintptr_t)live, NS_EDP_REDIRECT_PAGE));
	std::string s = report_text();
	assert(has(s, "LIVE-AT-EXIT UNMEASURED"));
	assert(s.find("LIVE-AT-EXIT +070=") == std::string::npos);
	assert(has(s, "natmem_words_changed=0"));   /* forge page still mapped: still measured */
	munmap(forge, pg);
	s = report_text();
	assert(has(s, "natmem_words_changed=UNMEASURED"));
	assert(has(s, "END lines="));
	ns_edp_redirect_reset_for_test();
}

static void test_stage6_seed_rule()
{
	uint8_t live[NS_EDP_REDIRECT_PAGE] = {};
	uint8_t forge[NS_EDP_REDIRECT_PAGE] = {};
	const uint32_t offsets[] = {0x6fc, 0x700, 0x704, 0xa54, 0xa58};
	for (uint32_t offset : offsets) {
		put_be32(live + offset, 0x01020304);
		put_be32(forge + offset, 0x10203040);
	}
	put_be32(forge + 0x704, 0);
	NsEdpSeedResult result;
	ns_edp_redirect_seed_words(live, forge, &result, 0, NULL, NULL, NULL, NULL, NULL, 0, true);
	assert(get_be32(live + 0x6fc) == 0x01020304);
	assert(get_be32(live + 0x700) == 0x10203040);
	assert(get_be32(live + 0x704) == 0);
	assert(get_be32(live + 0xa54) == 0x10203040);
	assert(get_be32(live + 0xa58) == 0x01020304);
	assert(result.forge_owned_changes == 3 && result.conflicts == 2);
	ns_edp_redirect_seed_words(live, forge, &result, 0, NULL, NULL, NULL, NULL, NULL, 0, true);
	assert(result.forge_owned_changes == 0);
}

static void test_stage6_generation()
{
	ns_edp_redirect_reset_for_test();
	setenv("NS_M18_IPL_MIRROR", "1", 1);
	setenv("NS_M18_EDP_PROPAGATE", "1", 1);
	assert(!ns_edp_redirect_arm_stage6() && !ns_edp_redirect_armed);
	unsetenv("NS_M18_EDP_PROPAGATE");
	assert(ns_edp_redirect_arm_stage6());
	unsetenv("NS_M18_IPL_MIRROR");
	assert(!ns_edp_redirect_reset_stage6());
	uint8_t live[NS_EDP_REDIRECT_PAGE] = {};
	uint8_t forge[NS_EDP_REDIRECT_PAGE] = {};
	put_be32(forge + 0x700, 0x10203040);
	ns_edp_redirect_activate(0x0fdff000u, 0x400000000000ull, live, forge, NULL, 0);
	assert(get_be32(live + 0x700) == 0x10203040);
	assert(ns_edp_redirect_offset(0x68fff070u, 4) == 0x70);
	assert(ns_edp_redirect_reset_stage6());
	assert(ns_edp_redirect_armed && !ns_edp_redirect_jit_base && !ns_edp_redirect_scalar_base);
	assert(ns_edp_redirect_offset(0x68fff070u, 4) == -1);
	assert(!ns_edp_redirect_reset_stage6());
	ns_edp_redirect_activate(0x0fdef000u, 0x400000000000ull, live, forge, NULL, 0);
	assert(ns_edp_redirect_resolve_cell(0x68fff070u) == 0x0fdef070u);
	ns_edp_redirect_reset_for_test();
}

static void test_stage6_edges()
{
	const uint32_t lo = NS_EDP_REDIRECT_FORGE_EDP;
	const uint32_t hi = lo + NS_EDP_REDIRECT_PAGE;
	for (uint32_t width = 0; width <= UINT8_MAX; ++width) {
		for (uint32_t ea = lo - UINT8_MAX; ea <= hi + UINT8_MAX; ++ea) {
			const bool crossing = (ea < lo && ea + width > lo) ||
			                      (ea < hi && ea + width > hi);
			assert(ns_edp_crosses_edge(ea, width) == crossing);
			assert(ns_edp_crosses_edge_u8(ea, static_cast<uint8_t>(width)) == crossing);
			if (width > 0 && width <= 128) {
				const uint32_t delta = ea - lo;
				const bool jit_crossing = delta > NS_EDP_REDIRECT_PAGE - width &&
				                          delta + width - 1 < NS_EDP_REDIRECT_PAGE + width - 1;
				assert(jit_crossing == crossing);
			}
		}
	}
	assert(!ns_edp_crosses_edge_u8(0xfffffffeu, 4));
	assert(!ns_edp_crosses_edge(lo - 1, 0));
	assert(!ns_edp_crosses_edge(0xfffffffeu, 4));

	ns_edp_redirect_reset_for_test();
	ns_edp_redirect_live_edp = 0x0fdff000u;
	assert(ns_edp_redirect_offset(lo - 2, 4) == -1);
	assert(ns_edp_redirect_offset(hi - 2, 4) == -2);
	assert(ns_edp_redirect_arm_stage6());
	assert(ns_edp_redirect_offset(lo, 4) == 0);
	assert(ns_edp_redirect_offset(hi - 4, 4) == 0xffc);
	assert(ns_edp_redirect_offset(lo - 4, 4) == -1);
	assert(ns_edp_redirect_offset(hi, 4) == -1);
	struct Edge { uint32_t ea, width; };
	const Edge edges[] = {{lo - 2, 4}, {hi - 2, 4}, {lo - 6, 12}, {hi - 6, 12}};
	for (const Edge &edge : edges) {
		const pid_t child = fork();
		assert(child >= 0);
		if (child == 0) {
			const struct rlimit no_core = {0, 0};
			setrlimit(RLIMIT_CORE, &no_core);
			if (edge.width == 4)
				ns_edp_redirect_offset(edge.ea, edge.width);
			else
				ns_edp_stage6_guard_span(edge.ea, edge.width);
			_exit(91);
		}
		int status = 0;
		assert(waitpid(child, &status, 0) == child);
		assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
	}
	assert(ns_edp_redirect_reset_stage6());
	assert(ns_edp_redirect_offset(lo - 2, 4) == -1);
	assert(ns_edp_redirect_offset(hi - 2, 4) == -1);
	ns_edp_redirect_reset_for_test();
}

int main()
{
	test_report_survives_unmapped_live_page();
	test_ipl_mirror_override_counters();
	test_mapping();
	test_filter_agrees_with_mapping();
	test_jit_base_arithmetic();
	test_seed_rule();
	test_stage6_seed_rule();
	test_stage6_generation();
	test_stage6_edges();
	test_refusal_list();
	test_report_and_activation();
	printf("test_edp_redirect: PASS\n");
	return 0;
}
