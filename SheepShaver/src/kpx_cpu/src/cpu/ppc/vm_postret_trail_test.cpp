/*
 *  vm_postret_trail_test.cpp -- off-target unit gate for vm_postret_trail.h.
 *
 *  Every assertion here is a property the boot measurement depends on and which
 *  a reader of a trail table cannot check from the log alone: that a trail is
 *  adjacency-faithful, that two occurrences of the same call are compared
 *  honestly, that a truncated trail says so, and above all that the in-band
 *  `r1 = A7` register-map control can actually FAIL.  A control that cannot
 *  produce a mismatch certifies nothing.
 */

#include "vm_postret_trail.h"

#include <cstdio>
#include <cstdlib>

static unsigned g_fail;

#define CHECK(cond) do { \
	if (!(cond)) { \
		std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
		++g_fail; \
	} \
} while (0)

/* One complete call: arrive, return, then feed the observed 68k PCs. */
static void call(struct NsTrailCensus *t, uint32_t sel, uint32_t a0,
                 uint32_t caller, uint32_t ans, const uint32_t *pcs, unsigned n,
                 uint64_t ordinal)
{
	const uint32_t stub = 0x002d51b4u;
	ns_trail_arrival(t, sel, a0, stub, caller, 1, ordinal, ordinal * 10u);
	ns_trail_return(t, ans);
	for (unsigned i = 0; i < n; ++i)
		if (!ns_trail_step(t, pcs[i])) break;
}

/* WHY EVERY FIXTURE BELOW IS `static` (#1354 review, 2026-09-12).
 *
 * Technical: `sizeof(struct NsTrailCensus)` is 1,057,472 bytes and this function
 * declares thirteen of them in sibling scopes. At the -O0 this target compiles with,
 * clang gives each its own slot, so `main`'s frame is ~13.1 MB -- larger than the 8 MB
 * RLIMIT_STACK a login shell, a CI runner or a direct `./vm_postret_trail_test` hands it,
 * and the `__chkstk_darwin` probe faults. `static` moves them to zero-filled BSS, which
 * is safe here because `ns_trail_init()` memsets the whole struct at the top of every
 * block, so no block can observe another's state.
 *
 * Plain terms: this test SEGFAULTED everywhere except under `make`, and `make` was the
 * one caller that hid it -- GNU make raises RLIMIT_STACK to the hard limit (64 MB here)
 * for its recipes, so the gate ran a crashing binary and reported a pass. Do not move
 * these back onto the stack; the recipe now also pins `ulimit -s 8192` so a regression
 * fails the gate instead of depending on who invoked it.
 */
