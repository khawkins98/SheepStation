#include "bench-guard.h"
#include <stdio.h>
#include <stdint.h>
#include <initializer_list>

// Exercise the real warmup/sample caller with a deterministic generated-code
// stand-in. No JIT policy, timing threshold, or native fault is involved.
struct PPCRegs { unsigned value; };
typedef void (*ppc_jit_entry_fn)(void *);
struct ppc_jit_block { uint32_t *code; unsigned code_size; bool complete; int n_insns; };
struct BenchKernel { const char *name; const char *desc; void (*emit)(uint8_t *, int); };
static unsigned calls, trigger;
static bool escaped;
static bool compile_ok = true;
static int compiled_ops = 2;
static void generated(void *raw) {
    PPCRegs *regs = static_cast<PPCRegs *>(raw);
    if (regs->value != 17) escaped = true;
    ++calls;
    if (trigger && calls == trigger) {
        bench_guard_fallback(0xfc21102a, 0x12345678);
        escaped = true;
    }
}
static void emit(uint8_t *, int) {}
static void write_be32(uint8_t *, uint32_t) {}
static bool ppc_jit_aarch64_compile(uint32_t, uint8_t *, size_t, ppc_jit_block *block) {
    *block = {reinterpret_cast<uint32_t *>(generated), 4, true, compiled_ops};
    return compile_ok;
}
#define BENCH_CLOCK CLOCK_MONOTONIC
#include "bench-time-one-under-test.h"
int main() {
    BenchSignalScope signals;
    if (!signals.ok) return 1;
    uint8_t memory[128] = {};
    PPCRegs seed = {17};
    BenchKernel kernel = {"control", "control", emit};
    for (unsigned fault_at : {0u, 1u, 1001u}) {
        calls = 0; trigger = fault_at; escaped = false;
        unsigned bytes = 0;
        BenchInvocationResult outcome;
        double ns = bench_time_one(&kernel, 1, memory, sizeof(memory), 0, &seed, 2, &bytes, &outcome);
        if (escaped || bench_guard_active || bytes != 4) return 2;
        if (!fault_at) {
            if (ns < 0 || outcome.status != BENCH_NATIVE || calls != 1010) return 3;
        } else if (ns != -1 || outcome.status != BENCH_UNSUPPORTED || calls != fault_at ||
                   outcome.opcode != 0xfc21102a || outcome.pc != 0x12345678) return 4;
    }
    for (int failure = 0; failure < 2; ++failure) {
        calls = 0; trigger = 0;
        compile_ok = failure != 0;
        compiled_ops = failure ? 1 : 2;
        unsigned bytes = 0;
        BenchInvocationResult outcome;
        double ns = bench_time_one(&kernel, 1, memory, sizeof(memory), 0, &seed, 2, &bytes, &outcome);
        if (ns != -1 || outcome.status != BENCH_INVALID || bench_guard_active ||
            calls != (failure ? 1010u : 0u)) return 5;
    }
    puts("bench-time-one-control PASS native warmup-fallback sample-fallback");
}
