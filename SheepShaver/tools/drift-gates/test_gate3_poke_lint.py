#!/usr/bin/env python3
"""Active polarity must survive historical annotations without hiding real drift."""
import contextlib
import io
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location("poke_lint", Path(__file__).with_name("gate3_poke_lint.py"))
lint = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lint)


class LedgerDefaultsTest(unittest.TestCase):
    def parse(self, rows):
        with tempfile.NamedTemporaryFile(mode="w", suffix=".md") as fixture:
            fixture.write(rows)
            fixture.flush()
            return lint.ledger_defaults(fixture.name)

    def test_retired_forge_cannot_override_active_gate(self):
        rows = "| 1 | DBAT | `NS_M18_MMCB_MAP` (default-ON) | F | faithful | Active |\n"
        rows += "| 1b | cache | was `NS_M18_MMCB_MAP` | P - RETIRED | removed | opt-in branch removed |\n"
        self.assertEqual(self.parse(rows)["NS_M18_MMCB_MAP"], "ON")

    def test_status_retirement_is_historical(self):
        rows = "| 1 | cache | `NS_M18_MMCB_MAP` | P | removed | RETIRED (opt-in) |\n"
        self.assertNotIn("NS_M18_MMCB_MAP", self.parse(rows))

    def test_active_wrong_default_is_not_suppressed(self):
        rows = "| 1 | DBAT | `NS_M18_MMCB_MAP` (default-OFF) | F | faithful | Active |\n"
        self.assertEqual(self.parse(rows)["NS_M18_MMCB_MAP"], "OFF")
        self.assertEqual(lint.code_default("NS_M18_MMCB_MAP")[0], "ON")

    def test_status_of_another_gate_does_not_annotate_primary(self):
        rows = "| 18 | seed | `NS_M18_HEAVY_68K` | P | seed | Active - opt-out `NS_M18_NO_GDEVICE_SEED` |\n"
        self.assertEqual(self.parse(rows)["NS_M18_HEAVY_68K"], "AMBIGUOUS")

    def test_active_row_with_retired_subselector_is_still_checked(self):
        rows = "| 47 | record | `NS_M18_HEAVY_68K` (default-ON) | F | real | KEEP; bulk selector RETIRED |\n"
        self.assertEqual(self.parse(rows)["NS_M18_HEAVY_68K"], "ON")

    def test_delegated_getenv_is_not_a_bare_opt_in(self):
        self.assertIsNone(lint._classify_window(
            'CurrentMachineProfile(), getenv("NS_M18_HEAVY_68K"), '
            'getenv("NS_M18_LIGHT_68K"));'))
        self.assertEqual(lint._classify_window('if (getenv("NS_M18_TEST")) {'), "OFF")

    def run_ledger(self, rows, all_rows=False):
        output = io.StringIO()
        with tempfile.NamedTemporaryFile(mode="w", suffix=".md") as fixture:
            fixture.write(rows)
            fixture.flush()
            with mock.patch.object(lint, "LEDGER", fixture.name), \
                    mock.patch("sys.argv", ["gate3_poke_lint.py"] + (["--all"] if all_rows else [])), \
                    contextlib.redirect_stdout(output):
                try:
                    lint.main()
                    code = 0
                except SystemExit as stopped:
                    code = stopped.code
            return code, output.getvalue(), fixture.name

    def test_real_contradiction_identifies_all_active_contributors(self):
        rows = "# Fixture ledger\n\n"
        rows += "| 2 | gate | `NS_M18_MMCB_MAP` (default-OFF) | F | faithful | Active |\n"
        rows += "\n| 9a | gate | `NS_M18_MMCB_MAP` | F | faithful | Active opt-in |\n"
        rows += "| 1b | history | `NS_M18_MMCB_MAP` | P - RETIRED | old | opt-in branch removed |\n"
        rows += "| 18 | seed | `NS_M18_HEAVY_68K` | P | seed | opt-out `NS_M18_NO_GDEVICE_SEED` |\n"
        code, text, path = self.run_ledger(rows)
        self.assertEqual(code, 1)
        self.assertIn("1 MISMATCH", text)
        self.assertIn(f"row=2 {path}:3 polarity=OFF", text)
        self.assertIn("gate_annotation='`NS_M18_MMCB_MAP` (default-OFF)'", text)
        self.assertIn(f"row=9a {path}:5 polarity=OFF", text)
        self.assertIn("status_annotation='Active opt-in'", text)
        self.assertIn("code defaults ON but ledger says OFF", text)
        self.assertNotIn("row=1b", text)
        self.assertNotIn("row=18", text)
        self.assertNotIn("NS_M18_NO_GDEVICE_SEED", text)

    def test_other_gate_status_is_not_a_contributing_annotation(self):
        rows = "| 7 | gate | `NS_M18_MMCB_MAP` (default-OFF) | F | faithful | opt-out `NS_M18_NO_GDEVICE_SEED` |\n"
        code, text, path = self.run_ledger(rows)
        self.assertEqual(code, 1)
        self.assertIn(f"row=7 {path}:1 polarity=OFF", text)
        self.assertIn("status_annotation=''", text)
        self.assertNotIn("NS_M18_NO_GDEVICE_SEED", text)

    def test_long_code_location_survives_contradiction_output(self):
        with tempfile.TemporaryDirectory() as root:
            directory = Path(root) / ('external-worktree-' + 'x' * 110)
            directory.mkdir()
            source = directory / 'gate-default.cpp'
            for accessor in ('bool enabled = MachineFrontierGate("NS_M18_MMCB_MAP");',
                             'const char *env = getenv("NS_M18_MMCB_MAP");\nreturn !env || *env != \'0\';'):
                with self.subTest(accessor=accessor):
                    source.write_text('// boundary fixture\n// actual line3 below\n' + accessor + '\n')
                    with mock.patch.object(lint, "SS_SRC", str(directory)):
                        rows = "| 2 | gate | `NS_M18_MMCB_MAP` (default-OFF) | F | faithful | Active |\n"
                        code, text, _ = self.run_ledger(rows)
                    self.assertEqual(code, 1)
                    self.assertIn(f"({source}:3)", text)

    def test_ambiguous_aggregate_reports_both_votes_without_contradiction(self):
        rows = "| 2 | gate | `NS_M18_MMCB_MAP` (default-OFF) | F | faithful | Active |\n"
        rows += "| 9a | gate | `NS_M18_MMCB_MAP` (default-ON) | F | faithful | Active |\n"
        code, text, path = self.run_ledger(rows, all_rows=True)
        self.assertEqual(code, 0)
        self.assertIn("AMBIGUOUS", text)
        self.assertIn(f"row=2 {path}:1 polarity=OFF", text)
        self.assertIn(f"row=9a {path}:2 polarity=ON", text)
        self.assertIn("0 MISMATCH", text)
        self.assertNotIn("but ledger says", text)


class PokeLintTimeoutTests(unittest.TestCase):
    def test_code_default_timeout_returns_unknown(self):
        import subprocess
        with mock.patch.object(
            lint.subprocess,
            "run",
            side_effect=subprocess.TimeoutExpired(["grep"], 60),
        ) as run_mock:
            polarity, evidence = lint.code_default("NS_FAKE_GATE")
        self.assertEqual((polarity, evidence), ("UNKNOWN", ""))
        self.assertEqual(run_mock.call_args.kwargs.get("timeout"), 60)


if __name__ == "__main__":
    unittest.main()
