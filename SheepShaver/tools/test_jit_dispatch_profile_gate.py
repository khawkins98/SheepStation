#!/usr/bin/env python3
"""Unit cases for the native dispatch-profile result classifier."""

import unittest
from pathlib import Path

import jit_dispatch_profile_gate as gate


PASS = """[JIT-CHAIN-SELFTEST] PASS
[JIT-DISPATCH-PROFILE] full-dispatch-block-entries=10 generated-block-entries=14 chained-block-entries=4
"""


class DispatchProfileGateCase(unittest.TestCase):
    def test_live_chain_accounting_passes(self):
        self.assertEqual(gate.parse_armed(PASS), gate.Counts(10, 14, 4))
        gate.verify_control("[JIT-CHAIN-SELFTEST] PASS\n")

    def test_zero_controls_and_nonconservation_fail(self):
        bad_lines = (
            PASS.replace("full-dispatch-block-entries=10", "full-dispatch-block-entries=0"),
            PASS.replace("chained-block-entries=4", "chained-block-entries=0"),
            PASS.replace("generated-block-entries=14", "generated-block-entries=15"),
        )
        for text in bad_lines:
            with self.subTest(text=text), self.assertRaises(ValueError):
                gate.parse_armed(text)

    def test_missing_duplicate_or_default_on_output_fails(self):
        with self.assertRaises(ValueError):
            gate.parse_armed(PASS.replace("[JIT-CHAIN-SELFTEST] PASS\n", ""))
        with self.assertRaises(ValueError):
            gate.parse_armed(PASS + PASS)
        with self.assertRaises(ValueError):
            gate.parse_armed(PASS + "[JIT-DISPATCH-PROFILE] malformed\n")
        with self.assertRaises(ValueError):
            gate.verify_control(PASS)

    def test_make_target_owns_profile_and_phase_environment(self):
        makefile = (Path(__file__).resolve().parents[1] / "Makefile").read_text()
        start = makefile.index("test-jit-dispatch-profile-native: build-ss")
        end = makefile.index("\ntest-jit:", start)
        recipe = makefile[start:end]
        self.assertIn("NS_JIT_PROFILE=0", recipe)
        self.assertIn("NS_JIT_PROFILE=1", recipe)
        for variable in (
            "NS_JIT_PROFILE_PC",
            "NS_JIT_PROFILE_DISASM",
            "NS_JIT_PHASE_AUTO",
            "NS_JIT_PHASE_AUTO_OUT",
            "NS_JIT_PHASE_LEDGER",
            "NS_JIT_PHASE_PC",
            "NS_JIT_PHASE_SPAN",
        ):
            self.assertIn(f"-u {variable}", recipe)


if __name__ == "__main__":
    unittest.main()
