/*
 *  ns_apr_ext_bound.h - #1653: the pure decision behind the arena-reroute extension bound's
 *  re-validation (bound=logical; the default since #1883 Z6, opt out with
 *  NS_M18_APR_EXT_BOUND=configured).
 *
 *  WHY THIS FILE EXISTS (technical).  PR #1658 added a grow-only re-validation to
 *  ns_apr_extension_end() in ppc-execute.cpp, but its countdown is 65,536 consults and the
 *  measured arm made ~10,360, so on every run to date `relatched=0 relatch_refused=0` was true
 *  BY CONSTRUCTION and not by measurement: the branch shipped a code path that no boot had ever
 *  executed.  A gate that cannot run is UNMEASURED, not passing.  The decision is moved here,
 *  free of statics, emulator memory and stderr, so that each of its four outcomes is exercised
 *  offline by test_ns_apr_ext_bound.cpp rather than waiting for a boot that may never reach the
 *  cadence.  ppc-execute.cpp keeps ownership of WHEN to ask and of the logging; this header owns
 *  only WHAT the answer is.
 *
 *  WHY (plain).  We wrote code to notice the guest's address space growing, and then set the
 *  alarm clock so late that it never went off.  This lets the decision be tested without booting,
 *  and a companion knob (NS_M18_APR_EXT_RECHECK) lets a diagnostic arm set the clock early enough
 *  that the path actually runs.
 *
 *  THE RULE, unchanged from the shipped code, restated so a later reader cannot widen it by
 *  accident:
 *    - same page count           -> UNCHANGED  (the overwhelmingly common case)
 *    - fewer pages than latched  -> REFUSE_SHRINK.  DELIBERATE: operands in the retired range
 *      have already been rerouted and faulted this boot; narrowing mid-run would put those same
 *      addresses back on the flat route, i.e. make the emulator's answer for ONE address depend
 *      on WHEN it was asked.  Do not follow shrinks without an arm that measures a shrink.
 *    - more pages, but the new end is not in (ram_size, rom_base] -> REFUSE_RANGE.  Same
 *      fail-closed sanity as the initial latch: an end at or below RAM end leaves no extension,
 *      and an end above the ROM base would reroute ROM operands.
 *    - otherwise                 -> RELATCH to (uint32_t)(pages << 12).
 *
 *  WHAT THIS DOES NOT ESTABLISH.  Nothing about whether any address in the extension is MAPPED:
 *  it is arithmetic on a page count the guest published, and a miss inside the range is still a
 *  DSI, which is the point.  It does not establish that the source field was read correctly, that
 *  the guest's logical space is contiguous, or that a grow it accepts is legitimate - only that,
 *  given a page count, the bound moves the way the shipped rule says it moves.  It is also silent
 *  on the CADENCE: a decision that is never asked for is still never made.
 */
#ifndef NS_APR_EXT_BOUND_H
#define NS_APR_EXT_BOUND_H

#include <stdint.h>
#include <string.h>

/* Default cadence, in consults of the latched extension end.  Kept at the shipped value so an
 * arm that does not set NS_M18_APR_EXT_RECHECK is byte-for-byte the #1658 behaviour. */
#define NS_APR_EXT_RECHECK_PERIOD_DEFAULT 65536u

enum ns_apr_ext_action {
	NS_APR_EXT_UNCHANGED = 0,     /* source still reads the latched page count */
	NS_APR_EXT_RELATCH = 1,       /* grew, and the new end passes the range sanity */
	NS_APR_EXT_REFUSE_SHRINK = 2, /* grow-only: recorded, not followed */
	NS_APR_EXT_REFUSE_RANGE = 3,  /* grew out of (ram_size, rom_base] */
};

struct ns_apr_ext_decision {
	int action;          /* one of enum ns_apr_ext_action */
	uint32_t new_end;    /* the extension end to adopt; meaningful only for RELATCH */
};

/* Pure: no statics, no I/O, no guest memory.  `observed_pages` is whatever the caller read from
 * the bound's source field this round (VMGlobals+0x17c under bound=logical); `latched_pages` is
 * what the live latch came from.  `ram_size` is the RAMBase-relative RAM end and `rom_base` the
 * first ROM byte, exactly as the initial latch uses them.
 *
 * The shift is done in 64 bits on purpose: a page count at or above 0x100000 overflows a 32-bit
 * << 12 and would otherwise wrap into a SMALL end that passes a naive range test.  That wrap is
 * what REFUSE_RANGE exists to catch, and the test suite pins it. */
