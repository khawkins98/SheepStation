/*
 *  ns_tick_health.h -- does the HOST 60 Hz timer actually arrive on time?
 *
 *  WHY THIS EXISTS (#1151, 2026-09-03).  Two SheepShaver processes have private COW
 *  disks and separate address spaces, so the project owner asked the right question:
 *  why should one boot's outcome depend on whether another emulator is live?  They are
 *  isolated in memory and on disk but NOT IN TIME.  The guest's 60 Hz VBL and (via the
 *  same thread) several interrupt drives are produced by tick_func(), a plain host
 *  pthread that sleeps to a deadline.  Host scheduling pressure therefore lands
 *  directly on GUEST time.  This repo already documents the extreme of that failure
 *  (CLAUDE.md, "VBL Timer Disruption from lldb": deferred host timer delivery hangs a
 *  ROM spin-wait outright).
 *
 *  Until now "was the host busy?" was recovered ARCHAEOLOGICALLY -- from `ps` snapshots
 *  and run labels -- and labels have already been wrong (a lane recorded three runs
 *  labelled `-solo` that were not).  This makes it a MEASUREMENT the run carries itself.
 *
 *  WHAT IT MEASURES -- the DOMAIN declaration, stated so a reader cannot widen it:
 *
 *      The interval between consecutive WAKE-UPS of the 60 Hz tick thread, compared
 *      against that thread's own intended deadline schedule.
 *
 *  TWO DOMAINS (#1938).  With NS_GUEST_CLOCK armed the deadline schedule is in the paced
 *  guest clock, and the legacy `lateness_us`/`over:` lines are measured in that clock.
 *  The `domain=paced` and `domain=host` lines print the same wake-ups against the paced
 *  deadline and against a projected HOST deadline (see LateDist), in every clock mode;
 *  `clock=` names the paced clock, and with clock=host the two lines are identical.
 *  A real-time claim must quote domain=host.
 *
 *  It is NOT a measure of: guest time, DEC delivery, interrupt latency to the guest,
 *  or how long the tick BODY took.  A perfectly healthy reading here is fully
 *  compatible with a guest that never receives an interrupt.  It answers exactly one
 *  question -- "did the host deliver our periodic wake-up on schedule?" -- and any
 *  sentence quoting it must carry that noun.
 *
 *  ZERO-RULE COMPLIANCE.  Every statistic here is published through
 *  ns_instrument::Measure / Bipartition (see ns_instrument_guard.h), so:
 *    - an absent [TICK-HEALTH] line, `armed=0`, and real numbers are three DIFFERENT
 *      renderings and cannot be confused;
 *    - no lateness statistic can be printed without the denominator (intervals
 *      observed) beside it -- `Measure` exposes no integer accessor, so a bare count
 *      does not compile;
 *    - a threshold that every observation falls on one side of renders as DEGENERATE,
 *      not as a comfortable zero.
 *
 *  COST.  Accounting is a handful of integer operations on one already-computed clock
 *  reading, executed 60 times a second.  measured cost is asserted by
 *  SheepShaver/src/machine/test_ns_tick_health.cpp, which fails if a deliver() call
 *  costs more than 200 ns.  At 60 Hz that is a 1.2e-5 duty cycle, which is why the
 *  ACCOUNTING is unconditional; only the periodic PRINTING is gated (stderr writes
 *  are the part that could perturb).
 *
 *  Header-only, allocation-free, no emulator dependencies.
 */

#ifndef NS_TICK_HEALTH_H
#define NS_TICK_HEALTH_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ns_instrument_guard.h"

