/*
 *  test_ns_tick_health.cpp -- the tick-delivery health instrument's own contract.
 *
 *  What is asserted here (and WHY each one, given #1151's dominant failure mode of
 *  instruments that report a comfortable number while measuring nothing):
 *
 *   1. The three renderings are DISTINGUISHABLE.  A run with no wake-ups prints
 *      NON-MEASUREMENT and prints NO statistics; a run with wake-ups prints numbers
 *      and always prints the denominator beside them.
 *   2. The bare count DOES NOT COMPILE (see the NOCOMPILE section) -- the Measure
 *      discipline is structural, not cultural.
 *   3. The histogram/quantile arithmetic is right, including in the log tail, so a
 *      50 ms stall is not silently binned as 8 ms.
 *   4. A threshold outside the observed range renders DEGENERATE, so an all-on-time
 *      run cannot publish "LATE=0" as if the classifier had discriminated.
 *   5. The injector is default-OFF, emits an arming receipt in all three states, and
 *      refuses (loudly) rather than silently ignoring a malformed value.
 *   5b. Lateness is reported in both domains (#1938), and the legacy lines' text and
 *      domain do not move.
 *   6. THE COST IS MEASURED, not asserted in prose: deliver() must cost < 200 ns
 *      (min-of-N; over budget on a loaded host is UNMEASURED, never PASS --
 *      test_ns_cost_verdict.h, #2025).
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ns_tick_health.h"
#include "test_ns_cost_verdict.h"

using namespace ns_tick_health;

using ns_cost::now_ns;

/* Capture a report into a buffer so the rendering contract can be asserted on text. */
static void capture(const TickHealth &th, char *buf, size_t n) {
    FILE *f = tmpfile();
    assert(f);
    th.report(f, "test");
    long len = ftell(f);
    rewind(f);
    size_t got = fread(buf, 1, n - 1 > (size_t)len ? (size_t)len : n - 1, f);
    buf[got] = 0;
    fclose(f);
}

static void test_non_measurement_is_not_zero(void) {
    TickHealth th(16625);
    assert(!th.any());
    char buf[4096];
    capture(th, buf, sizeof buf);
    /* The verdict, not a number. */
    assert(strstr(buf, "NON-MEASUREMENT"));
    /* And CRUCIALLY: no statistics line at all, so nothing can be quoted from it. */
    assert(!strstr(buf, "lateness_us"));
    assert(!strstr(buf, "observed_hz"));
    printf("  non-measurement rendering: OK\n");
}

static void test_denominator_always_present(void) {
    TickHealth th(16625);
    uint64_t deadline = 1000000;
    for (int i = 0; i < 100; i++) {
        deadline += 16625;
        th.deliver(deadline + 120, deadline);       /* 120 us late, every time */
    }
    char buf[4096];
    capture(th, buf, sizeof buf);
    assert(strstr(buf, "denominator=100"));
    assert(strstr(buf, "witness tick-thread wake-ups observed = 100"));
    assert(strstr(buf, "of 100"));                  /* the over-threshold line */
    assert(strstr(buf, "wake_ups=100"));
    printf("  denominator beside every statistic: OK\n");
}

static void test_binning_and_quantiles(void) {
    /* Linear region: exact bin arithmetic. */
    assert(bin_of(0) == 0);
    assert(bin_of(63) == 0);
    assert(bin_of(64) == 1);
    assert(bin_of(8191) == 127);
    assert(bin_upper_us(0) == 64);
    assert(bin_upper_us(127) == 8192);
    /* Log tail: 8192 <= l < 16384 -> first log bin, upper bound 16384. */
    assert(bin_of(8192) == 128);
    assert(bin_of(16383) == 128);
    assert(bin_upper_us(128) == 16384);
    assert(bin_of(16384) == 129);
    assert(bin_upper_us(129) == 32768);
    /* A 50 ms stall must NOT land in an 8 ms bin. */
    assert(bin_upper_us(bin_of(50000)) >= 50000);
    assert(bin_upper_us(bin_of(50000)) <= 65536);

    TickHealth th(16625);
    uint64_t d = 0;
    for (int i = 0; i < 99; i++) { d += 16625; th.deliver(d + 100, d); }
    d += 16625; th.deliver(d + 50000, d);           /* one 50 ms outlier */
    assert(th.quantile_upper_us(0.50) == 128);      /* 100us -> bin 1, upper 128 */
    assert(th.quantile_upper_us(0.99) == 128);
    assert(th.quantile_upper_us(0.999) >= 50000);   /* the outlier is reachable */
    char buf[4096];
    capture(th, buf, sizeof buf);
    assert(strstr(buf, "max=50000"));
    assert(strstr(buf, ">16ms=1"));
    assert(strstr(buf, ">50ms=0"));                 /* 50000 is not > 50000 */
    printf("  binning + quantiles (incl. log tail): OK\n");
}

