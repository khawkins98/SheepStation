/* #1621 S1a: offline test of SheepShaver/src/include/s1_lowmem_view.h -- the
 * per-access view rule, the fetch-cache and chain rules, the alias arithmetic,
 * the low-map fail-stop and the interlock.  Driven (and mutated) by
 * tools/test_s1_lowmem_core.py.  Exit 0 = every check passed. */
#include "s1_lowmem_view.h"
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static void test_views(void)
{
	using namespace s1;
	CHECK(data_view(0u, MSR_DR) == 1);
	CHECK(data_view(0u, 0u) == 0);
	CHECK(data_view(0x00bfffffu, MSR_DR) == 1);
	CHECK(data_view(0x00c00000u, MSR_DR) == -1);
	CHECK(data_view(0x00c00000u, 0u) == -1);
	CHECK(data_view(0x68000000u, MSR_DR) == -1);
	/* DR, not IR, keys data; IR, not DR, keys fetch. */
	CHECK(data_view(0x1000u, MSR_IR) == 0);
	CHECK(fetch_view(0x1000u, MSR_DR) == 0);
	CHECK(fetch_view(0x1000u, MSR_IR) == 1);
	CHECK(fetch_view(0x00c00000u, MSR_IR) == -1);
	CHECK(fetch_bypasses_cache(0x300u, 0u));          /* a PPC vector, real mode */
	CHECK(!fetch_bypasses_cache(0x300u, MSR_IR));
	CHECK(!fetch_bypasses_cache(0x00c00000u, 0u));    /* not S1's range */
	CHECK(chain_forbidden(0x00f10000u, 0x00001000u)); /* NK block into low: forbidden */
	CHECK(!chain_forbidden(0x00002000u, 0x00001000u));/* low block into low: allowed */
	CHECK(!chain_forbidden(0x00f10000u, 0x00c00000u));
	/* #1621 S3 PR1: a translated low frame is servable only where the host's
	 * static view names the same bytes. */
	CHECK(xlate_low_consistent(0x1000u, 0x1000u, false));       /* Trampoline BAT identity */
	CHECK(!xlate_low_consistent(0x1000u, 0x5000u, false));      /* shifted before the alias */
	CHECK(xlate_low_consistent(0x1000u, 0x5000u, true));
	CHECK(!xlate_low_consistent(0x1000u, 0x1000u, true));       /* identity after the alias */
	CHECK(xlate_low_consistent(0x00bfbffcu, 0x00bffffcu, true));/* last shifted word */
	CHECK(!xlate_low_consistent(0x00bfbffcu, 0x00bfbffcu, true));
	CHECK(xlate_low_consistent(0x00bfc000u, 0x00e58000u, true));/* tail: host side fail-stops */
	CHECK(!xlate_low_consistent(0x00bfc000u, 0x00e58000u, false));
	CHECK(xlate_low_consistent(0x00c00000u, 0x00f5c000u, false));/* outside the range */
	CHECK(xlate_low_consistent(0x00c00000u, 0x00f5c000u, true));
	CHECK(alias_pa(0u) == 0x4000u);
	CHECK(alias_pa(0x2804u) == 0x6804u);
	CHECK(alias_pa(0x00bfbffcu) == 0x00bffffcu);
	CHECK(alias_pa(0x00bfc000u) == TAIL);
	CHECK(alias_pa(0x00bfffffu) == TAIL);
	CHECK(alias_pa(0x00c00000u) == 0x00c00000u);
}

/* A fake guest map: the page list maps low pages at +0x4000 unless told
 * otherwise; translate() reports a PTE for a chosen page. */
struct FakeMap {
	uint32_t moved_page, moved_frame;
	uint32_t nonres_page;
	uint32_t pte_page, pte_pa;
	uint32_t bat_page, bat_pa;
	bool undecidable;
	uint32_t uncovered_from;
	unsigned pagelist_calls;
};
static int fake_pagelist(void *ctx, uint32_t page, uint32_t *frame)
{
	FakeMap *m = (FakeMap *)ctx;
	++m->pagelist_calls;
	if (m->undecidable) return s1::PL_UNDECIDABLE;
	if (m->uncovered_from && page >= m->uncovered_from) return s1::PL_UNCOVERED;
	if (page == m->nonres_page) return s1::PL_NONRESIDENT;
	if (page == m->moved_page) { *frame = m->moved_frame; return s1::PL_FRAME; }
	if (page >= s1::TAIL_LO) { *frame = page + 0x25c000u; return s1::PL_FRAME; }
	*frame = page + 0x4000u;
	return s1::PL_FRAME;
}
static int fake_translate(void *ctx, uint32_t page, uint32_t *pa)
{
	FakeMap *m = (FakeMap *)ctx;
	if (page == m->pte_page) { *pa = m->pte_pa; return s1::XL_PTE; }
	if (page == m->bat_page) { *pa = m->bat_pa; return s1::XL_BAT; }
	return s1::XL_NONE;
}
static FakeMap fresh(void)
{
	FakeMap m;
	memset(&m, 0, sizeof m);
	m.moved_page = m.nonres_page = m.pte_page = m.bat_page = 0xffffffffu;
	return m;
}