namespace ns_tick_health {

/* Lateness histogram: 64 us bins to 8.192 ms, then power-of-two bins above, so a
 * multi-second stall still lands in a bin instead of saturating the top one.  The
 * quantiles this yields are BIN UPPER BOUNDS and are reported as "<=". */
enum {
    NS_TH_LIN_BINS = 128,          /* [0, 8192) us in 64 us steps            */
    NS_TH_LIN_STEP = 64,
    NS_TH_LIN_MAX  = NS_TH_LIN_BINS * NS_TH_LIN_STEP,   /* 8192 us          */
    NS_TH_LOG_BINS = 32,           /* [8192 us, 8192<<32 us)                 */
    NS_TH_BINS     = NS_TH_LIN_BINS + NS_TH_LOG_BINS
};

inline unsigned bin_of(uint64_t late_us) {
    if (late_us < (uint64_t)NS_TH_LIN_MAX)
        return (unsigned)(late_us / NS_TH_LIN_STEP);
    uint64_t v = late_us / NS_TH_LIN_MAX;          /* >= 1 */
    unsigned k = 0;
    while (v > 1 && k < NS_TH_LOG_BINS - 1) { v >>= 1; k++; }
    return NS_TH_LIN_BINS + k;
}

/* Exclusive upper bound of a bin, in microseconds. */
inline uint64_t bin_upper_us(unsigned b) {
    if (b < NS_TH_LIN_BINS)
        return (uint64_t)(b + 1) * NS_TH_LIN_STEP;
    unsigned k = b - NS_TH_LIN_BINS;
    return (uint64_t)NS_TH_LIN_MAX << (k + 1);
}

/* Bin upper bound at or above quantile q (0..1) of histogram `hist` holding `n`
 * observations, in us; 0 when n == 0.  CEILING, not floor: with n=100 the 99.9th
 * percentile must include the 100th observation, or a lone multi-second stall renders as
 * "p999 <= 128us" -- exactly the comfortable-number failure this instrument exists to
 * avoid. */
inline uint64_t hist_quantile_upper_us(const uint64_t *hist, uint64_t n, double q) {
    if (!n) return 0;
    const double exact = q * (double)n;
    uint64_t want = (uint64_t)exact;
    if ((double)want < exact) want++;
    if (want == 0) want = 1;
    if (want > n) want = n;
    uint64_t acc = 0;
    for (unsigned b = 0; b < NS_TH_BINS; b++) {
        acc += hist[b];
        if (acc >= want)
            return bin_upper_us(b);
    }
    return bin_upper_us(NS_TH_BINS - 1);
}

/*
 * HOST-DOMAIN lateness (#1938 decision step 4, "un-circularise the instruments").
 *
 * WHY.  With NS_GUEST_CLOCK armed the tick loop sleeps to deadlines in the PACED guest
 * clock, and the legacy lateness lines measure the wake-up in that same clock.  That is
 * the right question for "how late did the GUEST see its tick", but it is circular as a
 * real-time check: a clock that stops across a host stall (clamp) or runs slow (cpu) makes
 * its own lateness look perfect.  This accumulator is fed with the HOST clock at wake-up
 * against a HOST deadline, so every clock mode reports lateness in both domains.
 *
 * The host deadline is PROJECTED when the deadline is scheduled: host_now + (paced_deadline
 * - paced_now), i.e. when the tick would fall due if the paced clock ran at wall rate from
 * there.  Paced time never runs faster than wall, so host lateness >= paced lateness up to
 * clock-read skew, and the difference is the real time the paced clock did not credit
 * during the wait (a clamp clip, cpu-mode descheduling) plus scheduling latency.  Unarmed,
 * paced == host and the projection is the deadline itself, so both lines are identical.
 *
 * WHAT IT IS NOT: a measure of guest time, or of lateness accumulated BEFORE the deadline
 * was scheduled (each period re-projects from its own start, so a clock that lost time in
 * an earlier period does not carry that loss forward here).
 */
struct LateDist {
    uint64_t n, sum_us, max_us, early;
    uint64_t over[4];
    uint64_t hist[NS_TH_BINS];

    LateDist() : n(0), sum_us(0), max_us(0), early(0) {
        for (unsigned i = 0; i < 4; i++) over[i] = 0;
        for (unsigned i = 0; i < NS_TH_BINS; i++) hist[i] = 0;
    }
    void observe(uint64_t now_us, uint64_t deadline_us, const uint32_t thr[4]) {
        n++;
        if (now_us < deadline_us) { early++; hist[0]++; return; }
        const uint64_t late = now_us - deadline_us;
        sum_us += late;
        if (late > max_us) max_us = late;
        hist[bin_of(late)]++;
        for (unsigned i = 0; i < 4; i++)
            if (late > thr[i]) over[i]++;
    }
};

/*
 * One tick thread's delivery health.
 *
 *   TickHealth th(16625);
 *   ... each wake-up, with `now` = host clock and `deadline` = the intended one:
 *   th.deliver(now, deadline);
 *   ... at exit:
 *   th.report(stderr);
 */
class TickHealth {
public:
    explicit TickHealth(uint32_t intended_us)
        : intended_us_(intended_us ? intended_us : 1),
          delivered_("NS_TICK_HEALTH", "intervals late by > threshold",
                     "tick-thread wake-ups observed"),
          split_("NS_TICK_HEALTH", "wake-up lateness us", "ON-TIME", "LATE",
                 kLateThresholdUs),
          first_us_(0), last_us_(0), have_first_(false),
          late_sum_us_(0), late_max_us_(0), late_max_at_us_(0),
          early_(0), resyncs_(0), inhibited_(0), inject_extra_us_(0),
          clock_("host")
    {
        for (unsigned i = 0; i < NS_TH_BINS; i++)
            hist_[i] = 0;
        for (unsigned i = 0; i < kNThresholds; i++)
            over_[i] = 0;
    }

