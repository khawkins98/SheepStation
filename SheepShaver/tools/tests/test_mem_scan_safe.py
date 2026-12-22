"""Compile and run the #1569 copied-page scanner controls."""
from pathlib import Path
import os
import signal
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PPC = ROOT / "src/kpx_cpu/src/cpu/ppc"


class MemScanSafeTest(unittest.TestCase):
    def compile_run(self, force_nonapple=False, mutation=None):
        with tempfile.TemporaryDirectory(prefix="ns1569-") as temp:
            directory = Path(temp)
            binary = directory / "test"
            header = (PPC / "mem_scan_safe.h").read_text()
            if mutation == "bridge_refused_page":
                header = header.replace("stats->refused++;\n\t\t\tprior_ok = false;",
                                        "stats->refused++;\n\t\t\t/* mutation: retain stale adjacency */")
                header = header.replace("prior_ok && prior_ea + NS_MEM_SCAN_PAGE_SIZE == ea",
                                        "prior_ok")
            (directory / "mem_scan_safe.h").write_text(header)
            cmd = [os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror"]
            if force_nonapple:
                cmd.append("-DNS_MEM_SCAN_FORCE_NONAPPLE=1")
            cmd += ["-I", str(directory), "-I", str(PPC),
                    str(ROOT / "tools/tests/mem-scan-safe-test.cpp"), "-o", str(binary)]
            compiled = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            if mutation:
                self.assertEqual(run.returncode, -signal.SIGABRT, run.stdout + run.stderr)
            else:
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            return run.stdout

    def test_native_copy_and_scanner(self):
        output = self.compile_run()
        self.assertIn("synthetic-cross-page=1 refused-neighbor=1", output)
        if os.uname().sysname == "Darwin":
            self.assertIn("darwin-rw=1 darwin-prot-none-refused=1 darwin-unmapped-refused=1", output)
        else:
            self.assertIn("compiled-policy=nonapple copy-policy=refuse", output)

    def test_forced_nonapple_policy(self):
        output = self.compile_run(force_nonapple=True)
        self.assertIn("compiled-policy=nonapple copy-policy=refuse", output)

    def test_refused_page_breaks_cross_page_identity(self):
        self.compile_run(force_nonapple=True, mutation="bridge_refused_page")


if __name__ == "__main__":
    unittest.main()
