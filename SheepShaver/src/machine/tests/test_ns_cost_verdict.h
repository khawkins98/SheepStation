/*
 *  test_ns_cost_verdict.h -- load-aware verdicts for the machine suite's wall-clock
 *  cost budgets (#2025).
 *
 *  THE PROBLEM.  test_ns_arena_work and test_ns_tick_health each time a hot
 *  call and assert an absolute ns/call budget.  Wall-clock time on a shared
 *  host includes every preemption the scheduler hands out, so at load1 ~15-136
 *  the arena_work test measured 6.6-13 ns against a 5 ns budget for code that
 *  costs 0-0.4 ns on a quiet host.  make stops at the first failing binary and
 *  tools/gates.sh stops at the first failing gate, so one noisy microbenchmark
 *  left plain `make test-jit` unrun on PRs that never touched this code.
 *
 *  THE RULE (asymmetric on purpose):
 *
 *   1. Time the call as MIN-OF-N short rounds, never one long loop.  Host load
 *      only ADDS time to a round, so the minimum is the least-perturbed
 *      estimate, and it is still an UPPER bound on the true cost.
 *   2. Within budget -> PASS, at any load.  Because (1) is an upper bound,
 *      "measured <= budget" under load still proves "true cost <= budget".
 *   3. Over budget on a QUIET host -> FAIL.  This is what keeps a real cost
 *      regression red.
 *   4. Over budget on a host that is not certifiably quiet -> UNMEASURED.  The
 *      test prints one loud `ADVISORY UNMEASURED:` line and does not fail.
 *      A loaded host cannot tell a regression from preemption, so this is a
 *      non-measurement, NOT a pass: the line never contains "PASS" or "OK",
 *      and tools/gates.sh counts these lines into the gate detail.
 *
 *  "Certifiably quiet" means ALL of: getloadavg() succeeded, load1 is no more
 *  than the online CPU count (or NS_COST_BENCH_LOAD1_MAX), and the in-process
 *  baseline's min-of-N rounds agree (median/min <= NOISE_SPREAD_MAX).  The
 *  spread test catches a host that is busy in ways load1 misses (thermal or
 *  frequency throttling, a burst that started after the sample).
 *
 *  WHAT THIS DOES NOT ESTABLISH.  An UNMEASURED run says nothing about the
 *  cost; a regression that lands while every gate host is loaded goes
 *  unflagged until a quiet run.  That is the price of not blocking on noise,
 *  and it is why the advisory line is loud rather than silent.  The load test
 *  is only a proxy for "this process got a core to itself"; the baseline
 *  spread is the in-band witness.
 */

#ifndef NS_COST_VERDICT_H
#define NS_COST_VERDICT_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/policy.h>
#include <mach/thread_info.h>
#endif

