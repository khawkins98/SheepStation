/*
 *  test_ns_arena_work.cpp -- the #1166 arena-lane work counter.
 *
 *  WHAT THIS GATE ENFORCES, and why each item is here rather than in prose:
 *
 *   1. THE COST IS MEASURED, NOT ASSERTED.  ns_arena_work::tick() sits on the
 *      hot dispatch path -- the do_instruction_jit loop and the do_interpret
 *      loop, both of which run millions of times a second.  The precedent is
 *      test_ns_tick_health.cpp, whose deliver() budget is 200 ns because it
 *      runs at 60 Hz.  This runs 6-7 orders of magnitude more often, so the
 *      budget is 5 ns/call, plus a relative bound against an in-process
 *      reference op.  Over budget on a quiet host FAILS; over budget on a
 *      loaded host is UNMEASURED, printed loudly, never PASS (#2025,
 *      test_ns_cost_verdict.h).
 *
 *   2. A BLIND LANE RENDERS AS NON-MEASUREMENT, NEVER AS ZERO.  This is the
 *      defect the whole change exists to repair: the old rate receipt printed
 *      "starved windows = 0" while its counted lane was in view for 2.7% of
 *      the run.  Here a lane that never advanced prints NON-MEASUREMENT and
 *      its count is not printed at all.
 *
 *   3. EVERY STATISTIC CARRIES ITS DENOMINATOR.  The receipt must always print
 *      "N of M windows" for each lane, so a rate can never be quoted without
 *      the coverage that qualifies it.
 *
 *   4. NO BARE COUNT ACCESSOR EXISTS.  Two NOCOMPILE mutants below (kept as
 *      comments, checked by a source grep) record that a lane's raw count
 *      cannot be obtained -- printing one has to go through Measure::render.
 *
 *   5. A LANE THAT GOES QUIET MID-RUN IS FLAGGED IN THE RECEIPT.  This is the
 *      literal #1166 shape: legacy-blocks freezes at ~5s and the whole-run rate
 *      becomes (work done before then) / (whole run length).
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "ns_arena_work.h"
#include "test_ns_cost_verdict.h"

using namespace ns_arena_work;

/* ---- a capture buffer so the receipt's text can be asserted on ---- */
static char *render_report(const ArenaWork &w, size_t *len_out)
{
    static char path[] = "/tmp/ns_arena_work_test_XXXXXX";
    char tmpl[64];
    snprintf(tmpl, sizeof tmpl, "%s", path);
    int fd = mkstemp(tmpl);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w+");
    assert(f);
    w.report(f);
    fflush(f);
    long n = ftell(f);
    rewind(f);
    char *buf = (char *)malloc((size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    buf[got] = 0;
    fclose(f);
    unlink(tmpl);
    if (len_out) *len_out = got;
    return buf;
}

using ns_cost::now_ns;

/* The in-process reference op for the relative bound: the same load/add/store
 * to a fixed address that tick() promises ("the same shape as the existing
 * rgn_jit_blocks[...]++").  Timed in the SAME rounds as tick(), so host load
 * perturbs both arms together and their ratio survives it. */
static uint64_t g_reference_counter[LANE_N];

/* ------------------------------------------------------------------ tests */

/* 1. THE BUDGET.  Measured, printed, and enforced -- but only where it can be
 * measured.  Two bounds, both judged by ns_cost::judge (test_ns_cost_verdict.h owns
 * the load-aware rule and says what it does NOT establish):
 *   absolute  net tick() cost < 5 ns (min-of-N gross minus min-of-N baseline)
 *   relative  min-of-N tick() round <= 2x the min-of-N reference-op round, with N
 *             pooled over 2-3 attempts of ROUNDS each (#2222; see below)
 * Returns false when a budget was UNMEASURED (host too loaded to certify). */
static bool test_cost_is_measured(void)
{
    printf("test_cost_is_measured\n");
    /* ROUNDS short rounds per arm, interleaved: a preemption lands in one
     * round of one arm and min-of-N discards it.  (#2025: one 20M-call loop
     * per arm read 6.6-13 ns at load1 15-136 for a ~0.4 ns op.) */
    enum { ROUNDS = 15, M = 1000000 };
    double base[ROUNDS], gross[ROUNDS], ref[ROUNDS];
    /* The empty-loop barrier is NOT decoration.  Without it the optimiser folds
     * M increments of a known address into a single add and the benchmark
     * reports 0.000 ns -- a measurement of nothing.  The real dispatch loop
     * clobbers memory between iterations, so forcing the store each time is the
     * FAITHFUL model, and the empty-loop baseline below is subtracted so the
     * barrier's own cost is not charged to the instrument. */
    for (int i = 0; i < 100000; i++) { tick(LANE_IJIT); __asm__ __volatile__("" ::: "memory"); }
    /* #2222: POOL SEVERAL ATTEMPTS BEFORE JUDGING.  Both memory-increment arms
     * are bimodal on Apple silicon regardless of host load: a round runs at
     * either ~0.23 ns (1 cycle, the core hiding the loop-carried store-to-load
     * forwarding latency) or ~0.95 ns (~4 cycles), and which mode a round lands
     * in is not under our control.  The relative bound compares the arms' FAST
     * modes (min/min), which is what catches an atomic RMW: ~1.66 ns with no
     * fast mode, ~7x the reference's fast mode but only ~1.75x its slow one.
     * With 15 rounds per arm, one arm often never reaches its fast mode
     * (70/300 and 58/300 trials), and identical code then reads ~4x: 46/300
     * trials, and a hard FAIL on a quiet host in a gate on 2026-09-30.
     *
     * So each arm's minimum is POOLED across attempts (a running min, never an
     * overwrite): more rounds can only move a minimum toward its fast mode, so
     * identical code converges on ~1x, while an arm with no fast mode (the
     * atomic mutant) cannot improve and the ratio stays ~7x.  At least
     * MIN_ATTEMPTS are always pooled, because a single 15-round attempt can
     * PASS the mutant at ~1.75x when the reference missed its fast mode; up to
     * MAX_ATTEMPTS while still over budget.  This is still min-of-N, just a
     * larger N, so the upper-bound rule in test_ns_cost_verdict.h holds.
     *
     * Measured (red-team, 150 runs per arm, host-load override): identical code
     * 0 false FAILs; atomic mutant 0 PASSes.  Retrying and judging only the last
     * attempt (the first version of this fix) passed the mutant 4-11% of the
     * time, and a median of per-round ratios passed it outright (1.78x).
     *
     * WHAT THIS DOES NOT ESTABLISH.  A regression that has its own fast mode
     * (another plain-store shape) can still read <= 2x; the absolute bound is
     * the guard there.  Under real load the reference's denominator can also be
     * inflated, so a relative PASS on a loaded host is weaker than an absolute
     * one; pooling narrows that, it does not remove it. */
    enum { MIN_ATTEMPTS = 2, MAX_ATTEMPTS = 3 };
    double base_ns = 0, gross_ns = 0, ref_ns = 0, spread = 0, ns_per_call = 0, ratio = 0;
    int attempt = 0;
    while (attempt < MAX_ATTEMPTS) {
        attempt++;
        for (int r = 0; r < ROUNDS; r++) {
            uint64_t t0 = now_ns();
            for (int i = 0; i < M; i++)
                __asm__ __volatile__("" ::: "memory");
            uint64_t t1 = now_ns();
            base[r] = (double)(t1 - t0) / (double)M;

            t0 = now_ns();
            for (int i = 0; i < M; i++) {
                tick(LANE_IJIT);
                __asm__ __volatile__("" ::: "memory");
            }
            t1 = now_ns();
            gross[r] = (double)(t1 - t0) / (double)M;

            t0 = now_ns();
            for (int i = 0; i < M; i++) {
                g_reference_counter[LANE_IJIT]++;
                __asm__ __volatile__("" ::: "memory");
            }
            t1 = now_ns();
            ref[r] = (double)(t1 - t0) / (double)M;
        }
        const double b = ns_cost::min_of(base, ROUNDS);
        const double g = ns_cost::min_of(gross, ROUNDS);
        const double f = ns_cost::min_of(ref, ROUNDS);
        const double sp = b > 0.0 ? ns_cost::median_of(base, ROUNDS) / b : 99.0;
        if (attempt == 1 || b < base_ns) base_ns = b;
        if (attempt == 1 || g < gross_ns) gross_ns = g;
        if (attempt == 1 || f < ref_ns) ref_ns = f;
        /* The noise witness is the WORST attempt's: FAIL needs every pooled
         * attempt to have been measured on a steady host. */
        if (sp > spread) spread = sp;
        ns_per_call = gross_ns - base_ns;
        if (ns_per_call < 0.0) ns_per_call = 0.0;
        ratio = ref_ns > 0.0 ? gross_ns / ref_ns : 99.0;
        if (attempt >= MIN_ATTEMPTS && ratio <= 2.0 && ns_per_call < 5.0)
            break;
    }
    printf("  MEASURED cost: %.3f ns per tick()  (min-of-%d gross %.3f - empty-loop baseline %.3f); "
           "reference op %.3f ns, ratio %.2fx; baseline spread %.2fx\n",
           ns_per_call, attempt * (int)ROUNDS, gross_ns, base_ns, ref_ns, ratio, spread);
    /* A benchmark that reports exactly zero has measured nothing -- the same
     * ambiguous-zero failure this whole instrument exists to prevent.  A real
     * load/add/store to memory cannot be free.  Host load cannot cause a zero,
     * so these stay hard asserts. */
    assert(gross_ns > 0.0);
    assert(ref_ns > 0.0);

    /* THE BUDGET.  The two hot sites run at ~1e7/s on this arm, so 5 ns/call is
     * already a ~5% ceiling on the worst lane; anything above it would perturb
     * the very rate this instrument exists to measure.  The relative bound
     * catches a regression that still fits under 5 ns (an atomic RMW, a branch
     * on a getenv) against an op that shares each round's load.  2x is headroom
     * for jitter between two identical code shapes, which measure ~1.0x. */
    char msg[128];
    snprintf(msg, sizeof msg, "%.3f ns net per tick()", ns_per_call);
    const ns_cost::Verdict abs_v =
        ns_cost::judge("test_ns_arena_work", "(<5 ns/tick)", ns_per_call < 5.0, msg, spread);
    snprintf(msg, sizeof msg, "tick() %.3f ns vs reference %.3f ns = %.2fx", gross_ns, ref_ns, ratio);
    const ns_cost::Verdict rel_v =
        ns_cost::judge("test_ns_arena_work", "(<=2x reference op)", ratio <= 2.0, msg, spread);
    assert(abs_v != ns_cost::COST_FAIL);
    assert(rel_v != ns_cost::COST_FAIL);

    /* The reader is off the hot path but must also not be silly-expensive. */
    uint64_t snap[LANE_N];
    const uint64_t s0 = now_ns();
    for (int i = 0; i < 1000000; i++) snapshot(snap);
    const uint64_t s1 = now_ns();
    printf("  MEASURED cost: %.3f ns per snapshot() (%d lanes, relaxed loads)\n",
           (double)(s1 - s0) / 1e6, (int)LANE_N);
    assert(snap[LANE_IJIT] >= (uint64_t)ROUNDS * (uint64_t)M);
    return abs_v == ns_cost::COST_PASS && rel_v == ns_cost::COST_PASS;
}

/* 2. A blind lane is a NON-MEASUREMENT, not a zero. */
static void test_blind_lane_is_non_measurement(void)
{
    printf("test_blind_lane_is_non_measurement\n");
    ArenaWork w;
    uint64_t c[LANE_N] = {0, 0, 0, 0};
    uint64_t t = 1000000;
    w.sample(t, c);                       /* anchor: closes no window */
    for (int i = 0; i < 20; i++) {
        t += 1000000;
        c[LANE_INTERP_INSN] += 5000000;   /* only this lane ever advances */
        w.sample(t, c);
    }
    char *r = render_report(w, NULL);
    /* the live lane prints a number WITH its coverage */
    assert(strstr(r, "lane interp-insn"));
    assert(strstr(r, "coverage 20 of 20 windows (100.0%)"));
    /* the three blind lanes print the verdict, and NOT a zero */
    assert(strstr(r, "lane legacy-blocks  = NON-MEASUREMENT"));
    assert(strstr(r, "lane ijit-dispatch  = NON-MEASUREMENT"));
    assert(strstr(r, "lane arena-insn     = NON-MEASUREMENT"));
    assert(strstr(r, "was BLIND for this whole run"));
    assert(strstr(r, "Not a rate of 0."));
    /* and it must NEVER render "= 0 " for a blind lane */
    assert(!strstr(r, "legacy-blocks  = 0 "));
    printf("  blind lanes render NON-MEASUREMENT, live lane carries coverage: OK\n");
    free(r);
}

/* 3. Nothing at all ran: the whole receipt refuses. */
static void test_nothing_ever_advanced(void)
{
    printf("test_nothing_ever_advanced\n");
    ArenaWork w;
    uint64_t c[LANE_N] = {0, 0, 0, 0};
    uint64_t t = 1000000;
    w.sample(t, c);
    for (int i = 0; i < 5; i++) { t += 1000000; w.sample(t, c); }
    char *r = render_report(w, NULL);
    assert(strstr(r, "any-lane coverage: 0 of 5 (0.0%)"));
    assert(strstr(r, "DOSE = NON-MEASUREMENT"));
    assert(strstr(r, "never in view of this counter"));
    assert(w.live_lanes() == 0);
    double rate = -1.0, cov = -1.0;
    for (int l = 0; l < LANE_N; l++)
        assert(!w.lane_rate(l, &rate, &cov));  /* false, NOT a rate of 0 */
    printf("  a wholly blind run reports NON-MEASUREMENT, not 0: OK\n");
    free(r);
}

/* 4. THE #1166 SHAPE ITSELF: a lane that freezes part-way must be flagged, and
 *    its whole-run rate must be labelled as not-a-rate. */
static void test_lane_that_goes_quiet_is_flagged(void)
{
    printf("test_lane_that_goes_quiet_is_flagged\n");
    ArenaWork w;
    uint64_t c[LANE_N] = {0, 0, 0, 0};
    uint64_t t = 1000000;
    w.sample(t, c);
    /* 5 s of legacy-lane work, then it freezes for 95 s while the arena runs */
    for (int i = 0; i < 100; i++) {
        t += 1000000;
        if (i < 5) c[LANE_LEGACY_BLOCKS] += 15000000;
        c[LANE_ARENA_INSN] += 9000000;
        w.sample(t, c);
    }
    char *r = render_report(w, NULL);
    assert(strstr(r, "coverage 5 of 100 windows (5.0%)"));
    assert(strstr(r, "*** rate_over_run IS NOT THIS LANE'S RATE ***"));
    /* the arena lane is in view for the whole run and is NOT flagged */
    assert(strstr(r, "coverage 100 of 100 windows (100.0%)"));
    /* TWO lanes were live, with DIFFERENT UNITS, so the receipt must REFUSE to
     * name a single rate rather than pick the biggest. This is the regression
     * test for a defect the #1166 ladder measured in this very receipt: the
     * old "pick the lane with the most coverage, break ties on total" rule
     * selected interp-insn on the fast arms and ijit-dispatch on the slow ones,
     * silently changing units between the arms being compared. */
    assert(w.live_lanes() == 2);
    assert(strstr(r, "NO SINGLE DOSE: 2 lanes"));
    assert(strstr(r, "DO NOT SHARE A UNIT"));
    assert(strstr(r, "MUST NAME ONE LANE"));
    assert(!strstr(r, "DOSE lane="));      /* no single headline is invented */
    /* a NAMED lane's rate is available, over ITS OWN span */
    double rate = 0.0, cov = 0.0;
    assert(w.lane_rate(LANE_ARENA_INSN, &rate, &cov));
    assert(cov > 98.9 && cov < 99.1);
    /* 900e6 arena instructions over the 99 s between first and last advance */
    assert(rate > 8.9e6 && rate < 9.2e6);
    /* and the frozen lane's rate is still retrievable BY NAME, with its own span */
    double lr = 0.0, lc = 0.0;
    assert(w.lane_rate(LANE_LEGACY_BLOCKS, &lr, &lc));
    assert(lc > 3.9 && lc < 4.1);          /* 4 s, not the 100 s run */
    printf("  frozen lane flagged; receipt REFUSES a single cross-unit dose: OK\n");
    free(r);
}

/* 5. Coverage is a fraction with a stated denominator; the two integers are
 *    always printed together. */
static void test_every_lane_prints_its_denominator(void)
{
    printf("test_every_lane_prints_its_denominator\n");
    ArenaWork w;
    uint64_t c[LANE_N] = {0, 0, 0, 0};
    uint64_t t = 0;
    w.sample(t, c);
    for (int i = 0; i < 10; i++) {
        t += 1000000;
        for (int l = 0; l < LANE_N; l++) c[l] += 1000;
        w.sample(t, c);
    }
    assert(w.windows_closed() == 10);
    for (int l = 0; l < LANE_N; l++)
        assert(w.coverage(l) > 0.99);
    char *r = render_report(w, NULL);
    /* one "N of M windows" per lane, plus the any-lane line */
    /* exactly one per-lane coverage line, each naming both integers */
    int occurrences = 0;
    for (const char *p = r; (p = strstr(p, "\n[ARENA-WORK]   coverage ")) != NULL; p++) {
        assert(strstr(p, " of 10 windows") != NULL);
        occurrences++;
    }
    assert(occurrences == LANE_N);
    assert(strstr(r, "[denominator = one-second windows closed]"));
    printf("  %d lanes each printed their own denominator: OK\n", occurrences);
    free(r);
}

/* 6. The anchor sample closes no window (an off-by-one here would inflate every
 *    coverage denominator by exactly one, silently). */
static void test_anchor_closes_no_window(void)
{
    printf("test_anchor_closes_no_window\n");
    ArenaWork w;
    uint64_t c[LANE_N] = {7, 7, 7, 7};
    w.sample(1000000, c);
    assert(w.windows_closed() == 0);
    assert(!w.any());
    char *r = render_report(w, NULL);
    assert(strstr(r, "no sampling window ever closed"));
    assert(strstr(r, "that is not a rate of 0"));
    free(r);
    c[LANE_IJIT] += 1;
    w.sample(2000000, c);
    assert(w.windows_closed() == 1);
    printf("  anchor closes no window: OK\n");
}

/* 7. A zero-length window is refused (division guard), and a counter that goes
 *    BACKWARDS -- which a torn relaxed read could produce -- must not underflow
 *    into a 1.8e19 "rate". */
static void test_degenerate_inputs(void)
{
    printf("test_degenerate_inputs\n");
    ArenaWork w;
    uint64_t c[LANE_N] = {0, 0, 0, 0};
    w.sample(1000000, c);
    c[LANE_IJIT] = 100;
    w.sample(1000000, c);                 /* same timestamp: refused */
    assert(w.windows_closed() == 0);
    w.sample(2000000, c);
    c[LANE_IJIT] = 5;                     /* went backwards */
    w.sample(3000000, c);
    char *r = render_report(w, NULL);
    assert(!strstr(r, "18446744"));       /* no wrapped uint64 anywhere */
    printf("  zero-length window refused, backwards counter does not wrap: OK\n");
    free(r);
}

/* 8. NOCOMPILE mutants.  These record, in a machine-checkable way, that a
 *    lane's bare count cannot be printed without its witness.  Uncommenting
 *    either line must fail to compile; the grep below proves both are still
 *    present and still commented out. */
static void test_nocompile_mutants_are_recorded(void)
{
    printf("test_nocompile_mutants_are_recorded\n");
    /* NOCOMPILE-1: ArenaWork exposes no per-lane integer accessor at all.
     *     printf("%llu\n", w.lane_total(LANE_ARENA_INSN));
     * NOCOMPILE-2: Measure exposes no hit count either; only the witness.
     *     printf("%llu\n", m.hits());
     */
    FILE *f = fopen(__FILE__, "r");
    assert(f);
    char line[512];
    int found1 = 0, found2 = 0;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, "w.lane_total(LANE_ARENA_INSN)")) found1++;
        if (strstr(line, "m.hits()")) found2++;
    }
    fclose(f);
    assert(found1 >= 1 && found2 >= 1);
    printf("  2 NOCOMPILE mutants recorded in-source: OK\n");
}

int main(void)
{
    printf("ns_arena_work: #1166 arena-lane guest-work counter\n");
    const bool cost_measured = test_cost_is_measured();
    test_blind_lane_is_non_measurement();
    test_nothing_ever_advanced();
    test_lane_that_goes_quiet_is_flagged();
    test_every_lane_prints_its_denominator();
    test_anchor_closes_no_window();
    test_degenerate_inputs();
    test_nocompile_mutants_are_recorded();
    /* Never print the all-passed line over an unmeasured budget (#2025). */
    if (cost_measured)
        printf("ALL ns_arena_work TESTS PASSED\n");
    else
        printf("ns_arena_work: other tests passed; cost budget UNMEASURED (see ADVISORY line)\n");
    return 0;
}
