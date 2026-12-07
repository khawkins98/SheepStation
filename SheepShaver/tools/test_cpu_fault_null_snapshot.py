#!/usr/bin/env python3
"""#3018 item 2: exercise sigsegv_handler's NULL-snapshot branch from real source text.

Extracts `ns_cpu_fault_snapshot()` and the entry-through-NULL-branch prefix of
`sigsegv_handler()` verbatim from `src/kpx_cpu/sheepshaver_glue.cpp`, compiles them
against minimal portable C++ stubs (no macOS-only headers), and proves:
  1. When teardown has unpublished the CPU (`s_cpu_shared == NULL`),
     `ns_cpu_fault_snapshot()` returns NULL and `sigsegv_handler()` emits the
     rate-limited notice and returns `SIGSEGV_RETURN_FAILURE` (never
     `SIGSEGV_RETURN_SUCCESS`, which would re-execute the faulting instruction in
     a tight loop), without dereferencing NULL or calling `dump_registers_of()`,
     `dump_log_of()`, or `QuitEmulator()`.
  2. Rate-limiting emits the notice for the first 5 NULL-snapshot faults and
     suppresses subsequent ones while still returning `SIGSEGV_RETURN_FAILURE`.
  3. Under a live published CPU (positive control), the NULL branch is not taken
     and execution proceeds to `cpu->pc()`, dumps, and `QuitEmulator()`.
  4. Runtime mutations of the extracted production branch (returning SUCCESS or
     SKIP_INSTRUCTION, disabling the NULL guard, falling through, removing the
     rate limit, or silencing the notice) all compile cleanly and FAIL at run time.

Also runs `jit-test/run-cpu-lifetime.py --placement-only` so CI (`test-tools-ci`)
exercises the static rules and all static bypass self-tests automatically.

DELIBERATE LIMIT: compiles the extracted handler prefix against stubs rather than
installing a live Mach/POSIX signal handler or booting a guest.
"""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
GLUE = ROOT / 'src' / 'kpx_cpu' / 'sheepshaver_glue.cpp'
PLACEMENT_SCRIPT = ROOT / 'jit-test' / 'run-cpu-lifetime.py'

SNAP_BEGIN = 'static inline sheepshaver_cpu *ns_cpu_fault_snapshot(void)\n{'
SNAP_END = '\n}'
HANDLER_BEGIN = 'sigsegv_return_t sigsegv_handler(sigsegv_info_t *sip)\n{'
HANDLER_END = '\tconst uint32 pc = cpu->pc();'
NULL_BRANCH_ANCHOR = '\tif (cpu == NULL) {\n'

