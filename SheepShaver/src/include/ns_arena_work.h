/*
 *  ns_arena_work.h -- a guest-work counter that is LIVE IN THE ARENA LANE,
 *                     and that cannot be read as healthy while it is blind.
 *
 *  ISSUE #1166.  WHY THIS EXISTS (the hole this repairs, measured not assumed):
 *
 *  `[RATE-HEALTH] overall_blocks_per_s` is built on SheepGuestWorkBlocks(), which
 *  sums the ten diag-region counters `rgn_jit_blocks[5] + rgn_interp_blocks[5]`.
 *  Those two arrays are incremented at exactly TWO sites in ppc-cpu.cpp: the
 *  legacy cached-JIT dispatcher's heartbeat block, and the cached-interpreter
 *  block dispatcher.  On the #1151 NewWorld VM-on park the guest LEAVES both
 *  those lanes at about five seconds -- selector 0 publishes the immutable
 *  instruction route, and from then on execution runs in
 *  `powerpc_cpu::execute()`'s `do_instruction_jit` loop and its `do_interpret`
 *  loop, NEITHER of which touches a diag-region counter.  do_instruction_jit's
 *  own comment says it out loud: "VM publication leaves both legacy heartbeat
 *  sites and enters this sealed immediate-use lane."
 *
 *  Measured consequence (docs/newworld-boot/I1166-RATE-DOSE-RESPONSE.md sec 3):
 *  `cum_blocks` freezes, 142 of 147 one-second windows contribute a HARD ZERO,
 *  while cpu_per_wall holds at ~1.03 and [FRAMEW] WITNESS counts 1.37e9
 *  dispatch-hook calls out to t = 147.963 s.  Because both terms of
 *  (work counted before the freeze) / (whole fixed run length) are near-constant
 *  on this arm, the field read 521,022 vs 512,824 -- 1.6 % apart -- for two arms
 *  whose real speed differed by 22 %.  Every rate conclusion in the #1166
 *  campaign is therefore INFERRED from elapsed time plus an invariant
 *  trajectory, because nothing in this tree counted guest work after ~5 s.
 *
 *  WHAT THIS COUNTS, AND IN WHAT UNIT (the DOMAIN declaration -- read it before
 *  quoting any number from here; three of the six #1151 instrument failures were
 *  domain errors on live instruments, which no liveness witness can catch):
 *
 *    legacy-blocks   PPC BLOCK dispatches seen by the diag-region profiler.
 *                    Identical to SheepGuestWorkBlocks().  Included so the old
 *                    field and the new ones appear side by side in one receipt
 *                    with their coverage; it adds NO new hot-path cost.
 *    ijit-dispatch   Iterations of the do_instruction_jit loop.  One iteration
 *                    is ONE sealed live-fetch session -- typically one emitted
 *                    block, NOT one instruction.
 *    arena-insn      Iterations of the do_interpret loop whose fetch PC is
 *                    inside the relocated 68k DR arena.  Unit: GUEST PPC
 *                    INSTRUCTIONS, one per iteration.  This is the #1166 lane.
 *    interp-insn     All iterations of the do_interpret loop.  Unit: GUEST PPC
 *                    INSTRUCTIONS.  A strict superset of arena-insn.
 *
 *  THE UNITS ARE NOT INTERCHANGEABLE and this header never sums them.  A
 *  "blocks" number and an "instructions" number differ by the block length; a
 *  receipt that added them would be a granularity error of exactly the kind
 *  ns_instrument_guard.h scope-note 2 records.
 *
 *  COST.  Two new increments on hot dispatch paths (ijit-dispatch, interp-insn)
 *  and one that rides an `if` the dispatcher already evaluates (arena-insn).
 *  Plain `++` on the writer -- the counters are written only by the CPU thread,
 *  exactly like rgn_jit_blocks -- and RELAXED ATOMIC loads on the reader (the
 *  60 Hz tick thread), so a sample may miss a concurrent increment.  Over
 *  millions of events per second that is noise far below any effect being
 *  measured, and no lock, allocation or clock read happens on the hot path.
 *  The cost is MEASURED, not asserted: test_ns_arena_work.cpp fails the build
 *  gate above 5 ns per tick on a quiet host (on a loaded one it reports
 *  UNMEASURED; see src/machine/test_ns_cost_verdict.h).
 *
 *  THE RECEIPT CARRIES ITS OWN DENOMINATOR.  This is the exact defect being
 *  repaired -- the old guard printed "starved windows = 0" while covering 2.7 %
 *  of the run.  Every lane here is an ns_instrument::Measure whose liveness
 *  witness is "one-second windows in which THIS LANE advanced", so a blind lane
 *  renders as NON-MEASUREMENT and its count is not printed at all.  There is no
 *  integer accessor for a lane's count, so a bare number DOES NOT COMPILE.
 */

