#!/usr/bin/env python3
"""Offline tests for QEMU Memory navigation calibration evidence."""
from hashlib import sha256
from pathlib import Path
import sys
import tempfile
import unittest

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "e2e"))

from sse2e.memory_navigation_evidence import (  # noqa: E402
    MINIMUM_QEMU_MEMORY_CALIBRATION, ReviewedRegion, assess_calibration,
    required_frame_count,
)
from sse2e.qemu_ui import Screendump, normalized_frame_sha256  # noqa: E402


class MemoryNavigationEvidenceTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def _receipt(self, role, seq):
        path = self.root / f"{seq}-{role}.png"
        Image.new("RGB", (640, 480), (seq, 100, 150)).save(path)
        return Screendump(
            path, "campaign", seq, sha256(path.read_bytes()).hexdigest(),
            normalized_frame_sha256(path), 7, "start", 0, role, f"cmd-{seq}")

    def _complete(self):
        receipts = []
        seq = 0
        for need in MINIMUM_QEMU_MEMORY_CALIBRATION:
            for _ in range(need.count):
                seq += 1
                receipts.append(self._receipt(need.role, seq))
        regions = []
        for role, label in (("apple-menu-held", "Control Panels"),
                            ("memory-item-selected", "Memory")):
            receipt = next(row for row in receipts if row.step == role)
            regions.append(ReviewedRegion(role, label,
                                          receipt.normalized_sha256,
                                          (10, 20, 210, 44)))
        return receipts, regions

    def test_plan_is_exactly_eight_minimum_frames(self):
        self.assertEqual(required_frame_count(), 8)

    def test_complete_hash_bound_calibration_is_ready(self):
        receipts, regions = self._complete()
        verdict = assess_calibration(receipts, regions)
        self.assertTrue(verdict.ready, verdict)

    def test_missing_held_menu_and_memory_identity_fail_closed(self):
        receipts, _ = self._complete()
        verdict = assess_calibration(receipts, ())
        self.assertFalse(verdict.ready)
        self.assertIn("apple-menu-held:reviewed-region", verdict.missing_roles)
        self.assertIn("memory-item-selected:reviewed-region", verdict.missing_roles)

    def test_region_must_bind_exact_frame_and_fit_inside_it(self):
        receipts, regions = self._complete()
        regions[0] = ReviewedRegion("apple-menu-held", "Control Panels",
                                    "0" * 64, (10, 20, 210, 44))
        self.assertIn("apple-menu-held:unbound-frame",
                      assess_calibration(receipts, regions).missing_roles)
        regions[0] = ReviewedRegion("apple-menu-held", "Control Panels",
                                    next(r for r in receipts if r.step == "apple-menu-held").normalized_sha256,
                                    (-1, 20, 210, 44))
        self.assertIn("apple-menu-held:out-of-bounds",
                      assess_calibration(receipts, regions).missing_roles)

    def test_nonadjacent_convergence_pair_is_rejected(self):
        receipts, regions = self._complete()
        finder = [r for r in receipts if r.step == "finder-settled"]
        for receipt in receipts[1:]:
            object.__setattr__(receipt, "seq", receipt.seq + 1)
        self.assertIn("finder-settled:non-adjacent",
                      assess_calibration(receipts, regions).missing_roles)

    def test_cross_epoch_and_out_of_order_receipts_are_rejected(self):
        receipts, regions = self._complete()
        object.__setattr__(receipts[-1], "epoch", 1)
        with self.assertRaisesRegex(ValueError, "cross process or guest epoch"):
            assess_calibration(receipts, regions)
        receipts, regions = self._complete()
        receipts[0], receipts[2] = receipts[2], receipts[0]
        with self.assertRaisesRegex(ValueError, "sequence is not unique and increasing"):
            assess_calibration(receipts, regions)


if __name__ == "__main__":
    unittest.main()
