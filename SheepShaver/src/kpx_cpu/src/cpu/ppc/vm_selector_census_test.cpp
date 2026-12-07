/*
 *  vm_selector_census_test.cpp -- #1300 unit gate for the per-selector census.
 *
 *  WHAT A GREEN RESULT CERTIFIES: the ACCOUNTING is right -- selectors are
 *  filed separately, FE06 and FE0A are never summed into one another,
 *  out-of-range selectors cannot be laundered into a real selector's row, and
 *  first/last argument capture follows the first and last call.
 *
 *  WHAT IT DOES NOT CERTIFY: that the live observer is in an execution lane
 *  that runs, that the chain break is armed, or that r8 is the selector on any
 *  particular boot.  Those are the live receipt's job (and lane-visibility.json
 *  declares the lane).  A unit test cannot see any of them.
 */

#include "vm_selector_census.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main()
{
	NsVmSelectorCensus c;
	c.clear();

	assert(c.bridge_calls == 0 && c.fe06_calls == 0 && c.fe0a_calls == 0);
	assert(c.calls(8) == 0 && c.out_of_range == 0);

	/* Selector 8 twice, with different page arguments. */
	assert(c.record(8, 0x0003fef9u, 0x0003fef9u, 0u, true) == 8u);
	assert(c.record(8, 0x0000fa21u, 0x0000fa22u, 1u, true) == 8u);
	assert(c.calls(8) == 2);
	assert(c.rows[8].fe06 == 2 && c.rows[8].fe0a == 0);
	assert(c.rows[8].first_a0 == 0x0003fef9u && c.rows[8].first_a1 == 0u);
	assert(c.rows[8].last_a0 == 0x0000fa22u && c.rows[8].last_a1 == 1u);
	assert(c.rows[8].first_d1 == 0x0003fef9u && c.rows[8].last_d1 == 0x0000fa21u);

	/* The a0 ceiling is per selector and tracks $FE06 calls only.  It is the
	 * cheap half of "is 0xfffc a boundary?": a range nothing exceeds. */
	assert(c.rows[8].a0_min == 0x0000fa22u && c.rows[8].a0_max == 0x0003fef9u);

	/* A different selector must not disturb selector 8. */
	assert(c.record(23, 0u, 0x10000u, 0x400u, true) == 23u);
	assert(c.calls(23) == 1 && c.calls(8) == 2);

	/* FE0A lands on the SAME bridge and must stay a separate column: the matched
	 * VM-OFF control measured 36 such arrivals with ZERO FE06 on an arm doing no
	 * VM work, so its d0 is ambient, not a selector. calls() must exclude it AND
	 * it must not be able to overwrite the captured arguments -- that pollution
	 * really happened and made selector 8's "last" tuple a garbage page number. */
	assert(c.record(8, 0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu, false) == 8u);
	assert(c.rows[8].fe06 == 2 && c.rows[8].fe0a == 1);
	assert(c.calls(8) == 2);          /* NOT 3: ambient is not a selector call */
	assert(c.ambient(8) == 1);
	assert(c.rows[8].last_a0 == 0x0000fa22u);   /* unchanged by the FE0A row */
	assert(c.rows[8].last_a1 == 1u);
	assert(c.rows[8].last_d1 == 0x0000fa21u);
	/* ...including the a0 ceiling: an ambient row must not widen a real range. */
	assert(c.rows[8].a0_min == 0x0000fa22u && c.rows[8].a0_max == 0x0003fef9u);
	assert(c.fe06_calls == 3 && c.fe0a_calls == 1);
	assert(c.bridge_calls == 4);

	/* An FE0A-only selector must never claim captured arguments at all. */
	assert(c.record(19, 0x11u, 0x22u, 0x33u, false) == 19u);
	assert(c.calls(19) == 0 && c.ambient(19) == 1);
	assert(c.rows[19].seen == 0);
	assert(c.rows[19].first_a0 == 0 && c.rows[19].last_a0 == 0);

	/* Out-of-range selectors are counted and RANGED, never folded into a row. */
	NsVmSelectorCensus d;
	d.clear();
	assert(d.record(0x000000ffu, 0, 0, 0, true) == (unsigned)NS_VM_SELECTOR_SLOTS);
	assert(d.record(0xfffffff0u, 0, 0, 0, true) == (unsigned)NS_VM_SELECTOR_SLOTS);
	assert(d.out_of_range == 2);
	assert(d.out_of_range_min == 0x000000ffu);
	assert(d.out_of_range_max == 0xfffffff0u);
	assert(d.bridge_calls == 2);
	for (unsigned i = 0; i < NS_VM_SELECTOR_SLOTS; ++i)
		assert(d.calls(i) == 0);

	/* Slot 31 is IN range: the 32-slot table exists so a stray selector just
	 * above the defined 0..24 band is named, not silently bucketed. */
	assert(d.record(31u, 0, 0, 0, true) == 31u);
	assert(d.calls(31) == 1 && d.out_of_range == 2);

	/* ---- the CLOCK (#1300, after PR #1346) -----------------------------
	 * #1346's "our $FE06 traffic is terminal" rested on two runs with equal
	 * totals; these fields are what turns that into a time.  The accounting
	 * rules that can go wrong silently are: an $FE0A arrival dragging a
	 * selector's last_ms forward (it is ambient traffic on a shared bridge, so
	 * it would manufacture pager activity that never happened), and an
	 * out-of-range arrival being dropped from the STREAM clock (the claim is
	 * about $FE06 traffic, not about legal selectors). */
	NsVmSelectorCensus k;
	k.clear();
	assert(k.fe06_seen == 0 && k.tail_count() == 0 && k.tail_writes == 0);

	assert(k.record(8, 0xaa, 0x100, 0, true, 1000, 0x5000bbd2u) == 8u);
	assert(k.fe06_seen == 1 && k.first_fe06_ms == 1000 && k.last_fe06_ms == 1000);
	assert(k.last_fe06_sel == 8 && k.last_fe06_r24 == 0x5000bbd2u);
	assert(k.rows[8].first_ms == 1000 && k.rows[8].last_ms == 1000);

	assert(k.record(3, 0xbb, 0x200, 0, true, 2500, 0x5000bbd2u) == 3u);
	assert(k.rows[3].first_ms == 2500 && k.rows[8].last_ms == 1000);
	assert(k.last_fe06_ms == 2500 && k.first_fe06_ms == 1000);

	assert(k.record(8, 0xcc, 0x300, 0, true, 4000, 0x50000000u) == 8u);
	assert(k.rows[8].first_ms == 1000 && k.rows[8].last_ms == 4000);

	/* Ambient $FE0A must not move ANY clock: not the row's, not the stream's. */
	assert(k.record(8, 0xdead, 0xdead, 0xdead, false, 99000, 0xdeadu) == 8u);
	assert(k.rows[8].last_ms == 4000);
	assert(k.last_fe06_ms == 4000 && k.last_fe06_r24 == 0x50000000u);
	assert(k.tail_writes == 3);

	/* An out-of-range $FE06 arrival IS $FE06 traffic and must move the stream
	 * clock, even though it has no row to file under. */
	assert(k.record(0xff, 0, 0, 0, true, 6000, 0x1234u) ==
	       (unsigned)NS_VM_SELECTOR_SLOTS);
	assert(k.last_fe06_ms == 6000 && k.last_fe06_sel == 0xffu);
	assert(k.tail_writes == 4 && k.tail_count() == 4);
	assert(k.tail_at(3).ms == 6000 && k.tail_at(3).sel == 0xffu);
	assert(k.tail_at(0).ms == 1000 && k.tail_at(0).sel == 8u);

	/* The ring keeps the LAST NS_VM_SELECTOR_TAIL arrivals, oldest first, and
	 * must not reorder them once it wraps -- the ending's SHAPE is the whole
	 * reason it exists, and a silently rotated ring would still look plausible. */
	NsVmSelectorCensus g;
	g.clear();
	const unsigned total = NS_VM_SELECTOR_TAIL * 3 + 5;
	for (unsigned i = 0; i < total; ++i)
		g.record(8, i, i, i, true, 10u * i, 0x6800u + i);
	assert(g.tail_writes == (uint64_t)total);
	assert(g.tail_count() == (unsigned)NS_VM_SELECTOR_TAIL);
	for (unsigned i = 0; i < (unsigned)NS_VM_SELECTOR_TAIL; ++i) {
		const unsigned n = total - NS_VM_SELECTOR_TAIL + i;
		assert(g.tail_at(i).ms == 10u * n);
		assert(g.tail_at(i).d1 == n && g.tail_at(i).r24 == 0x6800u + n);
	}
	assert(g.tail_at(NS_VM_SELECTOR_TAIL - 1).ms == g.last_fe06_ms);

	/* ---- the PHASE COORDINATES (#1608) --------------------------------
	 * These are the axes on which two runs at different host load ARE the same
	 * experiment, so the ways they can go wrong silently are worth pinning:
	 *   - an ordinal that counted $FE0A would drift between runs by ambient
	 *     traffic that has nothing to do with the VM schedule;
	 *   - an ordinal that were 0-based would disagree with the `call=` already
	 *     printed on the live FIRST line, and a SIGTERM'd run could not be
	 *     joined to its own table;
	 *   - a `last_*` that did not advance would make every selector look quiet
	 *     at the cut, which is precisely the reading that turned a cut-off run
	 *     into a reported regression.
	 * The work clock is supplied by the caller, so this gate fixes only the
	 * FILING of it, never its meaning. */
	NsVmSelectorCensus ph;
	ph.clear();
	assert(ph.rows[8].first_call == 0 && ph.rows[8].first_work == 0);

	assert(ph.record(3, 0, 0x10, 0, true, 100, 0, 5000) == 3u);
	assert(ph.rows[3].first_call == 1 && ph.rows[3].last_call == 1);
	assert(ph.rows[3].first_work == 5000 && ph.rows[3].last_work == 5000);
	assert(ph.first_fe06_work == 5000 && ph.last_fe06_work == 5000);

	assert(ph.record(3, 0, 0x11, 0, true, 200, 0, 9000) == 3u);
	assert(ph.rows[3].first_call == 1 && ph.rows[3].last_call == 2);
	assert(ph.rows[3].first_work == 5000 && ph.rows[3].last_work == 9000);

	/* Ambient $FE0A moves neither ordinal nor work, for the same reason it moves
	 * no clock: it is not a selector call. */
	assert(ph.record(3, 0, 0x12, 0, false, 300, 0, 12000) == 3u);
	assert(ph.rows[3].last_call == 2 && ph.rows[3].last_work == 9000);
	assert(ph.last_fe06_work == 9000);

	/* A second selector's ordinal is the STREAM's, not its own row count: the
	 * whole point is to place selectors against one another on one axis. */
	assert(ph.record(9, 0, 0x20, 0, true, 400, 0, 20000) == 9u);
	assert(ph.rows[9].first_call == 3 && ph.calls(9) == 1);
	assert(ph.rows[9].first_work == 20000);
	assert(ph.fe06_calls == 3);

	/* "LIVE at the cut" is exactly `last_call == fe06_calls`, and it must pick
	 * out the selector that was running when the window shut -- and only it. */
	assert(ph.rows[9].last_call == ph.fe06_calls);
	assert(ph.rows[3].last_call != ph.fe06_calls);

	/* An out-of-range $FE06 arrival consumes an ordinal, because it IS traffic
	 * in the stream that later ordinals are counted against. */
	assert(ph.record(0xff, 0, 0, 0, true, 500, 0, 30000) ==
	       (unsigned)NS_VM_SELECTOR_SLOTS);
	assert(ph.fe06_calls == 4 && ph.last_fe06_work == 30000);
	assert(ph.rows[9].last_call == 3);   /* not retro-dated by the stray */

	/* The caller may supply no work clock at all; that must not corrupt the
	 * ordinal, which is this header's own. */
	NsVmSelectorCensus nw;
	nw.clear();
	assert(nw.record(5, 0, 0, 0, true, 10) == 5u);
	assert(nw.rows[5].first_call == 1 && nw.rows[5].first_work == 0);

	/* Names: the three no-stub selectors are named as such rather than absent. */
	assert(strcmp(NsVmSelectorCensus::name(8), "VMMarkBacking") == 0);
	assert(strcmp(NsVmSelectorCensus::name(23), "VMMarkUndefined") == 0);
	assert(strcmp(NsVmSelectorCensus::name(0), "VMInit") == 0);
	assert(strstr(NsVmSelectorCensus::name(13), "no stub") != NULL);
	assert(strstr(NsVmSelectorCensus::name(22), "no stub") != NULL);
	assert(strstr(NsVmSelectorCensus::name(31), "undefined") != NULL);

	/* The bridge geometry the live observer keys on, pinned so a later edit
	 * that moves the observed PC off the `lwz` (and therefore off the
	 * pre-`mr r3,r8` boundary where r8 is still the selector) fails here. */
	assert((unsigned)NS_VM_SELECTOR_BRIDGE_PC == 0x6806da44u);
	assert((unsigned)NS_VM_SELECTOR_RETURN_PC == 0x6806da60u);

	printf("vm_selector_census_test: OK\n");
	return 0;
}