#ifndef NS_ARENA_WORK_H
#define NS_ARENA_WORK_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "ns_instrument_guard.h"

namespace ns_arena_work {

enum Lane {
    LANE_LEGACY_BLOCKS = 0,  /* == SheepGuestWorkBlocks(); no new hot-path site */
    LANE_IJIT          = 1,  /* do_instruction_jit loop iterations             */
    LANE_ARENA_INSN    = 2,  /* do_interpret iterations with an arena fetch PC */
    LANE_INTERP_INSN   = 3,  /* do_interpret iterations, all of them           */
    LANE_N             = 4
};

struct LaneSpec {
    const char *name;
    const char *unit;
};

inline const LaneSpec *lane_spec(void)
{
    static const LaneSpec s[LANE_N] = {
        { "legacy-blocks", "PPC block dispatches (diag-region profiler)" },
        { "ijit-dispatch", "do_instruction_jit sessions (blocks, NOT instructions)" },
        { "arena-insn",    "guest instructions interpreted inside the 68k DR arena" },
        { "interp-insn",   "guest instructions interpreted (all do_interpret)" },
    };
    return s;
}

/*
 * THE COUNTERS.
 *
 * A function-local static array: constant-initialised, so there is no guard
 * variable and no thread-safe-init branch -- the compiler resolves
 * `counters()[LANE_IJIT]++` to a load/add/store against a fixed address, the
 * same shape as the existing `rgn_jit_blocks[...]++`.  Placed in the header
 * this way (rather than an extern in ppc-cpu.cpp) so the unit test links
 * against the identical object with no emulator dependency.
 */
inline uint64_t *counters(void)
{
    static uint64_t c[LANE_N];
    return c;
}

/* The hot-path site.  One increment.  No branch, no gate: the whole point of
 * this instrument is that it is ALWAYS counting, so a run cannot silently be a
 * non-measurement because someone forgot an env var. */
static inline void tick(Lane l)
{
    counters()[l]++;
}

static inline void tick_n(Lane l, uint64_t n)
{
    counters()[l] += n;
}

/* Cross-thread read.  Relaxed: see the COST note above. */
inline void snapshot(uint64_t out[LANE_N])
{
    uint64_t *c = counters();
    for (int i = 0; i < LANE_N; i++)
        out[i] = __atomic_load_n(&c[i], __ATOMIC_RELAXED);
}

/*
 * ---------------------------------------------------------------- ArenaWork
 *
 * The per-second census and its receipt.  Sampled from the same 60 Hz tick
 * thread that already samples [RATE-HEALTH], once a second, off every hot path.
 *
 * Every lane is an ns_instrument::Measure whose liveness witness is "one-second
 * windows in which THIS lane advanced".  That is the denominator the old rate
 * receipt did not have: it stayed comfortably live ("windows closed = 147")
 * while the thing it counted was entirely out of view.
 */
class ArenaWork {
public:
    ArenaWork()
        : windows_("NS_ARENA_WORK", "one-second sampling windows closed",
                   "one-second sampling windows closed"),
          lane_{ lane_measure(0), lane_measure(1), lane_measure(2), lane_measure(3) },
          have_prev_(false), prev_us_(0), first_us_(0),
          n_(0), any_adv_n_(0), window_log_(-1)
    {
        for (int i = 0; i < LANE_N; i++) {
            prev_[i] = first_[i] = total_[i] = 0;
            adv_n_[i] = 0;
            first_adv_us_[i] = last_adv_us_[i] = 0;
            have_adv_[i] = false;
        }
    }

