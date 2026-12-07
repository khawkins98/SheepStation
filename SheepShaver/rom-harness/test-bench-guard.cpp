#include "bench-guard.h"
#include <stdio.h>
#include <string.h>

struct Registers { unsigned value; };
static unsigned calls, trigger;
static bool escaped;
static void native(void *raw) {
    Registers *regs = static_cast<Registers *>(raw);
    if (regs->value != 17) escaped = true;
    ++regs->value;
    ++calls;
}
static void simulated_signal(void *) { bench_guard_signal_handler(SIGBUS, NULL, NULL); }
static void fallback(void *raw) {
    native(raw);
    if (calls == trigger) {
        bench_guard_fallback(0xfc21102a, 0x12345678);
        escaped = true;  // A missing guard must fail without a deliberate crash.
    }
}

int main() {
    BenchSignalScope signals;
    if (!signals.ok) return 1;
    Registers seed = {17};
    unsigned checks = 0;
    for (int phase = 0; phase < 2; ++phase) {
        const long count = phase ? 5 : 1000;
        const char *label = phase ? "sample" : "warmup";
        double ns;
        calls = 0; escaped = false;
        BenchInvocationResult result = bench_guard_invoke(native, &seed, count, CLOCK_MONOTONIC, &ns);
        if (result.status != BENCH_NATIVE || calls != count || ns < 0 || escaped || bench_guard_active) return 2;
        ++checks;
        calls = 0; trigger = phase ? 3 : 1;
        result = bench_guard_invoke(fallback, &seed, count, CLOCK_MONOTONIC, &ns);
        if (result.status != BENCH_UNSUPPORTED || calls != trigger || ns != -1 || escaped || bench_guard_active ||
            result.opcode != 0xfc21102a || result.pc != 0x12345678 || result.signal) return 3;
        ++checks;
        // A subsequent call must establish its own live frame, and a fallback
        // outside that frame must decline without touching its expired buffer.
        calls = 0;
        result = bench_guard_invoke(native, &seed, count, CLOCK_MONOTONIC, &ns);
        if (result.status != BENCH_NATIVE || calls != count || bench_guard_active ||
            bench_guard_fallback(1, 2)) return 4;
        ++checks;
        printf("bench-guard-control phase=%s native=PASS fallback=PASS recovery=PASS\n", label);
    }
    double ns;
    BenchInvocationResult result = bench_guard_invoke(native, &seed, 0, CLOCK_MONOTONIC, &ns);
    if (result.status != BENCH_INVALID || ns != -1 || bench_guard_active) return 5;
    ++checks;
    result = bench_guard_invoke(simulated_signal, &seed, 1, CLOCK_MONOTONIC, &ns);
    if (result.status != BENCH_INVALID || result.signal != SIGBUS || ns != -1 || bench_guard_active) return 6;
    result = bench_guard_invoke(native, &seed, 1, static_cast<clockid_t>(-123), &ns);
    if (result.status != BENCH_INVALID || ns != -1 || bench_guard_active) return 7;
    printf("bench-guard-direct-signal-control PASS no-signal-raised=1 invalid-clock=1\n");
    printf("bench-guard-control PASS checks=%u\n", checks);
    return 0;
}