    /* The primary LATE threshold, in microseconds.  Chosen as one whole intended
     * period rounded down to 16 ms: a wake-up later than this means the guest has
     * MISSED a VBL slot outright, not merely jittered inside one. */
    enum { kLateThresholdUs = 16000 };
    enum { kNThresholds = 4 };
    static uint32_t threshold_us(unsigned i) {
        static const uint32_t t[kNThresholds] = { 1000, 5000, 16000, 50000 };
        return t[i < kNThresholds ? i : kNThresholds - 1];
    }

    /*
     * Record one wake-up.  `now_us` is the host clock at the moment the tick body is
     * about to run; `deadline_us` is the deadline this iteration was sleeping to.
     * Lateness is now - deadline, floored at 0 (an early return from the host sleep
     * is counted separately rather than folded in as a negative).
     */
    void deliver(uint64_t now_us, uint64_t deadline_us) {
        deliver_dual(now_us, deadline_us, now_us, deadline_us);
    }

    /*
     * Record one wake-up in BOTH domains (#1938).  `paced_*` feed the legacy lines (the
     * clock the deadline was scheduled in: the paced guest clock when NS_GUEST_CLOCK is
     * armed, the host clock otherwise); `host_*` feed only the host-domain line.  Unarmed
     * callers pass the same pair twice (deliver() above), which makes the two domain lines
     * identical by construction.
     */
    void deliver_dual(uint64_t now_us, uint64_t deadline_us,
                      uint64_t host_now_us, uint64_t host_deadline_us) {
        static const uint32_t thr[kNThresholds] = { 1000, 5000, 16000, 50000 };
        host_.observe(host_now_us, host_deadline_us, thr);
        if (!have_first_) { first_us_ = now_us; have_first_ = true; }
        last_us_ = now_us;

        delivered_.witnessed();                 /* the denominator, always */

        if (now_us < deadline_us) {
            early_++;
            hist_[0]++;
            split_.observe(0);
            return;
        }
        const uint64_t late = now_us - deadline_us;
        late_sum_us_ += late;
        if (late > late_max_us_) { late_max_us_ = late; late_max_at_us_ = now_us; }
        hist_[bin_of(late)]++;
        split_.observe(late);
        for (unsigned i = 0; i < kNThresholds; i++)
            if (late > threshold_us(i)) over_[i]++;
        if (late > (uint64_t)kLateThresholdUs)
            delivered_.hit();
    }

    /* Name the clock the legacy (paced) lines were measured in: "host" when no guest
     * clock is armed, else the NS_GUEST_CLOCK mode.  Must be a string literal (stored,
     * not copied); set once before the first wake-up. */
    void set_clock(const char *clock) { clock_ = clock && *clock ? clock : "host"; }

    /* The tick loop gave up on its schedule and restarted it from `now` -- i.e. it
     * SILENTLY ABSORBED a stall longer than one period.  Counting these is the whole
     * point: without it, a resync makes the next interval look perfect. */
    void resync() { resyncs_++; }
    /* Wake-ups where the body was suppressed (tick_inhibit). */
    void inhibit() { inhibited_++; }
    /* Microseconds of lateness this process injected on purpose (see the injector). */
    void note_injected(uint64_t us) { inject_extra_us_ += us; }

    bool any() const { return delivered_.is_measurement(); }
    uint64_t wake_ups() const { return delivered_.witness_count(); }

    /* Bin upper bound at or above quantile q (0..1), in us; 0 when no data. */
    uint64_t quantile_upper_us(double q) const {
        return hist_quantile_upper_us(hist_, delivered_.witness_count(), q);
    }
    /* The same, over the HOST-domain distribution. */
    uint64_t host_quantile_upper_us(double q) const {
        return hist_quantile_upper_us(host_.hist, host_.n, q);
    }

