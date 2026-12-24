/*
 * #2011 NS_M18_RAMTOP_BAND_GUARD: fixture for src/include/ramtop_band_guard.h.
 * Driven by tools/test_ramtop_band_guard.py, which also proves each check can
 * fail by mutating the header.  Prints "all checks passed" and exits 0, or
 * names the first failed check and exits 1.
 */
#include "ramtop_band_guard.h"
#include <cstdio>
#include <cstdlib>

static int g_fail = 0;
#define CHECK(cond, what) do { if (!(cond)) { std::printf("FAIL: %s\n", what); g_fail = 1; } } while (0)

int main()
{
	const uint32_t MB = 0x100000u;
	/* The measured arm: 256 MiB at 0, HTAB at 0x0fe00000, 16 KiB host pages. */
	RtbPlan p = RtbPlanFor(0, 256 * MB, 0x0fe00000u, 0x4000u);
	CHECK(p.valid && p.refusal == RTB_PLAN_OK, "measured arm plans");
	CHECK(p.lo == 0x0fc00000u && p.hi == 0x0fe00000u, "band is [0fc00000,0fe00000)");
	CHECK(p.pages == 128, "128 host pages of 16 KiB");
	CHECK(p.probe_ea == 0x0fcff000u, "probe is 0x0fcff000 (pre-registered)");
	/* 4 KiB host pages. */
	RtbPlan p4 = RtbPlanFor(0, 256 * MB, 0x0fe00000u, 0x1000u);
	CHECK(p4.valid && p4.pages == 512, "4 KiB pages: 512");
	/* HTAB at RAM end is the largest admissible band. */
	RtbPlan pe = RtbPlanFor(0, 256 * MB, 0x10000000u, 0x4000u);
	CHECK(pe.valid && pe.hi == 0x10000000u && pe.pages == 256, "htab at RAM end admitted");
	/* Refusals. */
	CHECK(RtbPlanFor(0, 256 * MB, 0x0fc00000u, 0x4000u).refusal == RTB_PLAN_HTAB_OUTSIDE,
	      "htab at the floor refused");
	CHECK(RtbPlanFor(0, 256 * MB, 0x0fb00000u, 0x4000u).refusal == RTB_PLAN_HTAB_OUTSIDE,
	      "htab below the floor refused");
	CHECK(RtbPlanFor(0, 256 * MB, 0x10004000u, 0x4000u).refusal == RTB_PLAN_HTAB_OUTSIDE,
	      "htab above RAM end refused");
	CHECK(RtbPlanFor(0, 2 * MB, 0x00100000u, 0x4000u).refusal == RTB_PLAN_NO_RAM,
	      "RAM smaller than the band refused");
	CHECK(RtbPlanFor(0, 256 * MB, 0x0fe00000u, 0x3000u).refusal == RTB_PLAN_BAD_HOST_PAGE,
	      "non power-of-two host page refused");
	CHECK(RtbPlanFor(0, 256 * MB, 0x0fe00000u, 0x20000u).refusal == RTB_PLAN_BAD_HOST_PAGE,
	      "128 KiB host page refused");
	CHECK(RtbPlanFor(0, 256 * MB, 0x0fe01000u, 0x4000u).refusal == RTB_PLAN_UNALIGNED,
	      "htab not host-page aligned refused");
	CHECK(RtbPlanFor(0, 256 * MB, 0x0fc04000u, 0x4000u).refusal == RTB_PLAN_NO_PROBE_ROOM,
	      "band too small to hold the probe refused");
	CHECK(RtbPlanFor(0x1000u, 256 * MB, 0x0fe01000u, 0x4000u).refusal == RTB_PLAN_UNALIGNED,
	      "unaligned floor refused");
	CHECK(!RtbPlanFor(0, 256 * MB, 0x0fc00000u, 0x4000u).valid, "refused plan is invalid");

	/* #2596 range plan: the measured second gap at 16 KiB host pages widens
	 * outward to one host page that starts 4 KiB below the gap. */
	RtbPlan g = RtbPlanForRange(0x01181000u, 0x01184000u, 0x4000u, 0x01181000u);
	CHECK(g.valid && g.refusal == RTB_PLAN_OK, "gap2 plans");
	CHECK(g.lo == 0x01180000u && g.hi == 0x01184000u, "gap2 widens to [01180000,01184000)");
	CHECK(g.pages == 1, "gap2 is one 16 KiB host page");
	CHECK(g.probe_ea == 0x01181000u, "gap2 probe is the gap's first word");
	CHECK(RtbPageIndex(g, 0x01183000u) == 0, "the record is in page 0");
	CHECK(RtbPageIndex(g, 0x01184000u) == -1, "the first byte above the gap is outside");
	/* 4 KiB host pages: no widening. */
	RtbPlan g4 = RtbPlanForRange(0x01181000u, 0x01184000u, 0x1000u, 0x01183000u);
	CHECK(g4.valid && g4.lo == 0x01181000u && g4.hi == 0x01184000u && g4.pages == 3,
	      "4 KiB pages: exactly the gap, 3 pages");
	/* An unaligned top edge widens up, never down. */
	RtbPlan gu = RtbPlanForRange(0x01181000u, 0x01184800u, 0x4000u, 0x01184000u);
	CHECK(gu.valid && gu.hi == 0x01188000u && gu.pages == 2, "unaligned top widens upward");
	CHECK(RtbPlanForRange(0x01184000u, 0x01184000u, 0x4000u, 0x01184000u).refusal ==
	      RTB_PLAN_EMPTY_RANGE, "empty range refused");
	CHECK(RtbPlanForRange(0x01181000u, 0x01184000u, 0x3000u, 0x01181000u).refusal ==
	      RTB_PLAN_BAD_HOST_PAGE, "range: bad host page refused");
	CHECK(RtbPlanForRange(0x01181000u, 0x01184000u, 0x4000u, 0x01180ffcu).refusal ==
	      RTB_PLAN_PROBE_OUTSIDE, "probe below the unwidened range refused");
	CHECK(RtbPlanForRange(0x01181000u, 0x01184000u, 0x4000u, 0x01183ffdu).refusal ==
	      RTB_PLAN_PROBE_OUTSIDE, "probe word crossing the top refused");
	CHECK(RtbPlanForRange(0x01181000u, 0x01184000u, 0x4000u, 0x01183ffcu).valid,
	      "probe as the last word admitted");
	CHECK(RtbPlanForRange(0x01181000u, 0x01184000u, 0x4000u, 0x01181002u).refusal ==
	      RTB_PLAN_PROBE_OUTSIDE, "unaligned probe refused");
	CHECK(RtbPlanForRange(0x00000000u, 0x10000000u, 0x1000u, 0x0u).refusal == RTB_PLAN_TOO_LARGE,
	      "range with too many host pages refused");
	CHECK(RtbPlanForRange(0xfffff000u, 0xfffffff0u, 0x4000u, 0xfffff000u).refusal ==
	      RTB_PLAN_TOO_LARGE, "range widening past 4 GiB refused");

	/* Realm coverage. */
	RtbRealmSnap s = {0x00123456u, 0x0fc00c00u, 4u, 1u, RTB_REALM_NATMEM_DIRECT};
	CHECK(RtbRealmCovers(s, 0x0fc00c00u), "realm covers its first byte");
	CHECK(RtbRealmCovers(s, 0x0fc00c03u), "realm covers its last byte");
	CHECK(!RtbRealmCovers(s, 0x0fc00c04u), "realm does not cover past its width");
	CHECK(!RtbRealmCovers(s, 0x0fc00bffu), "realm does not cover below its EA");
	RtbRealmSnap r = s; r.write = 0;
	CHECK(!RtbRealmCovers(r, 0x0fc00c00u), "a read resolution does not name a store");
	RtbRealmSnap k = s; k.kind = 1u;   /* EMU_DIRECT */
	CHECK(!RtbRealmCovers(k, 0x0fc00c00u), "only a NATMEM_DIRECT verdict names ijit-natmem");
	RtbRealmSnap w = s; w.width = 0;
	CHECK(!RtbRealmCovers(w, 0x0fc00c00u), "an empty snapshot covers nothing");

	/* Classification. */
	CHECK(RtbClassify(true, true, true, true) == RTB_LANE_SELFTEST, "self-test wins");
	CHECK(RtbClassify(false, true, true, true) == RTB_LANE_IJIT_NATMEM, "jit + realm = ijit-natmem");
	CHECK(RtbClassify(false, true, true, false) == RTB_LANE_JIT_BLOCK, "jit + owner = jit-block");
	CHECK(RtbClassify(false, true, false, false) == RTB_LANE_JIT_UNKNOWN, "jit, no owner = jit-unknown");
	CHECK(RtbClassify(false, false, false, true) == RTB_LANE_HOST,
	      "a stale realm match outside the JIT cache is still host");
	CHECK(RtbClassify(false, false, true, false) == RTB_LANE_HOST, "not jit = host");

	/* Page index. */
	CHECK(RtbPageIndex(p, 0x0fc00000u) == 0, "first page index 0");
	CHECK(RtbPageIndex(p, 0x0fc03fffu) == 0, "last byte of page 0");
	CHECK(RtbPageIndex(p, 0x0fc04000u) == 1, "page 1");
	CHECK(RtbPageIndex(p, 0x0fdfffffu) == 127, "last page");
	CHECK(RtbPageIndex(p, 0x0fe00000u) == -1, "htab is outside");
	CHECK(RtbPageIndex(p, 0x0fbfffffu) == -1, "below the band is outside");

	/* Positive-control verdict. */
	CHECK(RtbSelfTestLive(0, 1, 0x0fcff000u, 0x0fcff000u, 7u, 7u), "self-test live");
	CHECK(!RtbSelfTestLive(1, 1, 0x0fcff000u, 0x0fcff000u, 7u, 7u),
	      "an earlier trap at the probe EA is not this probe's trap");
	CHECK(!RtbSelfTestLive(1, 2, 0x0fcff000u, 0x0fcff000u, 7u, 7u), "not the first trap");
	CHECK(!RtbSelfTestLive(0, 0, 0, 0x0fcff000u, 7u, 7u), "no trap");
	CHECK(!RtbSelfTestLive(0, 2, 0x0fcff000u, 0x0fcff000u, 7u, 7u), "trapped twice");
	CHECK(!RtbSelfTestLive(0, 1, 0x0fc00000u, 0x0fcff000u, 7u, 7u), "wrong first EA");
	CHECK(!RtbSelfTestLive(0, 1, 0x0fcff000u, 0x0fcff000u, 7u, 8u), "word changed");

	if (g_fail)
		return 1;
	std::printf("all checks passed\n");
	return 0;
}
