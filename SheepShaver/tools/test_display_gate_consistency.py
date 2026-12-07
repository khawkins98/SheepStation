"""Architectural lint for the graduated NewWorld native-display gate.

The display device defaults on for NewWorld, so consumers must use the shared
``MachineNativeDisplayEnabled()`` resolver.  Reading the raw environment variable
recreates the #371 integration bug: the machine maps BAR0 while SDL believes the
device is off and skips its owned staging/presentation path.

Run: python3 -m unittest test_display_gate_consistency
"""

import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE_ROOT = ROOT / "src"
RAW_GATE = 'MachineEnvFlag("NS_M18_DISPLAY_DEVICE")'


class NativeDisplayGateConsistencyCase(unittest.TestCase):
    def test_no_production_consumer_reads_the_raw_gate(self):
        offenders = []
        for path in SOURCE_ROOT.rglob("*"):
            if path.suffix not in {".cpp", ".h"} or path.name.startswith("test_"):
                continue
            for line_no, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
                if RAW_GATE in line:
                    offenders.append(f"{path.relative_to(ROOT)}:{line_no}")

        self.assertEqual(
            offenders,
            [],
            "native-display consumers must use MachineNativeDisplayEnabled(); "
            f"raw-gate readers: {offenders}",
        )


if __name__ == "__main__":
    unittest.main()
