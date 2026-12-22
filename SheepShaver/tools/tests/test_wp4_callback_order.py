# SPDX-License-Identifier: MIT
"""Run the isolated callback-order synthetic suite; never launch QEMU."""
import subprocess
import sys
import unittest
from pathlib import Path

class CallbackOrder(unittest.TestCase):
    def test_offline_suite(self):
        script = Path(__file__).parents[1] / 'experimental/wp4-callback-order/test_offline.py'
        result = subprocess.run([sys.executable, str(script), '-v'], text=True, capture_output=True, timeout=120)
        # Nested unittest rows would be mistaken for aggregate test rows. Keep
        # failures diagnostic, and mark the wrapper skipped if its producer
        # harness was unavailable even though portable checker tests ran.
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        if "skipped=" in result.stderr:
            self.skipTest("producer harness UNMEASURED; portable controls ran")

if __name__ == '__main__':
    unittest.main()