static void test_verify(void)
{
	using namespace s1;
	FakeMap m = fresh();
	LowMapProbe p = { fake_pagelist, fake_translate, &m };
	VerifyReport r = verify_low_map(p);
	CHECK(r.result == VERIFY_PASS);
	CHECK(r.pages == SHIFT_END / PAGE && r.pl_frames == r.pages);
	CHECK(r.tail_state[0] == PL_FRAME && r.tail_frame[0] == TAIL_LO + 0x25c000u);
	CHECK(!verify_fail_stops(r.result));
	/* An agreeing PTE and BAT are counted, not failed. */
	m = fresh(); m.pte_page = 0x5000u; m.pte_pa = 0x9123u; m.bat_page = 0x6000u; m.bat_pa = 0xa000u;
	r = verify_low_map(p);
	CHECK(r.result == VERIFY_PASS && r.pte_agree == 1 && r.bat_agree == 1);
	/* A page moved by the list. */
	m = fresh(); m.moved_page = 0x00300000u; m.moved_frame = 0x07000000u;
	r = verify_low_map(p);
	CHECK(r.result == VERIFY_MOVED && r.bad_page == 0x00300000u && r.bad_frame == 0x07000000u);
	CHECK(verify_fail_stops(r.result));
	/* The last shifted page is checked (off-by-one at SHIFT_END). */
	m = fresh(); m.moved_page = SHIFT_END - PAGE; m.moved_frame = 0x1000u;
	CHECK(verify_low_map(p).result == VERIFY_MOVED);
	/* Page 0 is checked. */
	m = fresh(); m.moved_page = 0u; m.moved_frame = 0u;
	CHECK(verify_low_map(p).result == VERIFY_MOVED);
	/* A page paged out. */
	m = fresh(); m.nonres_page = 0x00012000u;
	r = verify_low_map(p);
	CHECK(r.result == VERIFY_NONRESIDENT && r.bad_page == 0x00012000u && verify_fail_stops(r.result));
	/* A PTE that maps a low page elsewhere, even though the list agrees. */
	m = fresh(); m.pte_page = 0x00084000u; m.pte_pa = 0x00084000u;
	r = verify_low_map(p);
	CHECK(r.result == VERIFY_XLATE_MOVED && r.bad_src == XL_PTE && r.bad_frame == 0x00084000u);
	/* An identity BAT over low memory is a move too. */
	m = fresh(); m.bat_page = 0x00001000u; m.bat_pa = 0x00001000u;
	CHECK(verify_low_map(p).result == VERIFY_XLATE_MOVED);
	/* An unreadable list is not a failure, only not ready. */
	m = fresh(); m.undecidable = true;
	r = verify_low_map(p);
	CHECK(r.result == VERIFY_NOT_READY && !verify_fail_stops(r.result));
	/* A list too short to reach low memory is. */
	m = fresh(); m.uncovered_from = 0x00100000u;
	r = verify_low_map(p);
	CHECK(r.result == VERIFY_UNCOVERED && r.bad_page == 0x00100000u && verify_fail_stops(r.result));
	/* The tail is information only: a tail page anywhere passes. */
	m = fresh(); m.moved_page = TAIL_LO; m.moved_frame = 0x12340000u;
	CHECK(verify_low_map(p).result == VERIFY_PASS);
	CHECK(strcmp(verify_name(VERIFY_XLATE_MOVED), "XLATE-MOVED") == 0);
}

static void test_interlock(void)
{
	using namespace s1;
	LaneRow ok[] = { {"interp-data", LANE_TRANSLATES, ""}, {"ijit-fetch", LANE_NOT_RUNNING, ""},
	                 {"host-phys", LANE_PHYSICAL, ""}, {"nk-split", LANE_DISJOINT, ""},
	                 {"isi", LANE_WALKS, ""} };
	int first = 99;
	CHECK(interlock_admits(ok, 5, &first) && first == -1);
	LaneRow bad[] = { {"interp-data", LANE_TRANSLATES, ""}, {"ijit-fetch", LANE_BLOCKS, "A64"} };
	CHECK(!interlock_admits(bad, 2, &first) && first == 1);
	/* An unknown state blocks. */
	LaneRow odd[] = { {"x", LANE_STATES, ""} };
	CHECK(!interlock_admits(odd, 1, &first) && first == 0);
	/* An empty list abstains. */
	CHECK(!interlock_admits(ok, 0, &first));
	CHECK(range_disjoint(0x00eff000u, 0x00101000u));
	CHECK(range_disjoint(0u, 0u));
	CHECK(!range_disjoint(0x00bff000u, 0x1000u));
	CHECK(!range_disjoint(0u, 0x1000u));
	CHECK(strcmp(lane_state_name(LANE_BLOCKS), "BLOCKS") == 0);
}

int main(void)
{
	test_views();
	test_verify();
	test_interlock();
	if (g_fail)
		return 1;
	printf("s1-lowmem-core: all checks passed\n");
	return 0;
}