namespace ns_cost {

/* A round-to-round spread above this means the baseline itself was perturbed
 * while we measured: the host is not quiet enough to certify an over-budget
 * number.  1.5 is loose on purpose -- a quiet host measures ~1.0-1.1. */
static const double NOISE_SPREAD_MAX = 1.5;

inline uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

struct HostLoad {
    bool   known;     /* getloadavg() succeeded */
    double load1;
    double limit;     /* ncpu, or NS_COST_BENCH_LOAD1_MAX */
    bool   quiet;     /* known && load1 <= limit */
};

inline HostLoad host_load(void)
{
    HostLoad h;
    double avg[3] = {0, 0, 0};
    h.known = getloadavg(avg, 3) >= 1;
    h.load1 = avg[0];
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    h.limit = ncpu > 0 ? (double)ncpu : 1.0;
    /* Override for a deliberate quiet-host check (e.g. a mutation proof).  It
     * only moves the threshold; it cannot turn an over-budget number into a
     * PASS. */
    const char *env = getenv("NS_COST_BENCH_LOAD1_MAX");
    if (env && *env) h.limit = atof(env);
    h.quiet = h.known && h.load1 <= h.limit;
    return h;
}

struct ThreadQos {
    bool clamped;       /* true on Darwin when Mach base_priority <= 20 */
    int  base_priority; /* Mach base_priority, or -1 if unavailable */
};

/* On macOS, a taskpolicy -c utility (base_priority=20) or background (pri=4) clamp
 * steers work to E-cores and throttles scheduling even when host load1 is low.
 * Over-budget wall-clock numbers on a clamped thread cannot distinguish a code
 * regression from QoS throttling, so judge() scores them UNMEASURED (#219). */
inline ThreadQos thread_qos(void)
{
    ThreadQos q;
    q.clamped = false;
    q.base_priority = -1;
#if defined(__APPLE__)
    struct policy_timeshare_info ti;
    mach_msg_type_number_t n = POLICY_TIMESHARE_INFO_COUNT;
    mach_port_t th = mach_thread_self();
    if (thread_info(th, THREAD_SCHED_TIMESHARE_INFO, (thread_info_t)&ti, &n) == KERN_SUCCESS) {
        q.base_priority = ti.base_priority;
        q.clamped = (ti.base_priority <= 20);
    }
    mach_port_deallocate(mach_task_self(), th);
#endif
    return q;
}

inline double min_of(const double *v, int n)
{
    double m = v[0];
    for (int i = 1; i < n; i++) if (v[i] < m) m = v[i];
    return m;
}

/* Sorts v in place (N is small). */
inline double median_of(double *v, int n)
{
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && v[j - 1] > v[j]; j--) {
            double t = v[j]; v[j] = v[j - 1]; v[j - 1] = t;
        }
    return (n & 1) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

enum Verdict { COST_PASS = 0, COST_FAIL = 1, COST_UNMEASURED = 2 };

/*
 * judge -- apply the rule above to one budget check.
 *   test, what : named in every line, so a log reader knows which budget.
 *   within     : the measured (min-of-N) value satisfied the bound.
 *   measured   : human-readable measured value, printed in all three outcomes.
 *   spread     : baseline median/min over the same rounds (>= 1.0).
 * Prints exactly one verdict line and returns the verdict.  The caller asserts
 * on COST_FAIL only.
 */
inline Verdict judge(const char *test, const char *what, bool within,
                     const char *measured, double spread)
{
    if (within) {
        printf("  cost budget %s: OK (%s)\n", what, measured);
        return COST_PASS;
    }
    HostLoad h = host_load();
    ThreadQos q = thread_qos();
    const bool steady = spread <= NOISE_SPREAD_MAX;
    if (h.quiet && steady && !q.clamped) {
        printf("  cost budget %s: OVER BUDGET on a quiet host (%s; load1=%.2f <= %.2f, "
               "baseline spread=%.2fx)\n", what, measured, h.load1, h.limit, spread);
        return COST_FAIL;
    }
    char why[192];
    if (q.clamped)
        snprintf(why, sizeof why,
                 "thread QoS clamped (base_priority=%d <= 20); load1=%.2f, baseline spread=%.2fx",
                 q.base_priority, h.load1, spread);
    else if (!h.known)
        snprintf(why, sizeof why, "host load unknown: getloadavg failed; baseline spread=%.2fx", spread);
    else if (!h.quiet)
        snprintf(why, sizeof why, "host too loaded: load1=%.2f > %.2f; baseline spread=%.2fx",
                 h.load1, h.limit, spread);
    else
        snprintf(why, sizeof why, "host too noisy: baseline spread=%.2fx > %.2fx; load1=%.2f",
                 spread, NOISE_SPREAD_MAX, h.load1);
    printf("==================================================================\n");
    printf("ADVISORY UNMEASURED: %s: cost budget %s over bound (%s) (%s). "
           "Not a verdict either way; re-run on a quiet host.\n",
           test, what, measured, why);
    printf("==================================================================\n");
    return COST_UNMEASURED;
}

}  // namespace ns_cost

#endif  /* NS_COST_VERDICT_H */
