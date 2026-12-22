#!/usr/bin/env python3
"""Focused folding tests for legacy and trajectory QEMU memwatch receipts."""

import importlib.util
import pathlib
import tempfile
import unittest


TOOLS = pathlib.Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "ss_tracedb_capture_qemu", TOOLS / "qemu_oracle/ss-tracedb-capture-qemu.py")
CAP = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CAP)


class MemwatchFoldTests(unittest.TestCase):
    def parse(self, text):
        with tempfile.TemporaryDirectory() as td:
            log = pathlib.Path(td) / "qemu.log"
            log.write_text(text)
            return CAP.parse_memwatch([str(log)])

    def test_trajectory_uses_new_value_and_sequence_order(self):
        rows = self.parse(
            "[MEMWATCH-TRAJ] seq=23 st addr=0x00000210 old=0x00000008 "
            "new=0x00008023 pc=0x680662c8 sz=2\n"
            "[MEMWATCH-TRAJ] seq=14 st addr=0x00000210 old=0xffffffff "
            "new=0x00000008 pc=0x680662c8 sz=2\n")
        self.assertEqual([(0x680662c8, 0x210, 0x8, 2),
                          (0x680662c8, 0x210, 0x8023, 2)], rows)

    def test_trajectory_loads_are_not_store_events(self):
        rows = self.parse(
            "[MEMWATCH] #1 st pc=0x680662c8 addr=0x00000210 val=0x00000008 sz=2\n"
            "[MEMWATCH-TRAJ] seq=1 ld addr=0x00000210 old=? "
            "new=0x00000008 pc=0x680662c8 sz=2\n")
        self.assertEqual([], rows)

    def test_trajectory_is_authoritative_in_dual_format_log(self):
        rows = self.parse(
            "[MEMWATCH] #23 st pc=0x680662c8 addr=0x00000210 val=0x00008023 sz=2\n"
            "[MEMWATCH-TRAJ] seq=23 st addr=0x00000210 old=0x00000008 "
            "new=0x00008023 pc=0x680662c8 sz=2\n")
        self.assertEqual([(0x680662c8, 0x210, 0x8023, 2)], rows)

    def test_duplicate_trajectory_sequence_is_counted_once(self):
        line = ("[MEMWATCH-TRAJ] seq=23 st addr=0x00000210 old=0x00000008 "
                "new=0x00008023 pc=0x680662c8 sz=2\n")
        self.assertEqual(1, len(self.parse(line + line)))

    def test_legacy_only_capture_remains_supported(self):
        rows = self.parse(
            "[MEMWATCH] #1 st pc=0xfff02560 addr=0x00000210 val=0x00000000 sz=4\n")
        self.assertEqual([(0xfff02560, 0x210, 0, 4)], rows)


if __name__ == "__main__":
    unittest.main()
