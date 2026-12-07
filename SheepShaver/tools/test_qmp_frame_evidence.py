#!/usr/bin/env python3
"""Adversarial offline tests for verifier-owned QMP frame reads."""
from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path
import os
import sys
import tempfile
import unittest

from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "e2e"))

from sse2e.qmp_frame_evidence import (  # noqa: E402
    FrameEvidenceError, verify_qmp_frame_set,
)
from sse2e.qemu_ui import normalized_frame_sha256  # noqa: E402


@dataclass
class ClaimedReceipt:
    path: Path
    nonce: str
    seq: int
    epoch: int
    step: str
    raw_sha256: str
    normalized_sha256: str
    claimed_vm_state: str = "on"       # driver claim: deliberately ignored


def _panel(path: Path, *, selected: int = 1) -> None:
    image = Image.new("RGB", (640, 480), (100, 100, 160))
    draw = ImageDraw.Draw(image)
    draw.line((40, 40, 500, 40), fill=0)
    draw.rectangle((40, 41, 500, 56), fill=(190, 190, 190))
    draw.line((40, 57, 500, 57), fill=0)
    draw.rectangle((44, 58, 496, 350), fill=(240, 240, 240))
    for index, cy in enumerate((100, 134)):
        draw.ellipse((70, cy - 6, 82, cy + 6), outline=0, width=2)
        if index == selected:
            draw.ellipse((73, cy - 3, 79, cy + 3), fill=0)
    image.save(path)


def _receipt(path: Path, seq: int, step: str = "memory") -> ClaimedReceipt:
    return ClaimedReceipt(path, "nonce", seq, 0, step,
                          sha256(path.read_bytes()).hexdigest(),
                          normalized_frame_sha256(path))


class QmpFrameEvidenceTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def test_state_is_derived_from_same_bytes_not_driver_claim(self):
        frame = self.root / "one.ppm"
        _panel(frame, selected=1)
        receipt = _receipt(frame, 1)
        receipt.claimed_vm_state = "on"
        verified = verify_qmp_frame_set(self.root, [receipt], [(0, "memory")])
        self.assertEqual(verified[0].vm_state, "off")

    def test_path_escape_and_symlink_are_rejected(self):
        outside = Path(self.temp.name).parent / "outside-qmp-frame.ppm"
        _panel(outside)
        try:
            with self.assertRaisesRegex(FrameEvidenceError, "escapes"):
                verify_qmp_frame_set(self.root, [_receipt(outside, 1)], [(0, "memory")])
            link = self.root / "link.ppm"
            link.symlink_to(outside)
            with self.assertRaisesRegex(FrameEvidenceError, "without following links"):
                verify_qmp_frame_set(self.root, [_receipt(outside, 1).__class__(
                    link, "nonce", 1, 0, "memory", sha256(outside.read_bytes()).hexdigest(),
                    normalized_frame_sha256(outside))], [(0, "memory")])
        finally:
            outside.unlink(missing_ok=True)

    def test_post_receipt_mutation_and_forged_hash_are_rejected(self):
        frame = self.root / "one.ppm"
        _panel(frame, selected=1)
        receipt = _receipt(frame, 1)
        _panel(frame, selected=0)
        with self.assertRaisesRegex(FrameEvidenceError, "raw hash differs"):
            verify_qmp_frame_set(self.root, [receipt], [(0, "memory")])
        receipt = _receipt(frame, 1)
        receipt.normalized_sha256 = "0" * 64
        with self.assertRaisesRegex(FrameEvidenceError, "normalized hash differs"):
            verify_qmp_frame_set(self.root, [receipt], [(0, "memory")])

    def test_extra_and_unconsumed_frames_are_rejected(self):
        first, extra = self.root / "one.ppm", self.root / "extra.ppm"
        _panel(first)
        _panel(extra)
        with self.assertRaisesRegex(FrameEvidenceError, "not fully consumed"):
            verify_qmp_frame_set(self.root, [_receipt(first, 1)], [(0, "memory")])
        extra.unlink()
        with self.assertRaisesRegex(FrameEvidenceError, "receipt count"):
            verify_qmp_frame_set(self.root, [_receipt(first, 1), _receipt(first, 2)],
                                 [(0, "memory")])

    def test_duplicate_receipt_and_wrong_order_are_rejected(self):
        first = self.root / "one.ppm"
        _panel(first)
        with self.assertRaisesRegex(FrameEvidenceError, "same QMP frame"):
            verify_qmp_frame_set(self.root, [_receipt(first, 1, "a"),
                                             _receipt(first, 2, "b")],
                                 [(0, "a"), (0, "b")])
        with self.assertRaisesRegex(FrameEvidenceError, "receipt order"):
            verify_qmp_frame_set(self.root, [_receipt(first, 1, "a")], [(0, "b")])


if __name__ == "__main__":
    unittest.main()