FIXTURE = r'''
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uintptr_t uintptr;
typedef uint32_t uint32;

#define CHECK(c) do { \
    if (!(c)) { \
        fprintf(stderr, "CHECK FAILED line %d: %s\n", __LINE__, #c); \
        fflush(stderr); \
        exit(2); \
    } \
} while (0)

enum sigsegv_return_t {
    SIGSEGV_RETURN_SUCCESS = 0,
    SIGSEGV_RETURN_FAILURE = 1,
    SIGSEGV_RETURN_SKIP_INSTRUCTION = 2,
    SIGSEGV_RETURN_STATE_MODIFIED = 3
};

struct sigsegv_info_t {
    uintptr addr;
};

static inline void *sigsegv_get_fault_address(sigsegv_info_t *sip) {
    return reinterpret_cast<void *>(sip->addr);
}

namespace wp4_context_native {
    static unsigned faults = 0;
    static void note_fault() { ++faults; }
}

// The save-record adapter fixture exercises the actual cancellation logic.
static void saverec_return_gap() {}

extern bool Screen_fault_handler(sigsegv_info_t *sip);
bool Screen_fault_handler(sigsegv_info_t *) {
    return false;
}

static unsigned g_cpu_pc_calls = 0;
static unsigned g_cpu_lr_calls = 0;
static unsigned g_cpu_msr_calls = 0;
static unsigned g_dump_registers_calls = 0;
static unsigned g_dump_log_calls = 0;
static unsigned g_quit_emulator_calls = 0;
static unsigned g_quit_emulator_fatal_calls = 0;
static unsigned g_fell_through_calls = 0;
static unsigned g_nkwg_calls = 0;
static unsigned g_rtbg_calls = 0;
static unsigned g_ct_hits = 0;
static uint32 g_nkwg_last_pc = 0xffffffffu, g_nkwg_last_lr = 0xffffffffu;
static uint32 g_rtbg_last_pc = 0xffffffffu, g_rtbg_last_lr = 0xffffffffu, g_rtbg_last_msr = 0xffffffffu;
static uint32 g_last_pc = 0;

struct sheepshaver_cpu {
    volatile uint32 pc_val;
    volatile uint32 lr_val;
    volatile uint32 msr_val;
    uint32 pc() const { ++g_cpu_pc_calls; return pc_val; }
    uint32 lr() const { ++g_cpu_lr_calls; return lr_val; }
    uint32 msr_reg() const { ++g_cpu_msr_calls; return msr_val; }
};

static sheepshaver_cpu *g_last_dump_cpu = NULL;
static std::atomic<sheepshaver_cpu *> s_cpu_shared(NULL);

@@SNAPSHOT_FN@@

static int g_nkwg_armed = 0;
static int g_rtbg_armed = 0;
static const uintptr ROMBaseHost = 0x10000000u;
static const uintptr ROM_SIZE = 0x00400000u;

#if defined(__APPLE__) && defined(_STRUCT_ARM_THREAD_STATE64)
static int g_edp_fm_active = 0;
static uintptr g_edp_fm_host_lo = 0, g_edp_fm_host_hi = 0;
static int mmio_bus_active = 0;
static uintptr VMBaseDiff = 0;
static inline void *sigsegv_get_thread_state(sigsegv_info_t *) { return NULL; }
static bool ns_m18_edp_fastmem_dispatch(uintptr, void *) { return false; }
static bool MMIOBusInRange(uint32) { return false; }
static bool MMIOMachFaultDispatch(uint32, void *) { return false; }
#endif

enum { NS_CT_ROM_WRITE_DROP = 1 };
static void ns_ct_hit(int, uint32) { ++g_ct_hits; }

static bool ns_nk_window_guard_fault(sigsegv_info_t *, uintptr, uint32 pc, uint32 lr,
                                     sigsegv_return_t *) {
    ++g_nkwg_calls;
    g_nkwg_last_pc = pc;
    g_nkwg_last_lr = lr;
    return false;
}

static bool ns_rtbg_fault(sigsegv_info_t *, uintptr, uint32 pc, uint32 lr, uint32 msr,
                          sigsegv_return_t *) {
    ++g_rtbg_calls;
    g_rtbg_last_pc = pc;
    g_rtbg_last_lr = lr;
    g_rtbg_last_msr = msr;
    return false;
}

static void dump_registers_of(sheepshaver_cpu *c) {
    ++g_dump_registers_calls;
    g_last_dump_cpu = c;
}

static void dump_log_of(sheepshaver_cpu *c) {
    ++g_dump_log_calls;
    g_last_dump_cpu = c;
}

static void QuitEmulator(void) __attribute__((unused));
static void QuitEmulator(void) {
    ++g_quit_emulator_calls;
}

static void QuitEmulatorFatalFault(void) {
    ++g_quit_emulator_fatal_calls;
}

@@HANDLER_PREFIX@@
#endif
    g_last_pc = pc;
    ++g_fell_through_calls;
    dump_registers_of(cpu);
    dump_log_of(cpu);
    QuitEmulatorFatalFault();
    return SIGSEGV_RETURN_FAILURE;
}

int main() {
    sheepshaver_cpu live_cpu = { 0x40812340u, 0x40812344u, 0x0000d032u };

    // 1. Publish then unpublish (teardown sequence): snapshot must read NULL.
    s_cpu_shared.store(&live_cpu, std::memory_order_release);
    CHECK(ns_cpu_fault_snapshot() == &live_cpu);
    s_cpu_shared.store(NULL, std::memory_order_release);
    CHECK(ns_cpu_fault_snapshot() == NULL);

    // 2. Repeated faults after teardown unpublish: every call must return
    //    SIGSEGV_RETURN_FAILURE (never SUCCESS/SKIP), never deref NULL, and
    //    never call dumps, QuitEmulator(), or QuitEmulatorFatalFault().
    for (unsigned i = 1; i <= 8; ++i) {
        g_nkwg_armed = (i == 2) ? 1 : 0;
        g_rtbg_armed = (i == 2) ? 1 : 0;
        sigsegv_info_t si = { static_cast<uintptr>(0xdead0000u + i) };
        sigsegv_return_t ret = sigsegv_handler(&si);
        CHECK(ret == SIGSEGV_RETURN_FAILURE);
        CHECK(ret != SIGSEGV_RETURN_SUCCESS);
        CHECK(ret != SIGSEGV_RETURN_SKIP_INSTRUCTION);
        CHECK(g_cpu_pc_calls == 0);
        CHECK(g_cpu_lr_calls == 0);
        CHECK(g_cpu_msr_calls == 0);
        CHECK(g_fell_through_calls == 0);
        CHECK(g_dump_registers_calls == 0);
        CHECK(g_dump_log_calls == 0);
        CHECK(g_quit_emulator_calls == 0);
        CHECK(g_quit_emulator_fatal_calls == 0);
        CHECK(g_ct_hits == 0);
    }
    CHECK(wp4_context_native::faults == 8);
    CHECK(g_nkwg_calls == 1 && g_nkwg_last_pc == 0u && g_nkwg_last_lr == 0u);
    CHECK(g_rtbg_calls == 1 && g_rtbg_last_pc == 0u && g_rtbg_last_lr == 0u && g_rtbg_last_msr == 0u);

    // 3. Positive control: with a published CPU, handler must NOT take the NULL
    //    branch and must reach cpu->pc(), dumps, and QuitEmulatorFatalFault().
    g_nkwg_armed = 0;
    g_rtbg_armed = 0;
    s_cpu_shared.store(&live_cpu, std::memory_order_release);
    sigsegv_info_t live_si = { static_cast<uintptr>(0xdead0009u) };
    sigsegv_return_t live_ret = sigsegv_handler(&live_si);
    CHECK(live_ret == SIGSEGV_RETURN_FAILURE);
    CHECK(g_cpu_pc_calls == 1);
    CHECK(g_last_pc == 0x40812340u);
    CHECK(g_fell_through_calls == 1);
    CHECK(g_dump_registers_calls == 1);
    CHECK(g_dump_log_calls == 1);
    CHECK(g_quit_emulator_calls == 0);
    CHECK(g_quit_emulator_fatal_calls == 1);
    CHECK(g_last_dump_cpu == &live_cpu);

    fflush(stderr);
    return 0;
}
'''

