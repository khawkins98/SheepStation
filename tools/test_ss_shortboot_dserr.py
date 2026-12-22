#!/usr/bin/env python3
"""Offline current-run system-error classification for ss-shortboot."""

import importlib.util
from pathlib import Path
import tempfile
import unittest


TOOL = Path(__file__).resolve().parent.parent / "SheepShaver/tools/diagnostics/ss-shortboot.py"
SPEC = importlib.util.spec_from_file_location("ss_shortboot", TOOL)
shortboot = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(shortboot)


class ShortbootDserrTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.rundir = Path(self.temp.name) / "this-run"
        self.rundir.mkdir()
        self.result = {
            "status": "RECORDED", "run_directory": str(self.rundir),
            "arm": {"label": "this-run"},
            "lease": {"rundir": str(self.rundir), "slot": "0", "wrapper_pid": "123",
                      "emu_pid": "456", "start": "1000",
                      "ata_clone_path": str(self.rundir / "clone")},
            "lease_final": {"rundir": str(self.rundir), "slot": "0",
                            "wrapper_pid": "123", "emu_pid": "456", "start": "1000",
                            "label": "this-run",
                            "ata_clone_path": str(self.rundir / "clone")},
        }

    def log(self, *values):
        lines = []
        for i, (value, status) in enumerate(values):
            lines.extend((f"[UI-AUTH] RECORD phase=1 kind=STATE index={i} ns={i * 10**9} witness=1",
                          "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 "
                          f"length=2 status={status} domain=1 hex={value}"))
        (self.rundir / "boot.log").write_text("\n".join(lines) + "\n")

    def phase(self, dserr):
        progress = {"events": [{"name": "dr68k_first_instruction"}], "errors": []}
        shortboot.finalize_phase_progress(progress, "RECORDED", "0 (timed out)", 120, dserr)
        return progress

    def test_genuine_error_vetoes_deadline(self):
        self.log(("0000", 1), ("ffff", 1), ("0003", 1), ("0000", 1))
        dserr = shortboot.current_run_dserr(self.result)
        self.assertEqual((dserr["status"], dserr["code"]), ("error", "0003"))
        self.assertEqual(self.phase(dserr)["status"], "BOMB")

    def test_initialization_and_failed_reads_are_not_bombs(self):
        self.log(("0000", 1), ("ffff", 1), ("0003", 5))
        dserr = shortboot.current_run_dserr(self.result)
        self.assertEqual(dserr["status"], "clean")
        self.assertEqual(self.phase(dserr)["status"], "CENSORED_AT_DEADLINE")

    def test_timed_out_run_without_exit_block_reads_live_lines(self):
        # #2245: a timed-out short boot is the TERM-drain case: no UI-AUTH exit block,
        # only the AF0-LIVE lines printed while it ran. An error there is a BOMB whose
        # provenance stays visible (dserr.source); no error there stays unmeasured.
        (self.rundir / "boot.log").write_text(
            "[UI-AUTH] ARMED first-eligible-DR-callback\n"
            "[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000\n"
            "[UI-AUTH] AF0-LIVE t_ms=41000 phase=1 from=0000 to=0002\n")
        dserr = shortboot.current_run_dserr(self.result)
        self.assertEqual((dserr["status"], dserr["code"], dserr["source"]), ("error", "0002", "live"))
        self.assertEqual(self.phase(dserr)["status"], "BOMB")
        (self.rundir / "boot.log").write_text(
            "[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000\n")
        dserr = shortboot.current_run_dserr(self.result)
        self.assertEqual((dserr["status"], dserr["source"]), ("unmeasured", "live"))
        self.assertEqual(self.phase(dserr)["status"], "CENSORED_AT_DEADLINE")

    def test_no_readable_sample_is_unmeasured(self):
        self.log(("0003", 5))
        dserr = shortboot.current_run_dserr(self.result)
        self.assertEqual(dserr["status"], "unmeasured")
        self.assertEqual(self.phase(dserr)["status"], "CENSORED_AT_DEADLINE")

    def test_stale_run_identity_cannot_supply_error(self):
        self.log(("0003", 1))
        self.result["lease_final"]["rundir"] = str(Path(self.temp.name) / "other-run")
        self.assertEqual(shortboot.current_run_dserr(self.result)["status"], "unmeasured")

    def test_error_outweighs_later_finder_phase(self):
        self.log(("0003", 1))
        progress = {"events": [{"name": "finder_settled"}], "errors": []}
        shortboot.finalize_phase_progress(progress, "RECORDED", "0 (timed out)", 120,
                                          shortboot.current_run_dserr(self.result))
        self.assertEqual(progress["status"], "BOMB")

    def test_error_surfaces_without_phase_witness_but_not_without_run_identity(self):
        self.log(("0003", 1))
        dserr = shortboot.current_run_dserr(self.result)
        progress = {"events": [], "errors": []}
        shortboot.finalize_phase_progress(progress, "RECORDED", "0 (timed out)", 120,
                                          dserr)
        self.assertEqual(progress["status"], "BOMB")
        shortboot.finalize_phase_progress(progress, "UNMEASURED", "0 (timed out)", 120,
                                          dserr)
        self.assertEqual(progress["status"], "UNMEASURED_RUN_IDENTITY")


if __name__ == "__main__":
    unittest.main()
