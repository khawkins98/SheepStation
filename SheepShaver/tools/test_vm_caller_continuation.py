"""Offline bounded continuation state and negative controls; not boot evidence."""
import pathlib
import subprocess
import tempfile
import unittest


class ContinuationTests(unittest.TestCase):
    def test_shutdown_snapshot_publication_and_timeout(self):
        source = pathlib.Path(__file__).with_name("vm-continuation-snapshot-test.cpp")
        with tempfile.TemporaryDirectory() as tmp:
            binary = pathlib.Path(tmp) / "snapshot"
            subprocess.run(["c++", "-std=c++11", "-pthread", "-Wall", "-Wextra", "-Werror",
                            str(source), "-o", str(binary)], check=True, timeout=120)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=30)
            self.assertIn("vm-continuation-snapshot: PASS", result.stdout)

    def test_actual_heap_producer_matches_load_contract(self):
        source = pathlib.Path(__file__).with_name("vm-continuation-owner-test.cpp")
        with tempfile.TemporaryDirectory() as tmp:
            binary = pathlib.Path(tmp) / "owner"
            subprocess.run(["c++", "-std=c++11", "-I", str(source.parent.parent / "src/include"),
                            str(source), "-o", str(binary)], check=True, timeout=120)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=30)
            self.assertIn("vm-continuation-owner: PASS", result.stdout)

    def test_validity_caps_and_loss_are_explicit(self):
        source = pathlib.Path(__file__).with_name("vm-caller-continuation-test.c")
        with tempfile.TemporaryDirectory() as tmp:
            binary = pathlib.Path(tmp) / "test"
            subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                            str(source), "-o", str(binary)], check=True, timeout=120)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=30)
            self.assertIn("vm-caller-continuation: PASS", result.stdout)


if __name__ == "__main__":
    unittest.main()
