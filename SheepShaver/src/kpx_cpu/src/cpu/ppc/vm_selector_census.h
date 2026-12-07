/*
 *  vm_selector_census.h -- #1300: per-SELECTOR call counts for the arena
 *  `$FE06` VMDispatch bridge.  Pure state: no emulator dependency, no I/O,
 *  no allocation, so the accounting is unit-testable off-target.
 *
 *  WHY THIS EXISTS
 *  ---------------
 *  PR #1330 measured, 2/2 bit-identical VM-on boots against a matched VM-off
 *  control, that the `$FE06` path does real work at scale: 31,747 FlatPageList
 *  rows lose `M68pdResident` and 31,747 PPC PTEs are created and deleted
 *  (`64,035 TotalPhysicalPages - 31,747 = 32,288 resident`, exact).  It could
 *  not say WHICH selector did it.  Its join to selector 8 (`VMMarkBacking`) is
 *  MECHANISTIC -- that routine is the one that both deletes the InHTAB PTE and
 *  clears Resident, one page per call -- and therefore SUSPECTED, not VERIFIED:
 *  nobody had ever counted calls per selector on our arm.  This is that count.
 *
 *  THE UNIT, STATED ONCE AND CARRIED INTO THE OUTPUT
 *  -------------------------------------------------
 *  One increment == ONE EXECUTION of the arena bridge block at 0x6806da44.
 *  These are TRUE COUNTS, not samples.  That distinction is load-bearing here:
 *  `NS_M18_REACH`'s "in-arena hits" are SAMPLES (#1166), and a bare block-entry
 *  count at this same PC reads `visits=1` because the JIT chains into the block
 *  (`docs/FALSIFICATION-LEDGER.md`: "0x6806da44 visits=1 is chained-block
 *  blindness, not an invocation count").  The live wiring therefore arms
 *  `NS_JIT_CHAIN_BREAK_PC` at this exact PC so every arrival is returned to the
 *  C dispatcher; the caller must not quote a count taken without it.
 *
 *  WHICH REGISTER HOLDS THE SELECTOR -- r8, NOT r3
 *  -----------------------------------------------
 *  The bridge is (VERIFIED by disassembly, #1151 Spike 21, recorded in
 *  `docs/newworld-boot/addresses.tsv`):
 *
 *      6806da44  lwz   r6,0x968(r31)     <-- observed here
 *      6806da48  mr    r3,r8             <-- r3 only BECOMES the selector here
 *      6806da4c  mtlr  r6
 *      6806da50  mr    r4,r16            (68k A0)
 *      6806da54  mr    r5,r17            (68k A1)
 *      6806da58  mr    r6,r9             (68k D1)
 *      6806da5c  blrl
 *
 *  An observer at the block-entry PC 0x6806da44 sees PRE-EXECUTION state, so r3
 *  still holds whatever the previous block left there.  The selector is 68k D0
 *  == r8.  Reading r3 here would have produced a confidently wrong table; this
 *  comment exists so a later reader cannot "fix" it back to r3.
 *
 *  THE CLOCK (#1300, PR after #1346)
 *  ---------------------------------
 *  #1346 established that our arm's selector totals are IDENTICAL at a 150 s and
 *  a 300 s timeout while the in-band witness 2.3x'd, and read that as "the
 *  $FE06 traffic is terminal, not truncated".  It also stated its own limit: the
 *  census had no first/last-call clock, so WHEN the stream stops was SUSPECTED,
 *  never measured.  Equal totals across two windows is ALSO what a frozen
 *  observer prints, so the inference needed a direct measurement.
 *
 *  These fields are it: per-selector and stream-wide `first_ms`/`last_ms` on the
 *  census clock, plus a bounded ring of the trailing arrivals.  The clock is
 *  read by the CALLER and passed in -- this header stays pure state with no
 *  syscall and no emulator dependency -- and the caller reads it only on bridge
 *  arrivals, never on the witness path, where it would fire ~1e9 times per boot
 *  and change what it measures.
 *
 *  WHAT A TIMESTAMP HERE CANNOT DO.  `last_ms` is the last arrival THIS OBSERVER
 *  SAW.  Turning that into "the stream stopped" needs a second fact this header
 *  cannot hold: that the observer was still running afterwards.  That is the
 *  silence-window witness on the live side (ppc-cpu.cpp), and when it is zero
 *  the summary is required to print NON-MEASUREMENT and no stop time at all.
 *
 *  THE OTHER TWO CLOCKS (#1608, [PHASE])
 *  -------------------------------------
 *  `ms` above is HOST wall time, and on this arm that makes it the wrong axis
 *  to compare two runs on: the run is stopped by a wall-clock `--timeout` while
 *  the guest's schedule stretches with host load, so equal timeouts buy unequal
 *  guest work.  Measured across eleven retained boots at loads from 2.5 to 138,
 *  first `VMMarkResident` lands at $FE06 call 195,732 in all of them, at wall
 *  times from 13.1 s to 55.8 s.  So the rows also carry the arrival's $FE06
 *  stream ORDINAL and the caller's cumulative arena block-entry count, and it is
 *  those two -- not `ms` -- on which two runs are the same experiment.  `ms` is
 *  kept beside them so the clocks can be COMPARED; it is not replaced.
 *
 *  FE06 vs FE0A.  Both traps land on this one bridge.  The `$FE06` dispatch slot
 *  is `crset cr7un ; b 0x6806da44`, and the bridge's own tail tests cr7 to pick
 *  the FE06 (raise vector 11 on -1) or FE0A (ignore -1) behaviour.  CR bit 31 is
 *  cr7's "un" bit, so a set bit 31 at entry is the FE06 arrival.  The two are
 *  counted separately rather than summed: an FE0A arrival is a different trap
 *  and must not be attributed to a VM selector.
 */

