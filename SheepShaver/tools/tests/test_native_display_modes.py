"""Compile and run the native driver-mode policy's adversarial fixtures."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

class NativeDisplayModePolicy(unittest.TestCase):
    def test_driver_modes_and_malformed_or_placeholder_outputs(self):
        compiler = shutil.which("c++")
        self.assertIsNotNone(compiler, "native display policy test needs a C++ compiler")
        with tempfile.TemporaryDirectory(prefix="native-display-modes-") as d:
            binary = Path(d) / "test"
            compiled = subprocess.run([compiler, "-std=c++17", "-pthread", "-I", str(ROOT / "src/include"),
                            str(ROOT / "tools/tests/test_native_display_modes.cpp"), "-o", str(binary)],
                           capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS native ATI mode policy", result.stdout)

if __name__ == "__main__":
    unittest.main()