static inline struct ns_apr_ext_decision
ns_apr_ext_decide(uint32_t latched_pages, uint32_t observed_pages,
                  uint32_t ram_size, uint32_t rom_base)
{
	struct ns_apr_ext_decision d;
	d.new_end = 0;
	if (observed_pages == latched_pages) {
		d.action = NS_APR_EXT_UNCHANGED;
		return d;
	}
	if (observed_pages < latched_pages) {
		d.action = NS_APR_EXT_REFUSE_SHRINK;
		return d;
	}
	const uint64_t end = (uint64_t)observed_pages << 12;
	if (end <= (uint64_t)ram_size || end > (uint64_t)rom_base) {
		d.action = NS_APR_EXT_REFUSE_RANGE;
		return d;
	}
	d.action = NS_APR_EXT_RELATCH;
	d.new_end = (uint32_t)end;
	return d;
}

/* ---- #1883: default resolution of the past-RAM fault cluster --------------------------------
 *
 * NS_M18_ARENA_PAST_RAM_FAULT (#1603), NS_M18_ARENA_PAST_RAM_FAULT_FLOOR (#1621 T14) and
 * NS_MEMRETRY_TOKEN_ROUTE (#1621 Option 1) are DEFAULT ON since #1883.  Reachability review and
 * verdict: docs/newworld-boot/I1883-PAST-RAM-FAULT-REVIEW.md.  Every env resolves by one table:
 *
 *   value                                  effective  source
 *   unset or empty                         ON         default
 *   the gate's on token ("1", or "bank0")  ON         env
 *   "0"                                    OFF        env   (the temporary opt-out)
 *   anything else                          ON         default-unrecognised-env
 *
 * WHY (technical).  With the gates off, every NewWorld VM-on boot serves post-publish arena DR=1
 * operands past RAM end and in the NK's own band [Bank0 top, RAM end) flat from the EMU view:
 * the ROM's $FE07 probe never misses (#1603 DSI storm), and the 68k [$378] ring lands on the
 * NK's HTAB frame (#1621; #1883 TF arm: SIGSEGV ea 0x440098000053 at ordinal 269,327).
 * WHY (plain).  The guest has to be told "that page is not there" to page it in; flat serving
 * answered with whatever bytes sat at the same number.
 *
 * WHY PURE HERE.  NS_MEMRETRY_TOKEN_ROUTE resolves in main_unix.cpp before guest code runs, and
 * the other two resolve lazily at the first classified data access.  The token tracker must know
 * whether the floor is on, so both sites call ns_apr_floor_effective() on the raw envs rather than
 * reading each other's statics; the offline test (test_ns_apr_ext_bound.cpp) pins every row.
 *
 * WHAT A DEFAULT DOES NOT ESTABLISH.  Resolving ON arms nothing by itself: every behaviour the
 * three gates add is behind `ns_m18_vm_shadow_active_flag` (the NewWorld-only VM shadow publish)
 * AND an arena instruction PC AND MSR[DR]=1.  VM-off, OldWorld and paravirtual boots resolve the
 * gates (their receipt lines change) and never reroute.  The typo fallback is ON because a typo
 * must not silently restore a known crash.  `=0` is kept only to reproduce pre-flip runs; remove
 * it once no open comparison needs it. */
static inline int ns_default_on_parse(const char *e, const char *on_token, const char **source)
{
	if (!e || !*e) { *source = "default"; return 1; }
	if (strcmp(e, on_token) == 0) { *source = "env"; return 1; }
	if (strcmp(e, "0") == 0) { *source = "env"; return 0; }
	*source = "default-unrecognised-env";
	return 1;
}

/* NS_M18_ARENA_PAST_RAM_FAULT: on token "1". */
static inline int ns_apr_gate_parse(const char *e, const char **source)
{
	return ns_default_on_parse(e, "1", source);
}

/* NS_M18_ARENA_PAST_RAM_FAULT_FLOOR: on token "bank0" (the only floor there is).  The floor's own
 * parse only; it takes effect only while the gate above is on, see ns_apr_floor_effective. */
static inline int ns_apr_floor_parse(const char *e, const char **source)
{
	return ns_default_on_parse(e, "bank0", source);
}

/* The floor is a modifier of the past-RAM gate, never a gate of its own (unchanged from #1621
 * T14): with NS_M18_ARENA_PAST_RAM_FAULT=0 it is off whatever its own env says. */
static inline int ns_apr_floor_effective(const char *apr_env, const char *floor_env)
{
	const char *s;
	return ns_apr_gate_parse(apr_env, &s) && ns_apr_floor_parse(floor_env, &s);
}

#endif /* NS_APR_EXT_BOUND_H */
