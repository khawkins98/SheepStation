"""Execute production producer-stop seams with mocked host services, never a guest."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def function(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


class ProducerStopTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.TemporaryDirectory(prefix="ram-producer-stop-")
        cls.directory = Path(cls.work.name)
        glue = (ROOT / "SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp").read_text()
        unix = (ROOT / "SheepShaver/src/Unix/main_unix.cpp").read_text()
        patches = (ROOT / "SheepShaver/src/rom_patches.cpp").read_text()
        hook = function(glue, "void ns_m18_capture_trampoline_hwinfo(")
        entry = function(unix, "static void ns_ram_producer_require_interpreter_entry(")
        # Extract the actual active-profile assignment, with an intentionally
        # permissive AllowedFor mock: only explicit diagnostic intent may make
        # ordinary256 select the generic aperture; other admitted sizes use the
        # guest-owned map even without a diagnostic request.
        profile_start = patches.index("profile.coherent_guest_pagemap =")
        assignment = patches[profile_start:patches.index(";", profile_start) + 1]
        program = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include "newworld_ram_capacity.h"
using uint32 = uint32_t;
static uint32_t RAMBase, RAMSize;
static uint32_t g_ns_trampoline_hwinfo, g_ns_trampoline_processor_info;
static bool requested = true, loaded = true, exact_rom = true, zero_rom;
static bool permissive_allowed, fail_setenv;
static unsigned reads, phase_marks;
static bool NewWorldRamProducerProbeRequested() { return requested; }
static bool NewWorldRamProducerProbeAllowedFor(uint32_t base, uint32_t size) {
    return permissive_allowed || (requested && base == 0 && NewWorldRamProducerCapacity(size));
}
static bool TrampolineLoaderRan() { return loaded; }
static uint32_t TrampolineRomVirt() { return zero_rom ? 0 : 0x00c00000u; }
static uint32_t TrampolineRomVirtPlanned() { return 0x00c00000u; }
static bool TrampolineLoaderActiveRomIsExactV0228() { return exact_rom; }
static uint32_t ReadMacInt32(uint32_t address) {
    if ((address & 3u) || address >= RAMSize || RAMSize - address < 4)
        std::_Exit(99); // An invalid pointer must never reach a memory service.
    ++reads;
    return address == 0x1360 ? 0x4000u : address == 0x2010 ? 0x1000u : 0;
}
static void ns_boot_phase_mark(const char *) { ++phase_marks; }
static void report() {
    std::fprintf(stderr, "TEST-READS=%u PHASES=%u HWINFO=%u PROCINFO=%u\n", reads,
                 phase_marks, g_ns_trampoline_hwinfo, g_ns_trampoline_processor_info);
}
static int test_setenv(const char *key, const char *value, int overwrite) {
    return fail_setenv ? -1 : ::setenv(key, value, overwrite);
}
''' + hook + r'''
#define setenv test_setenv
''' + entry + r'''
#undef setenv
static bool active_profile() {
    struct { bool coherent_guest_pagemap, ram_producer_only; } profile = {};
    profile.ram_producer_only = NewWorldRamProducerProbeRequested();
''' + assignment + r'''
    return profile.coherent_guest_pagemap;
}
int main(int argc, char **argv) {
    if (argc != 4) return 2;
    RAMSize = std::strtoul(argv[1], NULL, 10) << 20;
    const char *kind = argv[2], *scenario = argv[3];
    std::atexit(report);
    if (!std::strcmp(kind, "profile")) {
        permissive_allowed = true;
        requested = !std::strcmp(scenario, "on");
        ::setenv("NS_M18_XLATE", "1", 1);
        std::printf("SELECTED=%u\n", (unsigned)active_profile());
        return 0;
    }
    if (!std::strcmp(kind, "range")) {
        ::unsetenv("NS_JIT_INTERP_RANGE");
        if (!std::strcmp(scenario, "same"))
            ::setenv("NS_JIT_INTERP_RANGE", "00f10000-00f10010", 1);
        if (!std::strcmp(scenario, "conflict"))
            ::setenv("NS_JIT_INTERP_RANGE", "50000000-50000010", 1);
        fail_setenv = !std::strcmp(scenario, "set-failure");
        requested = std::strcmp(scenario, "off") != 0;
        ns_ram_producer_require_interpreter_entry();
        std::printf("AFTER-RANGE=%s\n", std::getenv("NS_JIT_INTERP_RANGE") ?
                    std::getenv("NS_JIT_INTERP_RANGE") : "unset");
        return 0;
    }
    uint32_t pc = 0x00f10000u, r3 = 0x1000, r4 = 0x2000, r5 = 0x3000;
    if (!std::strcmp(scenario, "cached")) {
        g_ns_trampoline_hwinfo = 1; g_ns_trampoline_processor_info = 2;
    }
    if (!std::strcmp(scenario, "zero-config")) r3 = 0;
    if (!std::strcmp(scenario, "unaligned-config")) r3 = 0x1001;
    if (!std::strcmp(scenario, "past-config")) r3 = RAMSize - 0x360;
    if (!std::strcmp(scenario, "past-processor")) r4 = RAMSize - 4;
    if (!std::strcmp(scenario, "past-system")) r5 = RAMSize - 4;
    if (!std::strcmp(scenario, "wrong-rom")) exact_rom = false;
    if (!std::strcmp(scenario, "wrong-entry")) pc += 4;
    if (!std::strcmp(scenario, "no-loader")) loaded = false;
    if (!std::strcmp(scenario, "zero-rom")) zero_rom = true;
    ns_m18_capture_trampoline_hwinfo(pc, r3, r4, r5, 0x4000);
    std::puts("AFTER-HOOK");
    return 0;
}
'''
        source = cls.directory / "producer.cpp"
        cls.binary = cls.directory / "producer"
        source.write_text(program)
        subprocess.run(["c++", "-std=c++11", "-I", str(ROOT / "SheepShaver/src/include"),
                        str(source), "-o", str(cls.binary)], check=True, capture_output=True, timeout=120)
        cls.unix = unix

    @classmethod
    def tearDownClass(cls):
        cls.work.cleanup()

    def run_case(self, size, kind, scenario):
        return subprocess.run([str(self.binary), str(size), kind, scenario],
                              capture_output=True, text=True, timeout=5, env=os.environ.copy())

    def test_matching_entry_always_stops_before_following_instruction(self):
        for size in (64, 128, 256, 512):
            for scenario in ("valid", "cached", "zero-config", "unaligned-config",
                             "past-config", "past-processor", "past-system", "wrong-rom"):
                with self.subTest(size=size, scenario=scenario):
                    result = self.run_case(size, "hook", scenario)
                    self.assertEqual(result.returncode, 78, result.stderr)
                    self.assertNotIn("AFTER-HOOK", result.stdout)
                    self.assertEqual(result.stderr.count("[RAM-PRODUCER] STOP"), 1)
                    self.assertIn("PHASES=0", result.stderr)
                    if scenario in ("valid", "cached"):
                        self.assertIn("bounds=PASS", result.stderr)
                        self.assertEqual(result.stderr.count("[RAM-PRODUCER] BANK slot="), 26)
                        self.assertNotIn("TEST-READS=0 ", result.stderr)
                    else:
                        self.assertIn("bounds=REFUSED", result.stderr)
                        self.assertIn("TEST-READS=0 ", result.stderr)
                        self.assertNotIn("[RAM-PRODUCER] BANK", result.stderr)
                    self.assertIn("HWINFO=1 PROCINFO=2" if scenario == "cached" else
                                  "HWINFO=0 PROCINFO=0", result.stderr)
        result = self.run_case(96, "hook", "valid")
        self.assertEqual(result.returncode, 78)
        self.assertIn("bounds=REFUSED", result.stderr)
        self.assertIn("TEST-READS=0 ", result.stderr)

    def test_nonmatching_entry_or_unplaced_loader_is_not_a_capture(self):
        for scenario in ("wrong-entry", "no-loader", "zero-rom"):
            with self.subTest(scenario=scenario):
                result = self.run_case(128, "hook", scenario)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("AFTER-HOOK", result.stdout)
                self.assertNotIn("[RAM-PRODUCER]", result.stderr)
                self.assertIn("TEST-READS=0 ", result.stderr)

    def test_actual_active_profile_assignment_preserves_default_and_diagnostic_intent(self):
        for size in (64, 128, 256, 512):
            for scenario in ("on", "off"):
                with self.subTest(size=size, scenario=scenario):
                    result = self.run_case(size, "profile", scenario)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    expected = int(size != 256 or scenario == "on")
                    self.assertEqual(result.stdout.strip(), f"SELECTED={expected}")

    def test_forced_interpreter_entry_and_conflict_refusal(self):
        finalizer = function(self.unix, "static void ns_architecture_finalize(")
        self.assertIn("ns_ram_producer_require_interpreter_entry();", finalizer)
        for scenario in ("unset", "same", "off", "conflict", "set-failure"):
            with self.subTest(scenario=scenario):
                result = self.run_case(128, "range", scenario)
                refused = scenario in ("conflict", "set-failure")
                self.assertEqual(result.returncode, 78 if refused else 0, result.stderr)
                if refused:
                    self.assertNotIn("AFTER-RANGE", result.stdout)
                    self.assertIn("[RAM-PRODUCER] REFUSED:", result.stderr)
                elif scenario == "off":
                    self.assertIn("AFTER-RANGE=unset", result.stdout)
                    self.assertNotIn("[RAM-PRODUCER] mandatory", result.stderr)
                else:
                    self.assertIn("AFTER-RANGE=00f10000-00f10010", result.stdout)
                    self.assertIn("mandatory interpreter entry=00f10000", result.stderr)


if __name__ == "__main__":
    unittest.main()