#ifndef NEWSHEEP_VM_SELECTOR_CENSUS_H
#define NEWSHEEP_VM_SELECTOR_CENSUS_H

#include <stdint.h>
#include <string.h>

/* The NanoKernel's VMTab has 25 defined selectors (0..24, with 13/22/25 absent
 * from the loaded `ptch` 420 stub table).  32 slots so a stray selector in the
 * 25..31 band is COUNTED AND NAMED rather than folded into an "other" bucket;
 * anything above that is counted separately with its observed range, so an
 * out-of-range reading can never be mistaken for a real selector's count. */
enum { NS_VM_SELECTOR_SLOTS = 32 };

/* Bridge geometry.  Addresses are arena (NATMEM_EMU) PPC PCs and are stable
 * across boots because the arena is our own emulator image, not guest heap. */
enum {
	NS_VM_SELECTOR_BRIDGE_PC = 0x6806da44u,  /* lwz r6,0x968(r31)  -- observed  */
	NS_VM_SELECTOR_RETURN_PC = 0x6806da60u   /* cmpwi r3,-1        -- return pt */
};

/* How many trailing $FE06 arrivals the ring keeps.  #1346 could say the stream
 * had the same TOTALS at 150 s and 300 s but nothing about the SHAPE of its
 * ending, and "stops at a page boundary / on a refusal / simply gets no further
 * request" are three different endings with the same total.  16 is enough to
 * show a repeating pager cycle breaking off and small enough to stay in a
 * cache line or two on the observe path. */
enum { NS_VM_SELECTOR_TAIL = 16 };

/* One trailing $FE06 arrival, in the same units as the row fields: `ms` is the
 * census clock (0 == census arm), `r24` is the DR 68k PC register AS READ, i.e.
 * the extension-word convention (PC+2), never silently adjusted here. */
struct NsVmSelectorTailEntry {
	uint64_t ms;
	uint32_t sel, d1, a0, a1, r24;
};