static void test_degenerate_threshold_is_flagged(void) {
    /* An entirely healthy run: every wake-up on time.  The LATE side is EMPTY, and
     * the instrument must say the classifier did not discriminate rather than print
     * a comfortable "LATE=0". */
    TickHealth th(16625);
    uint64_t d = 0;
    for (int i = 0; i < 500; i++) { d += 16625; th.deliver(d + 30, d); }
    char buf[8192];
    capture(th, buf, sizeof buf);
    assert(strstr(buf, "DEGENERATE THRESHOLD"));
    assert(strstr(buf, "NON-MEASUREMENT, not 0"));
    printf("  degenerate-threshold detection: OK\n");

    /* And a mixed run DOES discriminate -- the positive control for the above. */
    TickHealth th2(16625);
    d = 0;
    for (int i = 0; i < 400; i++) { d += 16625; th2.deliver(d + 30, d); }
    for (int i = 0; i < 100; i++) { d += 16625; th2.deliver(d + 40000, d); }
    char buf2[8192];
    capture(th2, buf2, sizeof buf2);
    assert(!strstr(buf2, "DEGENERATE"));
    assert(strstr(buf2, "ON-TIME=400"));
    assert(strstr(buf2, "LATE=100"));
    printf("  mixed run discriminates (positive control): OK\n");
}

static void test_resync_is_reported_not_absorbed(void) {
    TickHealth th(16625);
    uint64_t d = 0;
    for (int i = 0; i < 10; i++) { d += 16625; th.deliver(d + 30, d); }
    th.resync();
    th.resync();
    char buf[8192];
    capture(th, buf, sizeof buf);
    assert(strstr(buf, "resyncs=2"));
    assert(strstr(buf, "WARNING 2 schedule RESYNCs"));
    printf("  resync reported, not absorbed: OK\n");
}

/* #1938: lateness in BOTH domains, every clock mode.  (a) single-domain deliver() (the
 * unarmed path) prints identical domain=paced and domain=host lines with clock=host;
 * (b) a paced clock that stops across a host stall reports the tick on time in its own
 * domain while domain=host carries the stall -- the circularity the line exists to break;
 * (c) the legacy lines keep their text and stay in the paced domain. */
static void test_dual_domain_lateness(void) {
    {
        TickHealth th(16625);
        uint64_t d = 0;
        for (int i = 0; i < 10; i++) { d += 16625; th.deliver(d + 2000, d); }
        char buf[8192];
        capture(th, buf, sizeof buf);
        const char *p = strstr(buf, "[TICK-HEALTH] domain=paced clock=host ");
        const char *h = strstr(buf, "[TICK-HEALTH] domain=host clock=host ");
        assert(p && h);
        /* Same measurement printed twice: everything after "clock=host " matches. */
        const char *pe = strchr(p, '\n'), *he = strchr(h, '\n');
        const size_t pk = strlen("[TICK-HEALTH] domain=paced clock=host ");
        const size_t hk = strlen("[TICK-HEALTH] domain=host clock=host ");
        assert(pe && he && (size_t)(pe - p) - pk == (size_t)(he - h) - hk);
        assert(!strncmp(p + pk, h + hk, (size_t)(pe - p) - pk));
        assert(strstr(h, "late_max_us=2000 "));
        assert(strstr(h, "late_over_1ms=10 "));
        assert(strstr(h, "wake_ups=10"));
    }
    {
        TickHealth th(16625);
        th.set_clock("clamp");
        uint64_t pd = 0, hd = 0, hn = 0;
        for (int i = 0; i < 20; i++) {
            pd += 16625;
            hd = hn + 16625;                 /* projected when the deadline is scheduled */
            hn = hd + 100 + (i == 7 ? 80000 : 0);   /* one 80 ms host stall */
            th.deliver_dual(pd + 100, pd, hn, hd);  /* paced: 100 us late, always */
        }
        char buf[8192];
        capture(th, buf, sizeof buf);
        assert(strstr(buf, "[TICK-HEALTH] domain=paced clock=clamp late_mean_us=100.0 "
                           "late_max_us=100 "));
        assert(strstr(buf, "[TICK-HEALTH] domain=host clock=clamp "));
        assert(strstr(buf, "late_max_us=80100 "));
        assert(strstr(buf, "late_over_50ms=1 "));
        /* Legacy lines unchanged in text and domain (paced): max=100, >16ms=0. */
        assert(strstr(buf, "[TICK-HEALTH] lateness_us mean=100.0 max=100 "));
        assert(strstr(buf, ">16ms=0 >50ms=0 of 20"));
        assert(th.host_quantile_upper_us(0.999) >= 80100);
        assert(th.quantile_upper_us(0.999) <= 128);
    }
    /* (d) the new tokens cannot be picked up by a legacy regex. */
    {
        TickHealth th(16625);
        uint64_t d = 0;
        for (int i = 0; i < 3; i++) { d += 16625; th.deliver(d + 20000, d); }
        char buf[8192];
        capture(th, buf, sizeof buf);
        assert(strstr(buf, "lateness_us mean=") == strstr(buf, "[TICK-HEALTH] lateness_us mean=") + 14);
        const char *first = strstr(buf, ">16ms=");
        assert(first && !strstr(first + 1, ">16ms="));
    }
    printf("  dual-domain lateness (paced + host): OK\n");
}