# Runtime mutations applied inside the extracted `if (cpu == NULL)` block.
# Each must compile cleanly and FAIL when executed/checked.
MUTATIONS = {
    # Exact #3018 item 2 mutant: returning SUCCESS re-executes the faulting insn forever.
    'return-success': (
        'return SIGSEGV_RETURN_FAILURE;',
        'return SIGSEGV_RETURN_SUCCESS;',
    ),
    'return-skip': (
        'return SIGSEGV_RETURN_FAILURE;',
        'return SIGSEGV_RETURN_SKIP_INSTRUCTION;',
    ),
    'null-check-disabled': (
        'if (cpu == NULL)',
        'if (false)',
    ),
    'fallthrough-no-return': (
        'return SIGSEGV_RETURN_FAILURE;',
        '(void)addr;',
    ),
    'calls-quit-emulator': (
        'return SIGSEGV_RETURN_FAILURE;',
        'QuitEmulator(); return SIGSEGV_RETURN_FAILURE;',
    ),
    'calls-quit-fatal': (
        'return SIGSEGV_RETURN_FAILURE;',
        'QuitEmulatorFatalFault(); return SIGSEGV_RETURN_FAILURE;',
    ),
    'rate-limit-removed': (
        'if (reported < 5)',
        'if (reported < 1000)',
    ),
    'notice-silenced': (
        'if (reported < 5)',
        'if (reported < 0)',
    ),
}


def extract_production_slices(glue_text: str):
    """Extract ns_cpu_fault_snapshot() and sigsegv_handler's entry-to-NULL-branch prefix."""
    if glue_text.count(SNAP_BEGIN) != 1:
        raise AssertionError('ns_cpu_fault_snapshot anchor not unique')
    s0 = glue_text.index(SNAP_BEGIN)
    s1 = glue_text.index(SNAP_END, s0) + len(SNAP_END)
    snapshot_fn = glue_text[s0:s1]

    if glue_text.count(HANDLER_BEGIN) != 1:
        raise AssertionError('sigsegv_handler anchor not unique')
    h0 = glue_text.index(HANDLER_BEGIN)
    h1 = glue_text.index(HANDLER_END, h0) + len(HANDLER_END)
    handler_prefix = glue_text[h0:h1]

    if handler_prefix.count(NULL_BRANCH_ANCHOR) != 1:
        raise AssertionError('NULL-snapshot branch anchor not unique inside sigsegv_handler')
    return snapshot_fn, handler_prefix