    /*
     * Print the receipt.  Returns true iff real numbers were printed.
     *
     * Rendering contract (three distinguishable states, never two):
     *   - no [TICK-HEALTH] line at all      -> the run predates/omits the instrument
     *   - "[TICK-HEALTH] NON-MEASUREMENT..."-> the tick thread never woke; NOT "0 late"
     *   - numbers                            -> always with the denominator beside them
     */
    bool report(FILE *out, const char *tag) const {
        if (!out) return any();
        char head[512];
        char label[128];
        snprintf(label, sizeof label, "[TICK-HEALTH] %s late", tag ? tag : "tick60");
        const bool live = delivered_.render(head, sizeof head, label);
        fprintf(out, "%s\n", head);
        if (!live) {
            fprintf(out, "[TICK-HEALTH] the tick thread produced NO wake-ups in this "
                         "run -- every statistic below is withheld, and none of them "
                         "is a 0\n");
            return false;
        }
        const uint64_t n = delivered_.witness_count();
        const double span_s = (double)(last_us_ - first_us_) / 1e6;
        fprintf(out,
                "[TICK-HEALTH] intended_us=%u wake_ups=%llu span_s=%.3f "
                "observed_hz=%.3f nominal_hz=%.3f\n",
                (unsigned)intended_us_, (unsigned long long)n, span_s,
                span_s > 0.0 ? (double)(n - 1) / span_s : 0.0,
                1e6 / (double)intended_us_);
        fprintf(out,
                "[TICK-HEALTH] lateness_us mean=%.1f max=%llu p50<=%llu p90<=%llu "
                "p99<=%llu p999<=%llu  (denominator=%llu wake-ups)\n",
                (double)late_sum_us_ / (double)n,
                (unsigned long long)late_max_us_,
                (unsigned long long)quantile_upper_us(0.50),
                (unsigned long long)quantile_upper_us(0.90),
                (unsigned long long)quantile_upper_us(0.99),
                (unsigned long long)quantile_upper_us(0.999),
                (unsigned long long)n);
        fprintf(out, "[TICK-HEALTH] over:");
        for (unsigned i = 0; i < kNThresholds; i++)
            fprintf(out, " >%ums=%llu", (unsigned)(threshold_us(i) / 1000),
                    (unsigned long long)over_[i]);
        fprintf(out, " of %llu  early=%llu resyncs=%llu inhibited=%llu "
                     "injected_us=%llu\n",
                (unsigned long long)n, (unsigned long long)early_,
                (unsigned long long)resyncs_, (unsigned long long)inhibited_,
                (unsigned long long)inject_extra_us_);
        /* #1938: both domains, every clock mode, as key=value lines ADDED after the
         * legacy ones (whose text parsers already key on and must not move).  The token
         * names avoid "lateness_us mean=" and ">16ms=" so no legacy regex matches them. */
        report_domain(out, "paced", n, late_sum_us_, late_max_us_, early_, over_, hist_);
        report_domain(out, "host", host_.n, host_.sum_us, host_.max_us, host_.early,
                      host_.over, host_.hist);
        /* The discrimination check: if every wake-up landed on one side of the LATE
         * threshold, say so instead of printing a comfortable zero for the other. */
        split_.report(out);
        if (resyncs_)
            fprintf(out,
                    "[TICK-HEALTH] WARNING %llu schedule RESYNCs -- the tick loop "
                    "abandoned its deadline schedule that many times after a stall "
                    "longer than one period. Those stalls are NOT in the lateness "
                    "distribution above; they were absorbed.\n",
                    (unsigned long long)resyncs_);
        return true;
    }

private:
    /* One domain line.  `clock=` names the clock the PACED domain was measured in; with
     * clock=host the two lines are the same measurement printed twice, which is the
     * point: a parser can read domain=host in every mode without branching on it. */
    void report_domain(FILE *out, const char *domain, uint64_t n, uint64_t sum,
                       uint64_t max, uint64_t early, const uint64_t *over,
                       const uint64_t *hist) const {
        fprintf(out,
                "[TICK-HEALTH] domain=%s clock=%s late_mean_us=%.1f late_max_us=%llu "
                "late_p50_us<=%llu late_p90_us<=%llu late_p99_us<=%llu "
                "late_p999_us<=%llu late_over_1ms=%llu late_over_5ms=%llu "
                "late_over_16ms=%llu late_over_50ms=%llu early=%llu wake_ups=%llu\n",
                domain, clock_, n ? (double)sum / (double)n : 0.0,
                (unsigned long long)max,
                (unsigned long long)hist_quantile_upper_us(hist, n, 0.50),
                (unsigned long long)hist_quantile_upper_us(hist, n, 0.90),
                (unsigned long long)hist_quantile_upper_us(hist, n, 0.99),
                (unsigned long long)hist_quantile_upper_us(hist, n, 0.999),
                (unsigned long long)over[0], (unsigned long long)over[1],
                (unsigned long long)over[2], (unsigned long long)over[3],
                (unsigned long long)early, (unsigned long long)n);
    }