struct NsVmSelectorRow {
	uint64_t fe06;        /* bridge executions with cr7un set  (the $FE06 trap) */
	uint64_t fe0a;        /* bridge executions with cr7un clear (the $FE0A trap) */
	uint32_t first_d1, first_a0, first_a1;
	uint32_t last_d1, last_a0, last_a1;
	/* Census-clock ms of this selector's FIRST and LAST $FE06 arrival.  #1300's
	 * open limit was exactly this: the census had counts and no clock, so "our
	 * traffic is terminal, not truncated" rested on two runs with equal totals
	 * -- which is also what a FROZEN OBSERVER prints.  Meaningful only when
	 * `seen`; $FE0A arrivals never touch them, for the reason record() gives. */
	uint64_t first_ms, last_ms;
	/* Smallest and largest `a0` this selector was ever called with, $FE06 only.
	 * #1352 left "is `a0 = 0x0000fffc` a boundary the ROM chose?" open, and the
	 * cheapest half of that question is whether ANY selector ever names a higher
	 * page: a ceiling no call in the boot exceeds is a different fact from one
	 * walk that happened to stop there.  Two compares per arrival, and it answers
	 * the question for all 32 slots rather than only the traced one.  Meaningful
	 * only when `seen`. */
	uint32_t a0_min, a0_max;
	/* PHASE COORDINATES (#1608): where this selector's first and last $FE06
	 * arrival sat in two clocks that are NOT host wall time.
	 *
	 *   `first_call`/`last_call` -- the 1-based ordinal of the arrival in this
	 *   window's $FE06 stream ($FE0A excluded, exactly as `calls()` excludes it).
	 *   `first_work`/`last_work` -- the caller's cumulative arena block-entry
	 *   count at that arrival.  This header does not produce that number; the
	 *   caller passes it, for the same purity reason `now_ms` is passed.
	 *
	 * WHY, in plain terms.  A run of this arm is stopped by a wall-clock
	 * `--timeout`, but the guest's schedule stretches with host load: measured
	 * across eleven retained boots, first `VMMarkResident` lands at $FE06 call
	 * 195,732 whether that call happens at 13.1 s or at 55.8 s.  Scoring a
	 * selector's COUNT at a fixed wall time therefore compares two different
	 * amounts of guest work and reads the cap, not the guest -- which is how
	 * "sel 9 = 0" was twice reported as an outcome when it was right-censoring.
	 * These fields give the two axes on which two runs ARE the same experiment.
	 *
	 * WHAT THEY DO NOT ESTABLISH.  Neither is a guest clock.  `*_call` counts
	 * only traffic through THIS bridge, so it advances not at all during guest
	 * work that issues no selector call (on this arm that includes a ~50-95 s
	 * post-survey gap).  `*_work` counts block entries in the arena band at one
	 * call site, so it is blind to guest execution outside that band and it
	 * cannot distinguish a long block from a short one.  Equal coordinates mean
	 * the two runs reached the same point in the SELECTOR schedule; they do not
	 * mean the two guests are in identical states.  Meaningful only when `seen`. */
	uint64_t first_call, last_call;
	uint64_t first_work, last_work;
	uint8_t  seen;
};

struct NsVmSelectorCensus {
	NsVmSelectorRow rows[NS_VM_SELECTOR_SLOTS];
	uint64_t bridge_calls;      /* every observed execution of the bridge      */
	uint64_t fe06_calls;
	uint64_t fe0a_calls;
	uint64_t out_of_range;      /* selector >= NS_VM_SELECTOR_SLOTS            */
	uint32_t out_of_range_min, out_of_range_max;
	/* Stream-wide clock, across all selectors including out-of-range ones: the
	 * question "when does our $FE06 traffic stop" is about the STREAM, and a
	 * per-row maximum would miss a stray out-of-range arrival after the last
	 * in-range one. */
	uint64_t first_fe06_ms, last_fe06_ms;
	/* The same two phase coordinates for the STREAM (#1608).  `first_work` is
	 * what makes a later row's `work` readable as a delta from the window's
	 * start rather than from an arbitrary origin. */
	uint64_t first_fe06_work, last_fe06_work;
	uint32_t last_fe06_sel, last_fe06_r24;
	uint8_t  fe06_seen;         /* 0 => the two ms fields above mean nothing   */
	NsVmSelectorTailEntry tail[NS_VM_SELECTOR_TAIL];
	uint64_t tail_writes;       /* total $FE06 arrivals offered to the ring    */

