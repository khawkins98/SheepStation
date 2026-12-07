#ifndef NEWSHEEP_BENCH_GUARD_H
#define NEWSHEEP_BENCH_GUARD_H

#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

enum BenchInvocationStatus { BENCH_NATIVE, BENCH_UNSUPPORTED, BENCH_INVALID };
struct BenchInvocationResult {
    BenchInvocationStatus status;
    uint32_t opcode, pc;
    int signal;
};

static sigjmp_buf bench_guard_jmp;
static volatile sig_atomic_t bench_guard_active, bench_guard_signal;
static volatile uint32_t bench_guard_opcode, bench_guard_pc;

/* Only a live invocation may consume this buffer. In particular, complete=true
 * does not promise native execution: FPSCR arithmetic deliberately bridges.
 * Keeping this separate from the ROM scanner prevents a stale scanner frame
 * from being used by benchmark warmup or sampling. */
static bool bench_guard_fallback(uint32_t opcode, uint32_t pc) {
    if (!bench_guard_active) return false;
    bench_guard_opcode = opcode;
    bench_guard_pc = pc;
    siglongjmp(bench_guard_jmp, 1);
}

static void bench_guard_signal_handler(int sig, siginfo_t *, void *) {
    if (!bench_guard_active) _exit(128 + sig);
    bench_guard_signal = sig;
    siglongjmp(bench_guard_jmp, 1);
}

/* The handlers outlive each setjmp frame but never jump unless it is active.
 * Their previous dispositions are restored even when an invocation is rejected. */
struct BenchSignalScope {
    struct sigaction old_segv, old_bus;
    bool ok;
    BenchSignalScope() : ok(false) {
        struct sigaction action = {};
        action.sa_sigaction = bench_guard_signal_handler;
        action.sa_flags = SA_SIGINFO;
        sigemptyset(&action.sa_mask);
        if (sigaction(SIGSEGV, &action, &old_segv)) return;
        if (sigaction(SIGBUS, &action, &old_bus)) {
            sigaction(SIGSEGV, &old_segv, NULL);
            return;
        }
        ok = true;
    }
    ~BenchSignalScope() {
        if (ok) {
            sigaction(SIGBUS, &old_bus, NULL);
            sigaction(SIGSEGV, &old_segv, NULL);
        }
    }
};

/* One guard covers the whole phase, outside its timed loop. No extra guard
 * test/call is charged per generated-code invocation, and no timing is emitted
 * after fallback. All objects crossed by longjmp are trivial register copies. */
template<class Regs>
static BenchInvocationResult bench_guard_invoke(void (*fn)(void *),
        const Regs *seed, long calls, clockid_t clock, double *elapsed_ns) {
    *elapsed_ns = -1;
    if (bench_guard_active || calls <= 0)
        return {BENCH_INVALID, 0, 0, 0};
    bench_guard_opcode = bench_guard_pc = 0;
    bench_guard_signal = 0;
    if (sigsetjmp(bench_guard_jmp, 1) != 0) {
        bench_guard_active = 0;
        return {bench_guard_signal ? BENCH_INVALID : BENCH_UNSUPPORTED,
                bench_guard_opcode, bench_guard_pc, bench_guard_signal};
    }
    bench_guard_active = 1;
    struct timespec start, end;
    if (clock_gettime(clock, &start)) {
        bench_guard_active = 0;
        return {BENCH_INVALID, 0, 0, 0};
    }
    Regs regs;
    for (long i = 0; i < calls; ++i) {
        regs = *seed;
        fn(&regs);
    }
    bench_guard_active = 0;
    if (clock_gettime(clock, &end)) return {BENCH_INVALID, 0, 0, 0};
    *elapsed_ns = (end.tv_sec - start.tv_sec)*1e9 + end.tv_nsec - start.tv_nsec;
    return {BENCH_NATIVE, 0, 0, 0};
}
#endif