    uint32_t intended_us_;
    ns_instrument::Measure delivered_;
    ns_instrument::Bipartition split_;
    uint64_t first_us_, last_us_;
    bool have_first_;
    uint64_t late_sum_us_, late_max_us_, late_max_at_us_;
    uint64_t early_, resyncs_, inhibited_, inject_extra_us_;
    uint64_t over_[kNThresholds];
    uint64_t hist_[NS_TH_BINS];
    LateDist host_;       /* #1938: the same wake-ups against a HOST deadline */
    const char *clock_;   /* the clock the legacy (paced) lines were measured in */
};

/* ---------------------------------------------------------------- RateHealth */

/*
 * THE SECOND CHANNEL.  TickHealth above measures JITTER: when the host tick arrives
 * relative to when it was due.  That is not the only way host load reaches the guest,
 * and per docs/newworld-boot/I1151-TIMING-DONOR-STUDY.md sec 4.2 it is probably not
 * the dominant one:
 *
 *     Under host contention our CPU thread retires FEWER GUEST BLOCKS PER HOST SECOND,
 *     while TB, DEC and the 60 Hz tick advance at an unchanged host rate.  From the
 *     guest's point of view the CPU got slower while the clock did not.
 *
 * That is monotone, needs no missed tick at all, and has a completely different
 * signature.  A dropped-tick counter reading a comfortable zero is fully compatible
 * with a guest being starved this way -- which is precisely the failure mode this
 * campaign keeps hitting, so both channels are measured, separately and side by side.
 *
 * TWO SIGNALS, deliberately, because they have different coverage:
 *
 *   blocks/s   -- guest work retired per host second.  DOMAIN: PPC block dispatches
 *                 counted by the diag region profiler (JIT + interpreter lanes).  This
 *                 is the guest-facing quantity, but it does not claim to cover every
 *                 execution lane in the process.
 *   cpu/wall   -- process CPU seconds consumed per wall second (getrusage RUSAGE_SELF,
 *                 all threads).  DOMAIN: host scheduling, TOTAL coverage, no guest
 *                 semantics.  This is the CAUSE side: on an oversubscribed host it
 *                 falls because our threads are not being run.
 *
 * A rate claim wants both to move together.  blocks/s alone can fall because the guest
 * changed what it is doing; cpu/wall alone can fall because the guest went idle.
 *
 * SCOPE NOTE, carried deliberately: ledger row 1151-WRONG-DURATION measured the park
 * NS_TIME_SCALE-INVARIANT, which is a real prior negative against the rate channel
 * mattering to THIS park.  NS_TIME_SCALE and host contention are not the same stimulus
 * (scale inflates the guest clock while leaving VBL cadence at true 60 Hz), so the null
 * constrains this channel without closing it.  Nothing here reopens that row.
 */
class RateHealth {
public:
    RateHealth()
        : windows_("NS_TICK_HEALTH_RATE", "sampling windows below half the median rate",
                   "one-second sampling windows closed"),
          have_prev_(false), prev_us_(0), prev_blocks_(0), prev_cpu_us_(0),
          first_us_(0), first_blocks_(0), first_cpu_us_(0),
          min_bps_(0), max_bps_(0), sum_bps_(0),
          min_duty_(0.0), max_duty_(0.0), sum_duty_(0.0), window_log_(-1), adv_n_(0), last_adv_us_(0), n_(0) {}