    /* Close one sampling window.  The FIRST call only anchors: it closes no
     * window, so the denominator never counts it. */
    void sample(uint64_t now_us, const uint64_t snap[LANE_N])
    {
        if (!have_prev_) {
            have_prev_ = true;
            prev_us_ = first_us_ = now_us;
            for (int i = 0; i < LANE_N; i++)
                prev_[i] = first_[i] = snap[i];
            return;
        }
        const uint64_t d_us = now_us - prev_us_;
        if (d_us == 0)
            return;

        uint64_t d[LANE_N];
        bool any = false;
        for (int i = 0; i < LANE_N; i++) {
            d[i] = snap[i] >= prev_[i] ? snap[i] - prev_[i] : 0;
            total_[i] += d[i];
            if (d[i] > 0) {
                adv_n_[i]++;
                lane_[i].hit(d[i]);
                lane_[i].witnessed();
                if (!have_adv_[i]) { have_adv_[i] = true; first_adv_us_[i] = now_us; }
                last_adv_us_[i] = now_us;
                any = true;
            }
            prev_[i] = snap[i];
        }
        if (any)
            any_adv_n_++;
        n_++;
        windows_.hit();
        windows_.witnessed();

        /* Per-window series, DEFAULT-OFF.  The summary spans the whole run, so
         * on the #1166 park arm it is partly an OUTCOME: a boot whose StartVM
         * completes goes on to do different work than one that parks.  This
         * series lets a dose be integrated over a window that ENDS BEFORE the
         * outcome is decided, so cause is measured before effect. */
        if (window_log_ < 0) {
            const char *w = getenv("NS_ARENA_WORK_WINDOW_LOG");
            window_log_ = (w && *w && strcmp(w, "0") != 0) ? 1 : 0;
        }
        if (window_log_) {
            fprintf(stderr, "[ARENA-WORK-WINDOW] n=%llu since_anchor_s=%.3f d_us=%llu",
                    (unsigned long long)n_,
                    (double)(now_us - first_us_) / 1e6,
                    (unsigned long long)d_us);
            for (int i = 0; i < LANE_N; i++)
                fprintf(stderr, " %s_per_s=%.0f", lane_spec()[i].name,
                        (double)d[i] * 1e6 / (double)d_us);
            fprintf(stderr, "\n");
        }
        prev_us_ = now_us;
    }

    bool any() const { return windows_.is_measurement(); }

    /*
     * The receipt.  Every lane prints WITH its coverage denominator, and a lane
     * that never advanced prints NON-MEASUREMENT rather than a zero.
     */
    bool report(FILE *out) const
    {
        if (!out)
            return any();
        char head[512];
        const bool live = windows_.render(head, sizeof head,
                                          "[ARENA-WORK] windows closed");
        fprintf(out, "%s\n", head);
        if (!live) {
            fprintf(out, "[ARENA-WORK] no sampling window ever closed -- guest work "
                         "was NOT measured in this run; that is not a rate of 0\n");
            return false;
        }

        const double span_s = (double)(prev_us_ - first_us_) / 1e6;
        fprintf(out, "[ARENA-WORK] span_s=%.3f windows=%llu  any-lane coverage: %llu of "
                     "%llu (%.1f%%)  [denominator = one-second windows closed]\n",
                span_s, (unsigned long long)n_, (unsigned long long)any_adv_n_,
                (unsigned long long)n_, n_ ? 100.0 * (double)any_adv_n_ / (double)n_ : 0.0);

        for (int i = 0; i < LANE_N; i++)
            report_lane(out, i, span_s);

        report_dose(out);
        return true;
    }

    /* How many lanes were ever in view.  0 => the whole receipt is a
     * NON-MEASUREMENT; >1 => there is NO SINGLE "the rate" and the receipt
     * refuses to invent one (see report_dose()). */
    int live_lanes() const
    {
        int n = 0;
        for (int i = 0; i < LANE_N; i++)
            if (adv_n_[i] != 0)
                n++;
        return n;
    }

    /* The dose for ONE NAMED lane, over THAT LANE'S OWN covered span (first
     * advance -> last advance), never over the whole run length.  The caller
     * must name the lane: there is deliberately no "pick the best one" here.
     *
     * WHY THERE IS NO "PICK THE BEST ONE".  There was, in the first version of
     * this header: it chose the lane with the most coverage, breaking ties on
     * total.  The #1166 ladder then MEASURED that rule selecting `interp-insn`
     * on the fast arms and `ijit-dispatch` on the slow ones -- so the single
     * headline silently changed UNITS (instructions vs sessions) between the
     * arms of the very comparison it was built for.  A headline that changes
     * its unit with the data is the failure this instrument exists to prevent,
     * so the rule was deleted rather than tuned. */
    bool lane_rate(int lane, double *rate_out, double *covered_s_out) const
    {
        if (lane < 0 || lane >= LANE_N || adv_n_[lane] == 0)
            return false;
        const double cov_s = (double)(last_adv_us_[lane] - first_adv_us_[lane]) / 1e6;
        if (covered_s_out) *covered_s_out = cov_s;
        if (rate_out)
            *rate_out = cov_s > 0.0 ? (double)total_[lane] / cov_s : 0.0;
        return true;
    }

    /* Coverage of one lane as a FRACTION.  Denominator-bearing by construction:
     * the two integers behind it are only ever printed together, by
     * report_lane().  There is no accessor that hands out a lane's bare count. */
    double coverage(int lane) const
    {
        if (lane < 0 || lane >= LANE_N || n_ == 0)
            return 0.0;
        return (double)adv_n_[lane] / (double)n_;
    }