int main(void)
{
	const uint32_t sels[1] = { 3u };
	const uint32_t a0s[1]  = { 0x0000fffcu };
	const uint8_t  any[1]  = { 0u };

	/* ---- 1. the happy path: caller named, trail collected, rts check passes */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		/* The stub's own PC leads (the `rts` executes there) and must NOT be
		 * mistaken for "where control went". */
		const uint32_t pcs[] = { 0x002d51b4u, 0x00301000u, 0x00301004u,
		                         0x00301008u };
		call(&t, 3u, 0x0000fffcu, 0x00301000u, 0u, pcs, 4, 100);
		CHECK(t.rts_checked == 1);
		CHECK(t.rts_match == 1);
		CHECK(t.rts_mismatch == 0);
		CHECK(t.pred[0].seen == 1);
		CHECK(t.pred[0].occ[0].used == 1);
		CHECK(t.pred[0].occ[0].ans == 0u);
		CHECK(t.pred[0].occ[0].caller == 0x00301000u);
		CHECK(t.pred[0].occ[0].n == 4);
		CHECK(t.pred[0].occ[0].pc[0] == 0x002d51b4u);
		CHECK(t.pred[0].occ[0].pc[1] == 0x00301000u);
		CHECK(t.caller[3].n == 1);
		CHECK(t.caller[3].c[0] == 1);
	}

	/* ---- 2. THE CONTROL MUST BE ABLE TO FAIL.  If `r1` is not A7 the value
	 * read at [r1] is not where the `rts` lands, and this has to show up as a
	 * mismatch with BOTH halves retained -- otherwise the whole caller column
	 * of a boot could be wrong and read as verified. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		const uint32_t pcs[] = { 0x002d51b4u, 0x00408000u };
		call(&t, 3u, 0x0000fffcu, 0xdeadbeefu, 0u, pcs, 2, 1);
		CHECK(t.rts_checked == 1);
		CHECK(t.rts_match == 0);
		CHECK(t.rts_mismatch == 1);
		CHECK(t.mismatch_expected == 0xdeadbeefu);
		CHECK(t.mismatch_actual == 0x00408000u);
	}

	/* ---- 2b. THE REGRESSION FOR THE BUG w1 FOUND.  The `$FE06 ; rts` stub is
	 * TWO words.  A landing check that skips only the first reads the `rts`
	 * itself as "where control went" and reports a mismatch on every call of the
	 * boot against a register map that is in fact correct -- which is exactly
	 * what w1 printed (`match=0 mismatch=195,730`, expected `002ce286`, actual
	 * `002d51b6` = stub+2). */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		const uint32_t pcs[] = { 0x002d51b4u, 0x002d51b6u, 0x002ce286u,
		                         0x002ce288u };
		call(&t, 3u, 0x0000fffcu, 0x002ce286u, 0u, pcs, 4, 1);
		CHECK(t.stub_span == 4u);
		CHECK(t.rts_checked == 1);
		CHECK(t.rts_mismatch == 0);   /* stub+2 is inside the stub, not a landing */
		CHECK(t.rts_match == 1);
		CHECK(t.pred[0].occ[0].pc[2] == 0x002ce286u);
	}

	/* ---- 2c. the runtime depth is honoured and still reports `truncated`, so a
	 * shallow run cannot publish "identical" without saying it was cut short. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		t.depth = 3u;
		const uint32_t pcs[] = { 0x1000u, 0x1004u, 0x1008u, 0x100cu, 0x1010u };
		call(&t, 3u, 0x0000fffcu, 0x1000u, 0u, pcs, 5, 1);
		CHECK(t.pred[0].occ[0].n == 3);
		CHECK(t.pred[0].occ[0].truncated == 1);
	}

	/* ---- 3. adjacency: consecutive repeats collapse and are COUNTED, and a
	 * revisit that is not consecutive is a new entry (a loop must stay visible,
	 * which is the NS_DR_R24_STREAM rule this reuses). */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		const uint32_t pcs[] = { 0x00301000u, 0x00301000u, 0x00301000u,
		                         0x00301004u, 0x00301000u };
		call(&t, 3u, 0x0000fffcu, 0x00301000u, 0u, pcs, 5, 1);
		const struct NsTrailOcc *o = &t.pred[0].occ[0];
		CHECK(o->n == 3);
		CHECK(o->pc[0] == 0x00301000u && o->rep[0] == 3);
		CHECK(o->pc[1] == 0x00301004u && o->rep[1] == 1);
		CHECK(o->pc[2] == 0x00301000u && o->rep[2] == 1);
	}

	/* ---- 4. a full trail reports `truncated`, so "the two trails agree" can
	 * never be an undetected artefact of the retained depth. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		uint32_t pcs[NS_TRAIL_DEPTH + 8];
		for (unsigned i = 0; i < NS_TRAIL_DEPTH + 8; ++i)
			pcs[i] = 0x00400000u + i * 4u;
		call(&t, 3u, 0x0000fffcu, 0x00400000u, 0u, pcs, NS_TRAIL_DEPTH + 8, 1);
		CHECK(t.pred[0].occ[0].n == NS_TRAIL_DEPTH);
		CHECK(t.pred[0].occ[0].truncated == 1);
	}

	/* ---- 5. the differential itself: identical prefixes report -1, and the
	 * first disagreement reports its INDEX, which is the whole finding. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		const uint32_t a[] = { 0x1000u, 0x1004u, 0x1008u, 0x100cu };
		const uint32_t b[] = { 0x1000u, 0x1004u, 0x1008u, 0x100cu };
		const uint32_t c[] = { 0x1000u, 0x1004u, 0x2000u, 0x2004u };
		call(&t, 3u, 0x0000fffcu, 0x1000u, 0u, a, 4, 1);
		call(&t, 3u, 0x0000fffcu, 0x1000u, 0u, b, 4, 2);
		call(&t, 3u, 0x0000fffcu, 0x1000u, 0u, c, 4, 3);
		CHECK(t.pred[0].seen == 3);
		CHECK(ns_trail_first_diff(&t.pred[0].occ[0], &t.pred[0].occ[1]) == -1);
		CHECK(ns_trail_first_diff(&t.pred[0].occ[0], &t.pred[0].occ[2]) == 2);
	}

	/* ---- 6. the predicate discriminates, and a non-matching call is still
	 * checked and still contributes a caller -- the rts control must cover
	 * EVERY call, not only the armed ones, or its denominator is a sample. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		const uint32_t pcs[] = { 0x002d51b4u, 0x00301000u, 0x00301004u };
		call(&t, 3u, 0x00007e20u, 0x00301000u, 1u, pcs, 3, 1);  /* wrong a0  */
		call(&t, 8u, 0x0000fffcu, 0x00302000u, 8u, pcs, 3, 2);  /* wrong sel */
		CHECK(t.pred[0].seen == 0);
		CHECK(t.rts_checked == 2);
		CHECK(t.rts_match == 1);      /* the sel-8 call lands elsewhere */
		CHECK(t.caller[3].n == 1);
		CHECK(t.caller[8].n == 1);
		CHECK(t.arrivals == 2);
	}

	/* ---- 7. a 5th occurrence of a 4-slot predicate is VISIBLE as `seen` past
	 * the slot count, never a silent overwrite of an earlier one. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		const uint32_t pcs[] = { 0x00301000u };
		for (unsigned i = 0; i < NS_TRAIL_SLOTS + 1u; ++i)
			call(&t, 3u, 0x0000fffcu, 0x00301000u, 0u, pcs, 1, i + 1u);
		CHECK(t.pred[0].seen == (uint64_t)NS_TRAIL_SLOTS + 1u);
		CHECK(t.pred[0].occ[0].call == 1);   /* the FIRST is retained */
	}

	/* ---- 8. an arrival while a trail is open is counted as abandoned, not
	 * merged: two trajectories spliced into one plausible trail is exactly the
	 * failure this campaign has to be able to see. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		ns_trail_arrival(&t, 3u, 0x0000fffcu, 0x002d51b4u, 0x1000u, 1, 1, 0);
		ns_trail_return(&t, 0u);
		ns_trail_arrival(&t, 3u, 0x0000fffcu, 0x002d51b4u, 0x1000u, 1, 2, 0);
		CHECK(t.abandoned == 1);
	}

	/* ---- 9. an unreadable [A7] is counted and never enters the histogram as
	 * address 0, which would read as a real call site at the reset vector. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		ns_trail_arrival(&t, 3u, 0x0000fffcu, 0x002d51b4u, 0u, 0, 1, 0);
		CHECK(t.caller_unreadable == 1);
		CHECK(t.caller[3].n == 0);
	}

	/* ---- 10a. THE BUG THIS TEST WAS ADDED FOR.  Arena blocks execute between
	 * the arrival and the return (the NanoKernel call itself).  Those must keep
	 * the pair OPEN and record nothing: an earlier draft closed on them, so the
	 * return found nothing open and every trail in a boot would have been empty
	 * while the tables still looked well formed. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		ns_trail_arrival(&t, 3u, 0x0000fffcu, 0x002d51b4u, 0x00301000u, 1, 1, 0);
		CHECK(ns_trail_step(&t, 0x68069000u) == 1);   /* still open */
		CHECK(ns_trail_step(&t, 0x68069010u) == 1);
		CHECK(t.pred[0].occ[0].n == 0);               /* and recorded nothing */
		ns_trail_return(&t, 0u);
		CHECK(ns_trail_step(&t, 0x00301000u) == 1);
		CHECK(t.pred[0].occ[0].n == 1);
		CHECK(t.rts_match == 1);
	}

	/* ---- 10. a return with no arrival open (the shared bridge's ambient $FE0A
	 * traffic) opens nothing -- #1372 measured 66,492 such orphan returns. */
	{
		static struct NsTrailCensus t;
		ns_trail_init(&t, sels, a0s, any, 1);
		ns_trail_return(&t, 0u);
		CHECK(t.open == 0);
		CHECK(ns_trail_step(&t, 0x1000u) == 0);
		CHECK(t.rts_checked == 0);
	}

	if (g_fail) {
		std::fprintf(stderr, "vm_postret_trail_test: %u FAILED\n", g_fail);
		return 1;
	}
	std::printf("vm_postret_trail_test: all checks passed\n");
	return 0;
}