    /* Close one sampling window.  `blocks` is a monotonically increasing guest-work
     * counter; `cpu_us` is process CPU microseconds so far.  The FIRST call only
     * anchors -- it closes no window, so the denominator never counts it. */
    void sample(uint64_t now_us, uint64_t blocks, uint64_t cpu_us) {
        if (!have_prev_) {
            have_prev_ = true;
            prev_us_ = first_us_ = now_us;
            prev_blocks_ = first_blocks_ = blocks;
            prev_cpu_us_ = first_cpu_us_ = cpu_us;
            return;
        }
        const uint64_t d_us = now_us - prev_us_;
        if (d_us == 0) return;
        const uint64_t d_blocks = blocks >= prev_blocks_ ? blocks - prev_blocks_ : 0;
        const uint64_t d_cpu = cpu_us >= prev_cpu_us_ ? cpu_us - prev_cpu_us_ : 0;
        const uint64_t bps = (uint64_t)((double)d_blocks * 1e6 / (double)d_us);
        const double duty = (double)d_cpu / (double)d_us;
        if (n_ == 0) { min_bps_ = max_bps_ = bps; min_duty_ = max_duty_ = duty; }
        else {
            if (bps < min_bps_) min_bps_ = bps;
            if (bps > max_bps_) max_bps_ = bps;
            if (duty < min_duty_) min_duty_ = duty;
            if (duty > max_duty_) max_duty_ = duty;
        }
        sum_bps_ += bps;
        sum_duty_ += duty;
        n_++;
        /* #1166: how many closed windows did the COUNTED LANE actually advance in?
         * See report()'s lane-coverage block for why a rate with no such denominator
         * is not a rate. */
        if (d_blocks > 0) { adv_n_++; last_adv_us_ = now_us; }
        windows_.witnessed();
        /* #1166 dose-response: per-window series, DEFAULT-OFF (NS_RATE_WINDOW_LOG=1).
         * WHY: the summary above spans the WHOLE run, so on this arm it is partly an
         * OUTCOME -- a boot whose StartVM completes goes on to do different (and much
         * more) guest work than one that parks, which inflates its own blocks_per_s.
         * Using that as the "dose" in a dose-response would bias the test toward
         * CONFIRMING the rate channel.  This series lets the dose be integrated over a
         * window that ENDS BEFORE the outcome is decided (the observed latches on this
         * arm are 7.5-24.1 s), so cause is measured before effect.
         * ALTERNATIVE REJECTED: re-deriving an early rate from the existing mean/min/max
         * -- they carry no time ordering at all.
         * Cost: one fprintf per closed one-second window (~150 per run), and it is
         * armed IDENTICALLY on every arm of the experiment, so it cancels.
         * See docs/newworld-boot/I1166-RATE-DOSE-RESPONSE.md and issue #1166. */
        if (window_log_ < 0) {
            const char *wv = getenv("NS_RATE_WINDOW_LOG");
            window_log_ = (wv && *wv && strcmp(wv, "0") != 0) ? 1 : 0;
        }
        if (window_log_) {
            fprintf(stderr,
                    "[RATE-WINDOW] n=%llu since_anchor_s=%.3f d_us=%llu "
                    "cum_blocks=%llu blocks_per_s=%llu cpu_per_wall=%.3f\n",
                    (unsigned long long)n_,
                    (double)(now_us - first_us_) / 1e6,
                    (unsigned long long)d_us,
                    (unsigned long long)(blocks >= first_blocks_ ? blocks - first_blocks_ : 0),
                    (unsigned long long)bps, duty);
        }
        prev_us_ = now_us; prev_blocks_ = blocks; prev_cpu_us_ = cpu_us;
    }

    bool any() const { return windows_.is_measurement(); }