    uint64_t windows_closed() const { return n_; }

private:
    static ns_instrument::Measure lane_measure(int i)
    {
        return ns_instrument::Measure("NS_ARENA_WORK", lane_spec()[i].unit,
                                      "one-second windows in which THIS lane advanced");
    }

    void report_lane(FILE *out, int i, double span_s) const
    {
        char buf[640];
        char label[160];
        snprintf(label, sizeof label, "[ARENA-WORK] lane %-14s", lane_spec()[i].name);
        const bool live = lane_[i].render(buf, sizeof buf, label);
        fprintf(out, "%s\n", buf);
        if (!live) {
            fprintf(out, "[ARENA-WORK]   ^ lane %s was BLIND for this whole run "
                         "(advanced in 0 of %llu windows). Not a rate of 0.\n",
                    lane_spec()[i].name, (unsigned long long)n_);
            return;
        }
        const double cov_s = (double)(last_adv_us_[i] - first_adv_us_[i]) / 1e6;
        fprintf(out, "[ARENA-WORK]   coverage %llu of %llu windows (%.1f%%)  "
                     "in-view %.3fs..%.3fs (covered_s=%.3f)  rate_over_covered=%.0f/s  "
                     "rate_over_run=%.0f/s\n",
                (unsigned long long)adv_n_[i], (unsigned long long)n_,
                100.0 * (double)adv_n_[i] / (double)n_,
                (double)(first_adv_us_[i] - first_us_) / 1e6,
                (double)(last_adv_us_[i] - first_us_) / 1e6, cov_s,
                cov_s > 0.0 ? (double)total_[i] / cov_s : 0.0,
                span_s > 0.0 ? (double)total_[i] / span_s : 0.0);
        if (adv_n_[i] * 10 < n_ * 9) {
            fprintf(out, "[ARENA-WORK]   *** rate_over_run IS NOT THIS LANE'S RATE ***: "
                         "the lane was in view for %.1f%% of the run, so that figure is "
                         "(work it could see) / (whole run length). Quote "
                         "rate_over_covered, and name the lane.\n",
                    100.0 * (double)adv_n_[i] / (double)n_);
        }
    }

    void report_dose(FILE *out) const
    {
        const int live = live_lanes();
        if (live == 0) {
            fprintf(out, "[ARENA-WORK] DOSE = NON-MEASUREMENT: no lane advanced in any "
                         "window. The guest was never in view of this counter.\n");
            return;
        }
        if (live == 1) {
            for (int i = 0; i < LANE_N; i++) {
                double rate = 0.0, cov = 0.0;
                if (!lane_rate(i, &rate, &cov))
                    continue;
                fprintf(out, "[ARENA-WORK] DOSE lane=%s rate=%.0f per host second over "
                             "covered_s=%.3f  unit=%s  (coverage %llu of %llu windows, "
                             "%.1f%%)  [the ONLY live lane]\n",
                        lane_spec()[i].name, rate, cov, lane_spec()[i].unit,
                        (unsigned long long)adv_n_[i], (unsigned long long)n_,
                        100.0 * (double)adv_n_[i] / (double)n_);
            }
            return;
        }
        /* MORE THAN ONE LIVE LANE: refuse to name a single rate. */
        fprintf(out,
                "[ARENA-WORK] NO SINGLE DOSE: %d lanes were in view in this run and they "
                "DO NOT SHARE A UNIT (blocks/sessions vs instructions), so there is no "
                "such thing as \"this run's rate\". A cross-run comparison MUST NAME ONE "
                "LANE and use the SAME lane in every run -- quote the per-lane "
                "rate_over_covered above. This receipt used to pick the largest lane for "
                "you; the #1166 ladder measured that rule selecting interp-insn on the "
                "fast arms and ijit-dispatch on the slow ones, i.e. silently changing "
                "units between the arms being compared, so the rule was removed.\n", live);
    }

    ns_instrument::Measure windows_;
    ns_instrument::Measure lane_[LANE_N];
    bool     have_prev_;
    uint64_t prev_us_, first_us_;
    uint64_t prev_[LANE_N], first_[LANE_N];
    uint64_t total_[LANE_N];
    uint64_t adv_n_[LANE_N];
    uint64_t first_adv_us_[LANE_N], last_adv_us_[LANE_N];
    bool     have_adv_[LANE_N];
    uint64_t n_, any_adv_n_;
    int      window_log_;
};

} /* namespace ns_arena_work */

#endif /* NS_ARENA_WORK_H */
