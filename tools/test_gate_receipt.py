#!/usr/bin/env python3
"""Focused timeout tests for tools/gate_receipt.py (#3635)."""
import importlib.util
from pathlib import Path
import subprocess
import unittest
from unittest import mock


def _load_gate_receipt():
    path = Path(__file__).with_name("gate_receipt.py")
    spec = importlib.util.spec_from_file_location("gate_receipt", path)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


class GateReceiptTimeoutTests(unittest.TestCase):
    def test_git_timeout_returns_unmeasured(self):
        mod = _load_gate_receipt()
        with mock.patch.object(
            mod.subprocess,
            "check_output",
            side_effect=subprocess.TimeoutExpired(["git", "rev-parse", "HEAD"], 60),
        ) as co_mock:
            result = mod.git(".", ["rev-parse", "HEAD"])
        self.assertEqual(result["status"], "UNMEASURED")
        self.assertIn("timed out", result["error"])
        self.assertEqual(co_mock.call_args.kwargs.get("timeout"), 60)

    def test_git_bytes_timeout_returns_unmeasured(self):
        mod = _load_gate_receipt()
        with mock.patch.object(
            mod.subprocess,
            "check_output",
            side_effect=subprocess.TimeoutExpired(["git", "diff"], 60),
        ) as co_mock:
            result = mod.git_bytes(".", ["diff"])
        self.assertEqual(result["status"], "UNMEASURED")
        self.assertIn("timed out", result["error"])
        self.assertEqual(co_mock.call_args.kwargs.get("timeout"), 60)


if __name__ == "__main__":
    unittest.main()