/* PROCESS-LIFETIME, deliberately.  ns_instrument::Arming registers itself in a
 * fixed global registry and never deregisters -- its header says the objects are
 * "expected to be statics with process lifetime".  A stack-local LateInjector leaves
 * a DANGLING pointer that emit_receipts() then walks (measured: SIGSEGV in strlen).
 * The emulator holds exactly one, as a function-local static; the test mirrors that. */
static LateInjector g_inj_unset;
static LateInjector g_inj_malformed;
static LateInjector g_inj_armed;

static void test_injector_receipt_contract(void) {
    /* (a) not requested -> off, no injection, and a NOT-REQUESTED receipt. */
    g_inj_unset.configure(0, 0, 0);
    assert(!g_inj_unset.armed());
    assert(g_inj_unset.extra_us(1, 0) == 0);
    assert(g_inj_unset.extra_us(999, 999) == 0);

    /* (b) malformed -> REFUSED with a reason, never silently on. */
    g_inj_malformed.configure("0", 0, 0);
    assert(!g_inj_malformed.armed());
    assert(g_inj_malformed.extra_us(1, 0) == 0);

    /* (c) armed -> exactly the configured cadence. */
    g_inj_armed.configure("50000", "3", "5");
    assert(g_inj_armed.armed());
    assert(g_inj_armed.period_us() == 50000);
    assert(g_inj_armed.every() == 3);
    assert(g_inj_armed.after_s() == 5);
    assert(g_inj_armed.extra_us(3, 0) == 0);        /* before the after_s window */
    assert(g_inj_armed.extra_us(1, 10) == 0);       /* not a multiple of 3 */
    assert(g_inj_armed.extra_us(3, 10) == 50000);
    assert(g_inj_armed.extra_us(6, 10) == 50000);
    /* (d) every registered instrument produced a receipt, in one of three states. */
    FILE *f = tmpfile();
    assert(f);
    ns_instrument::emit_receipts(f);
    long len = ftell(f);
    rewind(f);
    char buf[8192];
    size_t got = fread(buf, 1, (size_t)len < sizeof buf - 1 ? (size_t)len : sizeof buf - 1, f);
    buf[got] = 0;
    fclose(f);
    assert(strstr(buf, "NS_TICK_LATE_INJECT_US"));
    assert(strstr(buf, "[ARM]"));
    assert(strstr(buf, "ARMED (precondition:"));
    assert(strstr(buf, "NOT-REQUESTED"));
    assert(strstr(buf, "UNARMABLE:"));
    /* No registered instrument may be left with NO RECEIPT. */
    assert(!strstr(buf, "NO RECEIPT"));
    printf("  injector arming receipt contract: OK\n");
}

