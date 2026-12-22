"""Run the source contract as an attributable unittest case."""

from pathlib import Path
import runpy
import unittest


class SourceContractTest(unittest.TestCase):
    def test_source_contract(self):
        runpy.run_path(str(Path(__file__).resolve().parents[1] / "diagnostics" / "rage128_pixel_ledger_contract.py"))


if __name__ == "__main__":
    unittest.main()
