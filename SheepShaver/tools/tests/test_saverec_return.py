"""Exercise the selected save-record return join, mutations and production adapter."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parent
HEADER = ROOT / "src/include/ns_saverec_return.h"
FIXTURE = TOOLS / "tests/saverec-return-test.cpp"
GLUE = ROOT / "src/kpx_cpu/sheepshaver_glue.cpp"
JIT = ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp"

MUTATIONS = {
    "allow-multi-bit": ("(bit & (bit - 1u))", "false"),
    "skip-operand-match": ("(bitmap.inuse & ~bit) != operand", "false"),
    "skip-readback-inuse": ("bitmap.inuse == join_.after", "true"),
    "skip-readback-pa": ("bitmap.physical == join_.before.physical", "true"),
    "skip-readback-scope": ("stage_ == Stage::before && join_.unwind.same_scope(stamp)", "stage_ == Stage::before"),
    "skip-restored-sp": ("stamp.sp == join_.restored_sp", "true"),
    "allow-odd-ctr": ("(ctr & 1u)", "false"),
    "skip-target-check": ("pc == covered_target", "true"),
}

ADAPTER_HARNESS = r"""
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ns_saverec_return.h"

using uint32 = uint32_t;
struct powerpc_registers {
    uint32 gpr[32]{};
    uint32 lr{}, ctr{};
};

static uint32 s_srd_ecb = 0x68fff000u;
static int s_srd_on = 1;
static bool s_srd_rom_ok = true;
static double s_srd_first_gt2_t = -1;
static uintptr_t VMBaseDiff = 0;
static uint32 bitmap_page_word = 0x68fff0e8u;
static uint32 inuse;
static bool readable = true;

static uint32 vm_wrap_address(uint32 address) { return address; }
static bool ns_host_span_readable(uintptr_t, size_t) { return readable; }
static bool TrampolineLoaderActiveRomIsExactV0228() { return s_srd_rom_ok; }
static bool srd_resolve(uint32 *pa, const char **) { *pa = bitmap_page_word; return true; }

static uint32 vm_phys_read_memory_4(uint32 address)
{
    return address == bitmap_page_word ? 0xfe000000u : inuse;
}

/* EXTRACTED_ADAPTER */

static void sequence(bool fault, bool mapping_invalid, uint32 target, uint32 bit = 0x20000000u)
{
    powerpc_registers regs;
    inuse = 0xe0000000u | bit;
    readable = true;
    regs.gpr[1] = 0x07d110c8u;
    regs.gpr[31] = s_srd_ecb;
    regs.gpr[6] = bit;
    regs.gpr[7] = inuse & ~bit;
    regs.lr = 0x6806e244u;
    regs.ctr = target;
    ns_saverec_return_instruction(&regs, 0x6806e474u);
    if (fault) saverec_return_gap();
    if (mapping_invalid) readable = false;
    inuse = regs.gpr[7];
    ns_saverec_return_instruction(&regs, 0x6806e478u);
    regs.gpr[1] += 0x318u;
    ns_saverec_return_instruction(&regs, 0x6806e488u);
    ns_saverec_return_instruction(&regs, 0x6806c40cu);
    ns_saverec_return_instruction(&regs, 0x6806c410u);
}

