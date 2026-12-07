#!/usr/bin/env python3
"""Offline contracts for two-frame convergence and visual input liveness."""
from dataclasses import replace
from hashlib import sha256
import json
from pathlib import Path
import sys
import tempfile
import unittest

from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "e2e"))

from sse2e.qemu_ui import Screendump, normalized_frame_sha256  # noqa: E402
from sse2e.visual_evidence import (  # noqa: E402
    VisualEvidenceError, assess_memory_panel_navigation,
    planned_input_from_manifest, verify_converged_pair,
    verify_input_transition,
)


def _draw(path: Path, *, window: bool, tick: int = 0) -> None:
    image = Image.new("RGB", (640, 480), (101, 101, 158))
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, 639, 18), fill=(238, 238, 238))
    if window:
        draw.line((4, 25, 468, 25), fill=0)
        draw.rectangle((4, 26, 468, 41), fill=(190, 190, 190))
        draw.line((4, 42, 468, 42), fill=0)
        draw.rectangle((8, 43, 464, 350), fill=(255, 255, 255))
    if tick:
        draw.point((630, 8), fill=(tick, tick, tick))
    image.save(path)


def _receipt(path: Path, seq: int, *, step: str) -> Screendump:
    return Screendump(
        path=path, nonce="campaign", seq=seq,
        raw_sha256=sha256(path.read_bytes()).hexdigest(),
        normalized_sha256=normalized_frame_sha256(path), pid=17,
        start_token="start", epoch=0, step=step,
        qmp_command_id=f"cmd-{seq}")


class VisualEvidenceTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def _pair(self, base: int, *, window: bool, step: str):
        a, b = self.root / f"{base}.png", self.root / f"{base+1}.png"
        _draw(a, window=window)
        _draw(b, window=window, tick=1)  # masked clock-area variation
        return verify_converged_pair(_receipt(a, base, step=step),
                                     _receipt(b, base + 1, step=step))

    def test_two_adjacent_hash_bound_frames_converge(self):
        pair = self._pair(1, window=False, step="before")
        self.assertEqual((pair.first_seq, pair.second_seq), (1, 2))

    def test_changed_artifact_and_nonadjacent_receipt_fail_closed(self):
        a, b = self.root / "a.png", self.root / "b.png"
        _draw(a, window=False)
        _draw(b, window=False)
        ra, rb = _receipt(a, 1, step="same"), _receipt(b, 2, step="same")
        _draw(a, window=True)
        with self.assertRaisesRegex(VisualEvidenceError, "hash changed"):
            verify_converged_pair(ra, rb)
        with self.assertRaisesRegex(VisualEvidenceError, "not adjacent"):
            verify_converged_pair(_receipt(b, 2, step="same"),
                                  replace(_receipt(b, 3, step="same"), seq=4))

    def test_preregistered_action_joins_open_transition_but_not_delivery(self):
        before = self._pair(1, window=False, step="before")
        after = self._pair(3, window=True, step="after")
        payload = {"visual_input_plan": {"actions": [{
            "action_id": "open-panels", "transport": "vnc",
            "semantic_target": "measured Finder child",
            "expected_transition": "open-window"}]}}
        blob = json.dumps(payload, sort_keys=True).encode()
        action = planned_input_from_manifest(blob, sha256(blob).hexdigest(),
                                             "open-panels")
        evidence = verify_input_transition(action, before, after)
        self.assertEqual(evidence.transition, "open-window")
        self.assertFalse(evidence.proves_guest_input_delivery)

    def test_posthoc_or_duplicate_action_cannot_self_authorize(self):
        payload = {"visual_input_plan": {"actions": [{
            "action_id": "x", "transport": "vnc", "semantic_target": "x",
            "expected_transition": "open-window"}] * 2}}
        blob = json.dumps(payload).encode()
        with self.assertRaisesRegex(VisualEvidenceError, "preregistered"):
            planned_input_from_manifest(blob, "0" * 64, "x")
        with self.assertRaisesRegex(VisualEvidenceError, "occurs 2"):
            planned_input_from_manifest(blob, sha256(blob).hexdigest(), "x")

    def test_memory_navigation_is_no_go_without_all_semantic_stages(self):
        result = assess_memory_panel_navigation(
            held_apple_menu=False, control_panels_window=True,
            memory_item_identity=False)
        self.assertEqual(result.status, "NO-GO")
        self.assertEqual(len(result.missing), 2)
        self.assertEqual(assess_memory_panel_navigation(
            held_apple_menu=True, control_panels_window=True,
            memory_item_identity=True).status, "GO")


if __name__ == "__main__":
    unittest.main()