    bool report(FILE *out) const {
        if (!out) return any();
        char head[512];
        const bool live = windows_.render(head, sizeof head,
                                          "[RATE-HEALTH] starved windows");
        fprintf(out, "%s\n", head);
        if (!live) {
            fprintf(out, "[RATE-HEALTH] no sampling window ever closed -- the rate "
                         "channel was NOT measured in this run; that is not a rate "
                         "of 0\n");
            return false;
        }
        const double span_s = (double)(prev_us_ - first_us_) / 1e6;
        const uint64_t d_blocks = prev_blocks_ - first_blocks_;
        const uint64_t d_cpu = prev_cpu_us_ - first_cpu_us_;
        fprintf(out,
                "[RATE-HEALTH] windows=%llu span_s=%.3f blocks=%llu "
                "overall_blocks_per_s=%.0f\n",
                (unsigned long long)n_, span_s, (unsigned long long)d_blocks,
                span_s > 0.0 ? (double)d_blocks / span_s : 0.0);
        fprintf(out,
                "[RATE-HEALTH] per_window blocks_per_s mean=%.0f min=%llu max=%llu "
                "(denominator=%llu windows)\n",
                (double)sum_bps_ / (double)n_,
                (unsigned long long)min_bps_, (unsigned long long)max_bps_,
                (unsigned long long)n_);
        fprintf(out,
                "[RATE-HEALTH] cpu_per_wall mean=%.3f min=%.3f max=%.3f overall=%.3f "
                "(denominator=%llu windows; RUSAGE_SELF, all threads)\n",
                sum_duty_ / (double)n_, min_duty_, max_duty_,
                span_s > 0.0 ? (double)d_cpu / 1e6 / span_s : 0.0,
                (unsigned long long)n_);
        report_lane_coverage(out, span_s);
        return true;
    }

/* #1166 -- THE DENOMINATOR THE RATE RECEIPT WAS MISSING.
     *
     * WHY THIS EXISTS.  `blocks` comes from SheepGuestWorkBlocks(), which sums the ten
     * diag-region counters.  Its own DOMAIN note says it "is NOT a claim to cover every
     * execution lane in the process" -- and on the #1151 NewWorld VM-on park the guest
     * LEAVES those lanes about five seconds in, when it enters the arena.  Measured
     * (docs/newworld-boot/I1166-RATE-DOSE-RESPONSE.md): `cum_blocks` freezes and 142 of
     * 147 one-second windows contribute a hard ZERO, while cpu_per_wall holds at ~1.03
     * and [FRAMEW] WITNESS records 1.37e9 dispatch-hook calls out to t=147.963s.  The
     * guest is running flat out; this counter cannot see it.
     *
     * The consequence is worse than noise.  Both gate arms do the SAME total counted
     * work over the SAME fixed run length, so overall_blocks_per_s is pinned near 5.2e5
     * no matter how fast the guest runs -- it read 521,022 vs 512,824 (1.6% apart) for
     * two arms whose real speed differed by 22%.  A lane that used it to decide whether
     * a rate stimulus had landed would be reading a near-constant.
     *
     * FALSIFICATION-LEDGER's standing rule already covers this case: "a diagnostic that
     * can report zero must, in the same run and on the same arm, report a liveness
     * quantity that is non-zero whenever the instrument could have seen anything -- and
     * when that quantity is zero it must print NON-MEASUREMENT, never 0."  The rate
     * receipt HAD a guard, but its denominator was "one-second windows closed", which
     * stays comfortably live while the guest is entirely out of view.  This is the right
     * denominator: windows in which the counted lane actually advanced.
     *
     * It does NOT fix the coverage gap -- counting the arena lane is a separate change
     * with a hot-path cost to argue.  It makes the gap VISIBLE in every run, which is
     * what stops the next lane quoting a rate the number cannot carry. */
    void report_lane_coverage(FILE *out, double span_s) const {
        const double frac = n_ ? (double)adv_n_ / (double)n_ : 0.0;
        fprintf(out,
                "[RATE-HEALTH] lane coverage: the counted lane advanced in %llu of %llu "
                "windows (%.1f%%)  [denominator = one-second windows closed]\n",
                (unsigned long long)adv_n_, (unsigned long long)n_, frac * 100.0);
        if (adv_n_ == 0) {
            fprintf(out,
                    "[RATE-HEALTH] NON-MEASUREMENT: the counted lane never advanced in "
                    "any window.  The figures above are NOT a guest rate of 0 -- the "
                    "guest was never in view of this counter.\n");
            return;
        }
        if (frac < 0.90) {
            const double quiet_from = (double)(last_adv_us_ - first_us_) / 1e6;
            fprintf(out,
                    "[RATE-HEALTH] *** overall_blocks_per_s IS NOT THIS RUN'S RATE ***: "
                    "the counted lane went quiet at %.3fs and %llu of %llu windows "
                    "contributed a hard zero, so it is (work done before then) / (whole "
                    "run length).  Both terms are near-fixed on the #1151 park arm, which "
                    "makes it insensitive to guest speed.  Use blocks/t_quiet over the "
                    "counted phase, and see SheepGuestWorkBlocks()'s DOMAIN note.\n",
                    quiet_from, (unsigned long long)(n_ - adv_n_), (unsigned long long)n_);
        }
        (void)span_s;
    }

private:
    ns_instrument::Measure windows_;
    bool have_prev_;
    uint64_t prev_us_, prev_blocks_, prev_cpu_us_;
    uint64_t first_us_, first_blocks_, first_cpu_us_;
    uint64_t min_bps_, max_bps_, sum_bps_;
    double min_duty_, max_duty_, sum_duty_;
    int window_log_;  /* #1166: -1 unresolved, 0 off, 1 on */
    uint64_t adv_n_;        /* #1166: windows in which the counted lane advanced */
    uint64_t last_adv_us_;  /* #1166: when it last advanced */
    uint64_t n_;
};

/* ------------------------------------------------------------------ Injector */

/*
 * DELIBERATE LATENESS INJECTION -- a cheap, deterministic, n=1 substitute for
 * "boot a second 640 MB guest to starve the first".
 *
 * WHY THIS SHAPE.  Booting a second emulator is expensive, non-deterministic, and
 * pollutes the host for every other lane; and it manipulates a PROXY (CPU contention)
 * for the variable we actually care about (timer lateness).  This knob manipulates the
 * MECHANISM directly: it delays the tick thread's wake-up by a configured amount, so
 * "what does the guest do when its 60 Hz tick is 50 ms late?" becomes directly askable
 * on an idle host with one boot.
 *
 *   NS_TICK_LATE_INJECT_US=N      add N us of extra sleep before the tick body
 *   NS_TICK_LATE_INJECT_EVERY=M   ... on every Mth wake-up (default 1 = every one)
 *   NS_TICK_LATE_INJECT_AFTER=S   ... and only after S seconds of run time (default 0)
 *
 * DEFAULT-OFF.  Unset = zero extra sleep and one predicted-not-taken branch per tick.
 * The injected microseconds are counted into the TickHealth receipt, so a run cannot
 * claim an injection it did not perform, and the receipt's own lateness distribution
 * is the injector's positive control.
 */
class LateInjector {
public:
    LateInjector()
        : arming_("NS_TICK_LATE_INJECT_US",
                  "NS_TICK_LATE_INJECT_US names a positive microsecond delay"),
          us_(0), every_(1), after_s_(0), applied_(0), total_us_(0),
          delivered_us_(0) {}