int main() {
    assert(setenv("NS_SAVEREC_RETURN", "1", 1) == 0);
    assert(setenv("NS_SAVEREC_DEPTH", "1", 1) == 0);
    assert(ns_saverec_return_site(0x6806e474u, 0x90ff00ecu));
    assert(!ns_saverec_return_site(0x6806e474u, 0x90ff04ecu));
    assert(!ns_saverec_return_site(0x6806e470u, 0x7ce73078u));
    s_srd_rom_ok = false;
    assert(!ns_saverec_return_site(0x6806e474u, 0x90ff00ecu));
    s_srd_rom_ok = true;

    sequence(true, false, 0x6806c410u);
    sequence(false, true, 0x6806c410u);
    sequence(false, false, 0x6806c414u);
    assert(!s_save_return_control_logged);
    sequence(false, false, 0x6806c410u);
    assert(s_save_return_control_logged && !s_save_return_remaining);
    sequence(false, false, 0x6806c410u);
    s_srd_first_gt2_t = 2;
    saverec_return_warn(4, {0x68fff0ecu, 0xfe000000u, 0xf0000000u});
    assert(!s_save_return_remaining);
    saverec_return_warn(3, {0x68fff0ecu, 0xfe000000u, 0xc1000000u});
    assert(!s_save_return_remaining);
    saverec_return_warn(3, {0x68fff0ecu, 0xfe000000u, 0xe0000000u});
    sequence(false, false, 0x6806c410u, 0x10000000u);
    bitmap_page_word += 0x1000u;
    sequence(false, false, 0x6806c410u);
    bitmap_page_word -= 0x1000u;
    assert(s_save_return_remaining == 0xe0000000u);
    sequence(true, false, 0x6806c410u);
    assert(s_save_return_remaining == 0xe0000000u);
    sequence(false, false, 0x6806c410u);
    sequence(false, false, 0x6806c410u);
    assert(s_save_return_remaining == 0xc0000000u);
    sequence(false, false, 0x6806c410u, 0x40000000u);
    sequence(false, false, 0x6806c410u, 0x80000000u);
    assert(!s_save_return_remaining);
    std::puts("PASS: exact site/word gates, warning bit coverage and adapter refusal controls");
}
"""


class SaveRecordReturnTest(unittest.TestCase):
    def test_join_and_refusals(self):
        with tempfile.TemporaryDirectory(prefix="ns-saverec-return-") as directory:
            executable = Path(directory) / "saverec-return-test"
            subprocess.run(
                [os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra",
                 "-Werror", "-I", str(HEADER.parent), str(FIXTURE),
                 "-o", str(executable)],
                check=True, timeout=120,
            )
            subprocess.run([str(executable)], check=True, timeout=30)

    def test_header_mutations_are_killed(self):
        text = HEADER.read_text()
        for name, (old, new) in MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(text.count(old), 1, name)
                with tempfile.TemporaryDirectory(prefix="ns-saverec-mut-") as directory:
                    inc = Path(directory) / "inc"
                    inc.mkdir()
                    (inc / HEADER.name).write_text(text.replace(old, new, 1))
                    executable = Path(directory) / "saverec-return-test"
                    cc = subprocess.run(
                        [os.environ.get("CXX", "c++"), "-std=c++17", "-I", str(inc),
                         str(FIXTURE), "-o", str(executable)],
                        capture_output=True, text=True, timeout=120,
                    )
                    if cc.returncode == 0:
                        run = subprocess.run([str(executable)], capture_output=True, text=True, timeout=30)
                        self.assertNotEqual(run.returncode, 0, f"mutation {name} survived")

    def test_production_adapter_and_hooks(self):
        glue = GLUE.read_text()
        jit = JIT.read_text()
        start = glue.index("// Follow the selected v02.28 native release")
        end = glue.index("/* One call per delivered exception", start)
        adapter = glue[start:end]
        self.assertIn("saverec_return_gap();", glue[end:glue.index("const uint64_t now_ns", end)])
        self.assertIn("saverec_return_warn(depth, {pa + 4u, s_srd_exist, inuse});", glue[glue.index("if (depth > 2", end):])
        sigsegv = glue.index("sigsegv_return_t sigsegv_handler(")
        self.assertIn("saverec_return_gap();", glue[sigsegv:glue.index("Screen_fault_handler", sigsegv)])
        self.assertIn("emit_saverec_return_instruction(jit, cur_pc, op);", jit)
        # The callback BLR may clobber cached FPRs (V16-V23); the emitter must
        # drop the FP register cache after the call, not before it.
        emitter = jit.split("static void emit_saverec_return_instruction(", 1)[1].split("\n}", 1)[0]
        self.assertLess(emitter.index("a64_blr(jit.emit, 16);"), emitter.index("ra_fp_reset(jit);"))

        with tempfile.TemporaryDirectory(prefix="ns-saverec-adapter-") as directory:
            src = Path(directory) / "adapter-test.cpp"
            exe = Path(directory) / "adapter-test"
            src.write_text(ADAPTER_HARNESS.replace("/* EXTRACTED_ADAPTER */", adapter))
            subprocess.run(
                [os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra",
                 "-Werror", "-I", str(HEADER.parent), str(src), "-o", str(exe)],
                check=True, timeout=120,
            )
            res = subprocess.run([str(exe)], capture_output=True, text=True, check=True, timeout=30)
            self.assertIn("phase=control pa=68fff0ec before=e0000000 after=c0000000", res.stderr)
            self.assertIn("phase=after-warning pa=68fff0ec before=e0000000 after=c0000000", res.stderr)
            self.assertEqual(res.stderr.count("phase=after-warning"), 3)
            self.assertEqual(res.stderr.count("warning_inuse=e0000000"), 3)


if __name__ == "__main__":
    unittest.main()