static void test_rate_channel(void) {
    /* (a) never sampled -> NON-MEASUREMENT, and no rate is printed. */
    {
        RateHealth r;
        assert(!r.any());
        FILE *f = tmpfile(); assert(f);
        r.report(f);
        long len = ftell(f); rewind(f);
        char b[4096]; size_t g = fread(b, 1, (size_t)len < sizeof b - 1 ? (size_t)len : sizeof b - 1, f);
        b[g] = 0; fclose(f);
        assert(strstr(b, "NON-MEASUREMENT"));
        assert(!strstr(b, "blocks_per_s"));
    }
    /* (b) the FIRST sample only anchors: it must not close a window, or a run would
     *     publish a rate computed against an undefined baseline. */
    {
        RateHealth r;
        r.sample(1000000, 0, 0);
        assert(!r.any());
        r.sample(2000000, 5000000, 900000);     /* 1 s: 5M blocks, 0.9 cpu-s */
        assert(r.any());
    }
    /* (c) arithmetic: a healthy window and a starved one are distinguishable. */
    {
        RateHealth r;
        uint64_t t = 0, blk = 0, cpu = 0;
        r.sample(t, blk, cpu);
        for (int i = 0; i < 10; i++) {          /* healthy: 5M blocks/s, duty 0.95 */
            t += 1000000; blk += 5000000; cpu += 950000;
            r.sample(t, blk, cpu);
        }
        for (int i = 0; i < 10; i++) {          /* starved: 1M blocks/s, duty 0.20 */
            t += 1000000; blk += 1000000; cpu += 200000;
            r.sample(t, blk, cpu);
        }
        FILE *f = tmpfile(); assert(f);
        r.report(f);
        long len = ftell(f); rewind(f);
        char b[4096]; size_t g = fread(b, 1, (size_t)len < sizeof b - 1 ? (size_t)len : sizeof b - 1, f);
        b[g] = 0; fclose(f);
        assert(strstr(b, "windows=20"));
        assert(strstr(b, "min=1000000 max=5000000"));
        assert(strstr(b, "mean=3000000"));
        assert(strstr(b, "denominator=20 windows"));
        assert(strstr(b, "min=0.200 max=0.950"));
    }
    printf("  rate channel (blocks/s + cpu/wall): OK\n");
}

/* Returns false when the budget was UNMEASURED (host too loaded to certify). */
static bool test_cost_is_measured(void) {
    TickHealth th(16625);
    /* Min-of-N short rounds, not one 2M-call loop: the same wall-clock flaw as
     * test_ns_arena_work (#2025), with more headroom (deliver() is ~10x under
     * budget) but no immunity at load1 >100.  There is no natural reference op
     * for deliver(), so this has the absolute bound only; the round spread is
     * the in-band noise witness. */
    enum { ROUNDS = 15, M = 200000 };
    double per[ROUNDS];
    uint64_t d = 0;
    /* Warm up. */
    for (int i = 0; i < 10000; i++) { d += 16625; th.deliver(d + 100, d); }
    for (int r = 0; r < ROUNDS; r++) {
        const uint64_t t0 = now_ns();
        for (int i = 0; i < M; i++) { d += 16625; th.deliver(d + 100, d); }
        const uint64_t t1 = now_ns();
        per[r] = (double)(t1 - t0) / (double)M;
    }
    const double ns_per_call = ns_cost::min_of(per, ROUNDS);
    const double spread = ns_per_call > 0.0 ? ns_cost::median_of(per, ROUNDS) / ns_per_call : 99.0;
    printf("  MEASURED cost: %.2f ns per deliver() (min-of-%d, round spread %.2fx) -> %.3g duty cycle at 60 Hz\n",
           ns_per_call, (int)ROUNDS, spread, ns_per_call * 60.0 / 1e9);
    /* The budget. At 60 Hz, 200 ns/call is a 1.2e-5 duty cycle; anything under this
     * cannot plausibly perturb a guest whose own park spans 150 seconds. */
    char msg[96];
    snprintf(msg, sizeof msg, "%.2f ns per deliver()", ns_per_call);
    const ns_cost::Verdict v =
        ns_cost::judge("test_ns_tick_health", "(<200 ns/call)", ns_per_call < 200.0, msg, spread);
    assert(v != ns_cost::COST_FAIL);
    return v == ns_cost::COST_PASS;
}

/*
 * NOCOMPILE (structural, mirroring test_ns_instrument_guard.cpp's philosophy):
 * `TickHealth` deliberately exposes NO accessor that yields the LATE COUNT as an
 * integer.  The following must not compile, and there is no way to write it:
 *
 *     printf("%llu", th.late_count());      // no such member
 *     printf("%llu", th.hits());            // no such member
 *
 * Only wake_ups() (the DENOMINATOR -- self-proving when non-zero) and any() (a bool)
 * escape.  The numerator can leave only through report(), which refuses to print it
 * without the witness beside it.
 */

int main(void) {
    printf("test_ns_tick_health:\n");
    test_non_measurement_is_not_zero();
    test_denominator_always_present();
    test_binning_and_quantiles();
    test_degenerate_threshold_is_flagged();
    test_resync_is_reported_not_absorbed();
    test_dual_domain_lateness();
    test_rate_channel();
    test_injector_receipt_contract();
    /* Never print PASS over an unmeasured budget (#2025). */
    if (test_cost_is_measured())
        printf("test_ns_tick_health: PASS\n");
    else
        printf("test_ns_tick_health: other tests passed; cost budget UNMEASURED (see ADVISORY line)\n");
    return 0;
}
