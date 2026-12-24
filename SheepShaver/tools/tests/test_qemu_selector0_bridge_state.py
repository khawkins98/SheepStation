#!/usr/bin/env python3
import pathlib, subprocess, tempfile, unittest

HERE = pathlib.Path(__file__).parents[1]
class Selector0BridgeStateTest(unittest.TestCase):
    def test_c_fixture(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = pathlib.Path(tmp) / "bridge-test"
            subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                            str(HERE / "tests/qemu-selector0-bridge-state-test.c"), "-o", str(binary)], check=True, timeout=120)
            subprocess.run([str(binary)], check=True, timeout=30)
if __name__ == "__main__": unittest.main()