	void clear() { memset(this, 0, sizeof(*this)); }

	/* d0/d1/a0/a1 are the 68k registers as the bridge will pass them on
	 * (r8/r9/r16/r17).  `fe06` is CR bit 31 at entry.  `now_ms` is the census
	 * clock and `r24` the DR 68k PC register at the arrival.  Returns the slot
	 * the call was filed under, or NS_VM_SELECTOR_SLOTS for out-of-range. */
	/* `work` is the caller's cumulative arena block-entry count at this arrival
	 * (#1608).  It defaults to 0 so every existing caller and the unit gate keep
	 * compiling; a 0 there means "this caller does not supply the work clock",
	 * which the live reporter prints as such rather than as work=0. */
	unsigned record(uint32_t d0, uint32_t d1, uint32_t a0, uint32_t a1, bool fe06,
	                uint64_t now_ms = 0, uint32_t r24 = 0, uint64_t work = 0)
	{
		bridge_calls++;
		if (fe06) fe06_calls++; else fe0a_calls++;
		if (fe06) {
			/* Stamped BEFORE the range test so an out-of-range selector arriving
			 * after the last legal one still moves the stream clock: the claim
			 * under test is about $FE06 traffic, not about legal selectors. */
			if (!fe06_seen) {
				fe06_seen = 1; first_fe06_ms = now_ms; first_fe06_work = work;
			}
			last_fe06_ms = now_ms;
			last_fe06_work = work;
			last_fe06_sel = d0;
			last_fe06_r24 = r24;
			NsVmSelectorTailEntry &t = tail[tail_writes % NS_VM_SELECTOR_TAIL];
			t.ms = now_ms; t.sel = d0; t.d1 = d1; t.a0 = a0; t.a1 = a1; t.r24 = r24;
			tail_writes++;
		}
		if (d0 >= (uint32_t)NS_VM_SELECTOR_SLOTS) {
			if (!out_of_range || d0 < out_of_range_min) out_of_range_min = d0;
			if (!out_of_range || d0 > out_of_range_max) out_of_range_max = d0;
			out_of_range++;
			return NS_VM_SELECTOR_SLOTS;
		}
		NsVmSelectorRow &r = rows[d0];
		if (!fe06) {
			/* MEASURED on the matched VM-OFF control (2026-09-11): 36 arrivals at
			 * this bridge with cr7un CLEAR and ZERO with it set, on an arm that does
			 * no VM work at all (HashTableCreate/Delete = 0/0).  So an $FE0A arrival
			 * is ambient traffic on a SHARED bridge and its d0 is whatever the 68k
			 * happened to leave there -- NOT a VM selector.  It is therefore counted
			 * in its own column and, critically, is NOT allowed to touch first/last:
			 * before this guard, the ambient rows overwrote selector 8's captured
			 * arguments with a register snapshot identical to selector 3's, which is
			 * how a reader would have quoted a garbage page number as a VM argument. */
			r.fe0a++;
			return (unsigned)d0;
		}
		r.fe06++;
		if (!r.seen) {
			r.seen = 1;
			r.first_d1 = d1; r.first_a0 = a0; r.first_a1 = a1;
			r.first_ms = now_ms;
			/* Filed AFTER the fe06_calls++ above, so the ordinal is 1-based and
			 * matches the `call=` already printed on the live FIRST line -- the
			 * two must agree or a reader cannot join a SIGTERM'd run's live lines
			 * to its atexit table. */
			r.first_call = fe06_calls;
			r.first_work = work;
			r.a0_min = r.a0_max = a0;
		} else {
			if (a0 < r.a0_min) r.a0_min = a0;
			if (a0 > r.a0_max) r.a0_max = a0;
		}
		r.last_d1 = d1; r.last_a0 = a0; r.last_a1 = a1;
		r.last_ms = now_ms;
		r.last_call = fe06_calls;
		r.last_work = work;
		return (unsigned)d0;
	}

