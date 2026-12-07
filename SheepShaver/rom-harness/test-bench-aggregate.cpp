#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "bench-guard.h"
// Only actual run_bench/metric/publication logic is included below. JIT calls,
// sample observations and I/O failure points are deterministic fixture inputs.
#ifdef __APPLE__
#undef __APPLE__
#endif
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0
#endif
#define ROM_HARNESS_MEM_PROT (PROT_READ|PROT_WRITE)
#define BENCH_N_SMALL 16
#define BENCH_N_BIG 144
struct PPCRegs { unsigned value; };
struct BenchKernel { const char *name; const char *desc; };
static const BenchKernel BENCH_KERNELS[] = {{"one", "one"}, {"two", "two"}};
static const int BENCH_NKERNELS = 2;
static bool ppc_jit_aarch64_init(int) { return true; }
static void seed_regs(PPCRegs *, unsigned, unsigned) {}
static const char *mode;
static int rounds;
static bool scenario(const char *name) { return strcmp(mode, name) == 0; }
static double bench_time_one(const BenchKernel *kernel, int body, uint8_t *, size_t,
        uint32_t, const PPCRegs *, long, uint32_t *bytes, BenchInvocationResult *out) {
    printf("fixture-observation kernel=%s body=%d\n", kernel->name, body);
    *out = {BENCH_NATIVE, 0, 0, 0};
    if (bytes) *bytes = body * 4;
    if (!strcmp(kernel->name, "one")) {
        if (scenario("fallback")) { *out = {BENCH_UNSUPPORTED, 0xfc21102a, 0x1234, 0}; return -1; }
        if (scenario("compile") || scenario("short")) { out->status = BENCH_INVALID; return -1; }
        if (scenario("signal")) { *out = {BENCH_INVALID, 0, 0, SIGBUS}; return -1; }
    }
    if (body == BENCH_N_SMALL) return 100;
    ++rounds;
    if (scenario("negative")) return 50;
    if (scenario("zero")) return 100;
    if (scenario("nan")) return NAN;
    if (scenario("infinity")) return INFINITY;
    if (scenario("noisy")) return rounds % 2 ? 110 : 1000;
    return 200;
}
// Inject failure at the libc boundary, keeping real temporary files/rename
// behavior for the positive case. A failed close still closes its real handle.
static int fixture_mkstemp(char *path) { if (scenario("mkstemp")) return -1; return mkstemp(path); }
static FILE *fixture_fdopen(int fd, const char *flags) { if (scenario("fdopen")) return NULL; return fdopen(fd, flags); }
static int fixture_fprintf(FILE *file, const char *format, const char *name, double ns, double a64) {
    if (scenario("write")) return -1;
    return fprintf(file, format, name, ns, a64);
}
static int fixture_fflush(FILE *file) { if (scenario("flush")) return EOF; return fflush(file); }
static int fixture_fsync(int fd) { if (scenario("sync")) return -1; return fsync(fd); }
static int fixture_fclose(FILE *file) { int result = fclose(file); return scenario("close") ? EOF : result; }
static int fixture_rename(const char *from, const char *to) { if (scenario("rename")) return -1; return rename(from, to); }
#define mkstemp fixture_mkstemp
#define fdopen fixture_fdopen
#define fprintf fixture_fprintf
#define fflush fixture_fflush
#define fsync fixture_fsync
#define fclose fixture_fclose
#define rename fixture_rename
#include "bench-aggregate-under-test.h"
int main(int argc, char **argv) {
    if (argc < 2) return 99;
    mode = argv[1];
    return run_bench(argc - 1, argv + 1);
}