    /* `getenv_fn` is injected so the unit test can drive this without setenv. */
    void configure(const char *us, const char *every, const char *after) {
        const bool requested = us && *us;
        arming_.request(requested);
        if (!requested) return;
        long v = strtol(us, 0, 0);
        if (v <= 0) {
            arming_.refuse("NS_TICK_LATE_INJECT_US parsed to a non-positive value");
            return;
        }
        us_ = (uint64_t)v;
        every_ = 1;
        if (every && *every) {
            long e = strtol(every, 0, 0);
            if (e > 1) every_ = (uint64_t)e;
        }
        after_s_ = 0;
        if (after && *after) {
            long a = strtol(after, 0, 0);
            if (a > 0) after_s_ = (uint64_t)a;
        }
        arming_.arm();
    }

    bool armed() const { return arming_.armed(); }
    uint64_t period_us() const { return us_; }
    uint64_t every() const { return every_; }
    uint64_t after_s() const { return after_s_; }

    /* Extra microseconds to sleep on wake-up number `tick` (1-based), `elapsed_s`
     * seconds into the run.  0 when not armed or not due. */
    uint64_t extra_us(uint64_t tick, uint64_t elapsed_s) {
        if (!arming_.armed()) return 0;
        if (elapsed_s < after_s_) return 0;
        if (every_ > 1 && (tick % every_) != 0) return 0;
        applied_++;
        total_us_ += us_;
        return us_;
    }

    void banner(FILE *out) const {
        if (!out) return;
        if (!arming_.armed()) return;
        fprintf(out,
                "[TICK-INJECT] ARMED (DIAGNOSTIC): +%lluus on every %llu%s wake-up "
                "after %llus -- the host tick is being made late ON PURPOSE. This "
                "must never be set in a run quoted as a baseline.\n",
                (unsigned long long)us_, (unsigned long long)every_,
                every_ == 1 ? "" : "th", (unsigned long long)after_s_);
        fflush(out);
    }

    /* The ARMING receipt -- printed in ALL THREE states, always.  Scoped to this
     * instrument rather than calling ns_instrument::emit_receipts(), which would
     * also print every other lane's registrations into a log they do not own. */
    void receipt(FILE *out) const { arming_.emit(out); }

    /* The MEASURED sleep actually performed for one injection.  Recorded
     * separately from the REQUESTED amount because they came apart: see
     * note_delivered()'s comment.  A receipt that prints only what it asked for
     * is not a measurement. */
    void note_delivered(uint64_t us) { delivered_us_ += us; }

    void report(FILE *out) const {
        if (!out) return;
        if (!arming_.armed()) return;
        fprintf(out, "[TICK-INJECT] applied=%llu injections requested=%lluus "
                     "delivered=%lluus (configured +%lluus every %llu)\n",
                (unsigned long long)applied_, (unsigned long long)total_us_,
                (unsigned long long)delivered_us_,
                (unsigned long long)us_, (unsigned long long)every_);
        /* WHY THIS WARNING EXISTS (#1151, 2026-09-04).  The burst-preemption lane
         * asked for 3,000,000us bursts and this receipt reported 81,000,000us of
         * injection while the run's own [TICK-HEALTH] line read 1.55ms mean
         * lateness, >16ms=0 and resyncs=0 -- i.e. the injector claimed a stimulus
         * it had not delivered.  Cause: Delay_usec() is documented and built for
         * "<1 second" (timer_unix.cpp), and on macOS its USE_NANOSLEEP path sets
         * tv_sec=0, tv_nsec=usec*1000, so any request >= 1s is an INVALID timespec
         * that nanosleep rejects with EINVAL and sleeps ZERO.  The call site now
         * chunks the sleep and measures it; this line is the receipt that the
         * chunking worked.  Never delete it: it is the guard that turns a silent
         * non-stimulus back into a loud one. */
        if (delivered_us_ * 10 < total_us_ * 9)
            fprintf(out, "[TICK-INJECT] WARNING: DELIVERED ONLY %.1f%% OF THE "
                         "REQUESTED DELAY -- the stimulus was NOT delivered and "
                         "any arm using it is VOID, not inert.\n",
                    total_us_ ? 100.0 * (double)delivered_us_ / (double)total_us_
                              : 0.0);
    }

private:
    ns_instrument::Arming arming_;
    uint64_t us_, every_, after_s_, applied_, total_us_, delivered_us_;
};

}  /* namespace ns_tick_health */

#endif  /* NS_TICK_HEALTH_H */