def mutate_null_branch(handler_prefix: str, old: str, new: str) -> str:
    pos = handler_prefix.index(NULL_BRANCH_ANCHOR)
    block = handler_prefix[pos:]
    if block.count(old) != 1:
        raise AssertionError(f'null-branch mutation anchor not unique: {old!r}')
    return handler_prefix[:pos] + block.replace(old, new, 1)


def verify_run_output(rc: int, stderr: str):
    """Return None on full PASS, or a diagnostic reason string on FAIL."""
    if rc != 0:
        return f'exit code {rc}: {stderr.strip()}'
    no_cpu_lines = [
        ln for ln in stderr.splitlines()
        if ln.startswith('[SIGSEGV] fault at ') and 'with NO CPU object yet' in ln
    ]
    if len(no_cpu_lines) != 5:
        return f'expected exactly 5 rate-limited NO-CPU lines, got {len(no_cpu_lines)}:\n{stderr}'
    for i, ln in enumerate(no_cpu_lines, start=1):
        if f'dead000{i}' not in ln.lower() or 'failing the access' not in ln:
            return f'line {i} missing expected address/text: {ln!r}'
    low = stderr.lower()
    for i in (6, 7, 8, 9):
        if f'dead000{i}' in low:
            return f'unexpected NO-CPU notice for fault #{i} (rate limit or positive control broken):\n{stderr}'
    return None


def compile_and_run(glue_text: str, std: str = 'c++11', mutation=None):
    snapshot_fn, handler_prefix = extract_production_slices(glue_text)
    if mutation is not None:
        old, new = mutation
        handler_prefix = mutate_null_branch(handler_prefix, old, new)
    src = (
        FIXTURE
        .replace('@@SNAPSHOT_FN@@', snapshot_fn)
        .replace('@@HANDLER_PREFIX@@', handler_prefix)
    )
    with tempfile.TemporaryDirectory(prefix='cpu-fault-null-') as td:
        work = Path(td)
        cpp = work / 'fixture.cpp'
        exe = work / 'fixture'
        cpp.write_text(src)
        cmd = [
            'c++', f'-std={std}', '-O1', '-Wall', '-Wextra', '-Werror',
            '-DENABLE_VOSF=1', '-DHAVE_SIGSEGV_SKIP_INSTRUCTION=1',
            '-o', str(exe), str(cpp),
        ]
        cc = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        if cc.returncode != 0:
            return 'compile', cc.stdout + cc.stderr
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        return run.returncode, run.stderr


class CpuFaultNullSnapshotBehaviouralTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.glue_text = GLUE.read_text()

    def test_null_snapshot_branch_behaviour_cpp11(self):
        rc, out = compile_and_run(self.glue_text, std='c++11')
        self.assertNotEqual(rc, 'compile', f'c++11 compile failed:\n{out}')
        err = verify_run_output(rc, out)
        self.assertIsNone(err, err)

    def test_null_snapshot_branch_behaviour_cpp17(self):
        rc, out = compile_and_run(self.glue_text, std='c++17')
        self.assertNotEqual(rc, 'compile', f'c++17 compile failed:\n{out}')
        err = verify_run_output(rc, out)
        self.assertIsNone(err, err)

    def test_null_snapshot_mutations_killed(self):
        for name, mutation in MUTATIONS.items():
            with self.subTest(mutation=name):
                rc, out = compile_and_run(self.glue_text, std='c++11', mutation=mutation)
                self.assertNotEqual(rc, 'compile', f'mutation {name} failed to compile:\n{out}')
                err = verify_run_output(rc, out)
                self.assertIsNotNone(err, f'mutation {name} survived behavioural check!\n{out}')


class CpuLifetimePlacementRunnerTest(unittest.TestCase):
    def test_run_cpu_lifetime_placement_and_mutants(self):
        # Hang bound, not a speed assertion: --placement-only compiles multiple
        # C++ mutants sequentially (~74 s on an idle Contabo runner, >120 s when
        # two CI runners overlap on 6 vCPUs). Match run-cpu-lifetime.py's 300 s
        # bound and test_configure_addressing.py's CONFIGURE_TIMEOUT_S = 300.
        proc = subprocess.run(
            [sys.executable, str(PLACEMENT_SCRIPT), '--placement-only'],
            capture_output=True, text=True, timeout=300,
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn('cpu-lifetime placement: PASS', proc.stdout)
        self.assertIn('guarded NULL failure return', proc.stdout)


if __name__ == '__main__':
    unittest.main()
