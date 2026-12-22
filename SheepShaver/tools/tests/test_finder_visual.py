#!/usr/bin/env python3
"""Focused controls for screenshot-gated Finder open/close stimulus."""
from pathlib import Path
import sys
import tempfile
import unittest

from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "e2e"))
from sse2e.finder_visual import (  # noqa: E402
    analyze_finder_frame,
    closed_window,
    discover_desktop_point,
    frames_converged,
    opened_window,
)


def _frame(path: Path, *, window: bool, fragments: bool = False) -> None:
    image = Image.new("RGB", (640, 480), (101, 101, 158))
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, 639, 18), fill=(238, 238, 238))
    if window:
        draw.line((4, 25, 468, 25), fill=(0, 0, 0), width=1)
        draw.rectangle((4, 26, 468, 41), fill=(190, 190, 190))
        draw.line((4, 42, 468, 42), fill=(0, 0, 0), width=1)
        draw.rectangle((8, 43, 464, 350), fill=(255, 255, 255))
    if fragments:
        draw.rectangle((260, 55, 292, 84), fill=(255, 255, 255))
        draw.rectangle((268, 135, 292, 174), fill=(255, 255, 255))
    image.save(path)


class FinderVisualTest(unittest.TestCase):
    def test_measured_rage128_compound_header_is_an_open_window(self):
        fixture = Path(__file__).resolve().parents[1] / "fixtures" / \
            "rage128-alias-harness-open.png"
        frame = analyze_finder_frame(fixture)
        self.assertEqual((frame.width, frame.height), (640, 480))
        self.assertTrue(frame.has_open_window)
        self.assertEqual(frame.windows[0].title_bounds, (9, 25, 581, 67))

    def test_open_and_close_require_bidirectional_visual_transition(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            closed, opened, stale = root / "closed.png", root / "open.png", root / "stale.png"
            _frame(closed, window=False)
            _frame(opened, window=True)
            _frame(stale, window=False, fragments=True)
            c = analyze_finder_frame(closed)
            o = analyze_finder_frame(opened)
            s = analyze_finder_frame(stale)
            self.assertFalse(c.has_open_window)
            self.assertTrue(o.has_open_window)
            self.assertFalse(s.has_open_window)
            self.assertTrue(opened_window(c, o))
            self.assertTrue(closed_window(o, s))

    def test_stale_full_window_cannot_forge_close(self):
        with tempfile.TemporaryDirectory() as tmp:
            first, second = Path(tmp) / "a.png", Path(tmp) / "b.png"
            _frame(first, window=True)
            _frame(second, window=True, fragments=True)
            a, b = analyze_finder_frame(first), analyze_finder_frame(second)
            self.assertFalse(closed_window(a, b))

    def test_convergence_needs_matching_dimensions_and_structure(self):
        with tempfile.TemporaryDirectory() as tmp:
            first, second = Path(tmp) / "a.png", Path(tmp) / "b.png"
            _frame(first, window=False)
            _frame(second, window=False)
            self.assertTrue(frames_converged(
                analyze_finder_frame(first), analyze_finder_frame(second)))

    def test_desktop_target_is_discovered_from_wallpaper_not_fragments(self):
        with tempfile.TemporaryDirectory() as tmp:
            frame = Path(tmp) / "desktop.png"
            _frame(frame, window=False, fragments=True)
            point = discover_desktop_point(frame)
            self.assertIsNotNone(point)
            self.assertEqual(Image.open(frame).convert("RGB").getpixel(point),
                             (101, 101, 158))


if __name__ == "__main__":
    unittest.main()