	/* The ring holds at most NS_VM_SELECTOR_TAIL entries, oldest first. */
	unsigned tail_count() const
	{
		return tail_writes < (uint64_t)NS_VM_SELECTOR_TAIL
		        ? (unsigned)tail_writes : (unsigned)NS_VM_SELECTOR_TAIL;
	}
	/* i == 0 is the OLDEST retained arrival, tail_count()-1 the most recent. */
	const NsVmSelectorTailEntry &tail_at(unsigned i) const
	{
		const uint64_t base = tail_writes < (uint64_t)NS_VM_SELECTOR_TAIL
		        ? 0u : tail_writes - (uint64_t)NS_VM_SELECTOR_TAIL;
		return tail[(base + i) % NS_VM_SELECTOR_TAIL];
	}

	/* THE selector call count: $FE06 arrivals only.  The $FE0A column is
	 * deliberately excluded -- see record() -- because summing the two would
	 * publish ambient non-VM traffic as VM selector calls. */
	uint64_t calls(unsigned sel) const
	{
		return sel < NS_VM_SELECTOR_SLOTS ? rows[sel].fe06 : 0;
	}
	uint64_t ambient(unsigned sel) const
	{
		return sel < NS_VM_SELECTOR_SLOTS ? rows[sel].fe0a : 0;
	}

	/* Names from the NanoKernel's own VMTab (elliotnunn/NanoKernel
	 * VirtualMem.s:33-56), decoded against the live `ptch` 420 stub table in
	 * docs/newworld-boot/I1151-VM-FAULT-LOOP.md section 2.  Selectors 13, 22
	 * (VMLRU) and 25 have NO stub in that table -- they are named "(no stub)"
	 * rather than omitted, so a non-zero count on one of them is immediately
	 * legible as a surprise instead of an unlabelled row. */
	static const char *name(unsigned sel)
	{
		switch (sel) {
		case 0:  return "VMInit";
		case 1:  return "VMUnInit";
		case 2:  return "VMFinalInit";
		case 3:  return "VMIsResident";
		case 4:  return "VMIsUnmodified";
		case 5:  return "VMIsInited";
		case 6:  return "VMShouldClean";
		case 7:  return "VMMarkResident";
		case 8:  return "VMMarkBacking";
		case 9:  return "VMMarkCleanUnused";
		case 10: return "VMGetPhysicalPage";
		case 11: return "VMGetPhysicalAddress";
		case 12: return "VMExchangePages";
		case 13: return "(no stub)";
		case 14: return "VMFlushATC";
		case 15: return "VMFlushDCache";
		case 16: return "VMFlushICache";
		case 17: return "VMMakePageCacheable";
		case 18: return "VMMakePageNonCacheable";
		case 19: return "VMGetPTEntryGivenPage";
		case 20: return "VMSetPTEntryGivenPage";
		case 21: return "VMPTest";
		case 22: return "(no stub: VMLRU)";
		case 23: return "VMMarkUndefined";
		case 24: return "VMMakePageWriteThrough";
		case 25: return "(no stub)";
		default: return "(undefined selector)";
		}
	}
};

#endif /* NEWSHEEP_VM_SELECTOR_CENSUS_H */
