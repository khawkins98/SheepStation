#!/usr/bin/env python3
"""Compiled unit tests for NS_M18_INTERP_EMULOP_DEPTH1 (ns_interp_emulop_depth1.h)."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INCLUDE = ROOT / "src/include"
FIXTURE = ROOT / "tools/tests/interp-emulop-depth1-test.cpp"


class InterpEmulOpDepth1Test(unittest.TestCase):
    def run_fixture(self, nonapple=False):
        with tempfile.TemporaryDirectory(prefix="ss-interp-d1-") as tmpdir:
            binary = Path(tmpdir) / "test"
            cmd = [
                os.environ.get("CXX", "c++"),
                "-std=c++17",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(INCLUDE),
            ]
            if nonapple:
                cmd.append("-DNS_BRIDGE_TEST_FORCE_NONAPPLE=1")
            cmd += [str(FIXTURE), "-o", str(binary)]
            compiled = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("PASS", run.stdout)
            return run

    @unittest.skipUnless(sys.platform == "darwin", "host mach_vm_read_overwrite probe requires macOS")
    def test_host_mach_probe_default_on_and_opt_out(self):
        run = self.run_fixture(nonapple=False)
        self.assertIn("origin=NOT-ROM ADMIT", run.stderr)
        self.assertIn("kernel copy refused; opcode unknown, not dereferenced", run.stderr)
        self.assertIn("[EMULOP-BRIDGE-D1] HIST opc=UNREADABLE arrivals=2", run.stderr)
        self.assertIn("refused_gate_off=1 refused_unreadable=2", run.stderr)

    def test_nonapple_fallback_refuses_without_resolving_gate(self):
        run = self.run_fixture(nonapple=True)
        self.assertIn("NS_M18_INTERP_EMULOP_DEPTH1=UNRESOLVED (site never reached)", run.stderr)
        self.assertIn("refused_gate_off=0 refused_unreadable=2", run.stderr)
        self.assertIn("Gate is UNRESOLVED", run.stderr)


if __name__ == "__main__":
    unittest.main()
