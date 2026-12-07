#!/usr/bin/env python3
"""Deterministic fixture contracts for the classic radio-pair reader.

The Memory control panel's Virtual Memory setting is the campaign's subject, so
its state must be read from the frame being acted on. These fixtures are drawn,
not captured, so the tests are deterministic and need no guest.

The load-bearing cases are the *undecidable* ones. A reader that quietly guesses
"probably Off" from an unreadable frame would manufacture the very result the
campaign is trying to measure, so ambiguity must surface as ``None``.
"""

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "e2e"))

from PIL import Image, ImageDraw  # noqa: E402

from hashlib import sha256  # noqa: E402

from sse2e.classic_ui_visual import (  # noqa: E402
    authenticate_memory_region, authoritative_vm_state, find_radio_glyphs,
    read_radio_pair, same_frame_vm_state, virtual_memory_state,
)
from sse2e import classic_ui_visual  # noqa: E402
from sse2e.qemu_ui import (  # noqa: E402
    QmpError, normalized_frame_sha256, read_frame_blob,
)


PANEL = (221, 221, 221)
INK = (0, 0, 0)


def draw_panel(path: Path, *, first_filled: bool, second_filled: bool,
               size: tuple[int, int] = (240, 120)) -> Path:
    """Draw a two-item radio group the way a classic panel presents it."""
    image = Image.new("RGB", size, PANEL)
    draw = ImageDraw.Draw(image)
    for index, filled in enumerate((first_filled, second_filled)):
        cx, cy, r = 40, 36 + index * 34, 6
        draw.ellipse((cx - r, cy - r, cx + r, cy + r), outline=INK, width=2)
        if filled:
            draw.ellipse((cx - 3, cy - 3, cx + 3, cy + 3), fill=INK)
        # A text-like run beside each glyph: the detector must not match it.
        draw.rectangle((cx + 16, cy - 3, cx + 92, cy + 3), fill=INK)
    image.save(path)
    return path


class RadioPairCase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def test_first_selected_reads_on(self):
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)
        reading = read_radio_pair(path)
        self.assertTrue(reading.unambiguous)
        self.assertEqual(reading.selected_index, 0)
        self.assertEqual(virtual_memory_state(path), "on")

    def test_second_selected_reads_off(self):
        path = draw_panel(self.root / "off.png", first_filled=False, second_filled=True)
        reading = read_radio_pair(path)
        self.assertTrue(reading.unambiguous)
        self.assertEqual(reading.selected_index, 1)
        self.assertEqual(virtual_memory_state(path), "off")

    def test_both_filled_is_undecidable_not_a_guess(self):
        path = draw_panel(self.root / "both.png", first_filled=True, second_filled=True)
        reading = read_radio_pair(path)
        self.assertFalse(reading.unambiguous)
        self.assertIn("both", reading.reason)
        self.assertIsNone(virtual_memory_state(path))

    def test_neither_filled_is_undecidable_not_a_guess(self):
        path = draw_panel(self.root / "none.png", first_filled=False, second_filled=False)
        reading = read_radio_pair(path)
        self.assertFalse(reading.unambiguous)
        self.assertIn("neither", reading.reason)
        self.assertIsNone(virtual_memory_state(path))

    def test_frame_without_a_pair_is_undecidable(self):
        blank = Image.new("RGB", (240, 120), PANEL)
        path = self.root / "blank.png"
        blank.save(path)
        reading = read_radio_pair(path)
        self.assertFalse(reading.unambiguous)
        self.assertFalse(reading.authoritative)
        self.assertIn("no radio glyph", reading.reason)
        self.assertIsNone(virtual_memory_state(path))

    def test_text_runs_are_not_mistaken_for_glyphs(self):
        """Only the two rings may be located, not the label bars beside them."""
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)
        glyphs = find_radio_glyphs(path)
        self.assertEqual(len(glyphs), 2)
        self.assertTrue(all(g.diameter <= 20 for g in glyphs))
        # Ordered top-down, so the first glyph is the On row.
        self.assertLess(glyphs[0].y, glyphs[1].y)

    def test_region_restricts_the_search_and_keeps_absolute_coordinates(self):
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)
        full = find_radio_glyphs(path)
        lower = find_radio_glyphs(path, region=(0, 56, 240, 120))
        self.assertEqual(len(lower), 1)
        # Coordinates stay in frame space so a caller can click them directly.
        self.assertEqual(lower[0].y, full[1].y)

    def test_selection_survives_a_larger_panel(self):
        """The reader must not encode one screen mode's geometry."""
        path = draw_panel(self.root / "big.png", first_filled=False,
                          second_filled=True, size=(400, 200))
        self.assertEqual(virtual_memory_state(path), "off")


class AuthorityCase(unittest.TestCase):
    """A read may only carry an acceptance claim when it is pinned down."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def _three_groups(self, path: Path) -> Path:
        """A panel with THREE radio groups, as a real control panel has."""
        image = Image.new("RGB", (240, 220), PANEL)
        draw = ImageDraw.Draw(image)
        for index in range(3):
            cx, cy, r = 40, 30 + index * 60, 6
            draw.ellipse((cx - r, cy - r, cx + r, cy + r), outline=INK, width=2)
            if index == 2:
                draw.ellipse((cx - 3, cy - 3, cx + 3, cy + 3), fill=INK)
        image.save(path)
        return path

    def test_more_than_two_candidates_is_never_resolved_by_taking_the_first_two(self):
        """On a real panel that would silently read a different setting."""
        path = self._three_groups(self.root / "three.png")
        reading = read_radio_pair(path)
        self.assertEqual(len(reading.glyphs), 3)
        self.assertFalse(reading.unambiguous)
        self.assertFalse(reading.authoritative)
        self.assertIn("3 radio glyphs located", reading.reason)
        self.assertIsNone(virtual_memory_state(path))

    def test_region_none_is_diagnostic_only_never_authoritative(self):
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)
        reading = read_radio_pair(path)               # no region
        self.assertTrue(reading.unambiguous)
        self.assertFalse(reading.authoritative)
        self.assertEqual(virtual_memory_state(path), "on")   # diagnostic answer

    def test_authenticated_region_makes_the_read_authoritative(self):
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)
        reading = read_radio_pair(path, region=(0, 0, 240, 120))
        self.assertTrue(reading.authoritative)
        self.assertTrue(reading.unambiguous)

    def test_authoritative_read_binds_the_recomputed_hash_of_what_it_read(self):
        path = draw_panel(self.root / "off.png", first_filled=False, second_filled=True)
        dump = _FakeScreendump(path, nonce="n1", seq=7)
        evidence = authoritative_vm_state(dump, region=(0, 0, 240, 120))
        self.assertIsNotNone(evidence)
        self.assertEqual(evidence.state, "off")
        self.assertEqual(evidence.frame_nonce, "n1")
        self.assertEqual(evidence.frame_seq, 7)
        # Bound hash is recomputed from the bytes classified, and matches the
        # receipt exactly -- not a value the test asserted into existence.
        self.assertEqual(evidence.frame_normalized_sha256,
                         normalized_frame_sha256(path))
        self.assertEqual(evidence.frame_normalized_sha256, dump.normalized_sha256)
        self.assertEqual(evidence.as_record()["region"], [0, 0, 240, 120])

    def test_frame_replaced_after_capture_is_refused(self):
        """Otherwise an acceptance claim could be made about pixels the
        campaign never captured."""
        path = draw_panel(self.root / "off.png", first_filled=False, second_filled=True)
        dump = _FakeScreendump(path)
        draw_panel(path, first_filled=True, second_filled=False)   # swapped Off->On
        with self.assertRaises(QmpError) as ctx:
            authoritative_vm_state(dump, region=(0, 0, 240, 120))
        self.assertIn("changed after capture", str(ctx.exception))

    def test_frame_truncated_after_capture_is_refused(self):
        path = draw_panel(self.root / "off.png", first_filled=False, second_filled=True)
        dump = _FakeScreendump(path)
        path.write_bytes(path.read_bytes()[:64])
        with self.assertRaises(QmpError):
            authoritative_vm_state(dump, region=(0, 0, 240, 120))

    def test_frame_missing_at_read_time_is_refused(self):
        path = draw_panel(self.root / "off.png", first_filled=False, second_filled=True)
        dump = _FakeScreendump(path)
        path.unlink()
        with self.assertRaises(QmpError) as ctx:
            authoritative_vm_state(dump, region=(0, 0, 240, 120))
        self.assertIn("missing at read time", str(ctx.exception))

    def test_raw_hash_mismatch_alone_is_enough_to_refuse(self):
        """A container rewrite that decodes to the same pixels is still a
        different artifact from the one the receipt describes."""
        path = draw_panel(self.root / "off.png", first_filled=False, second_filled=True)
        dump = _FakeScreendump(path)
        object.__setattr__(dump, "raw_sha256", "0" * 64)
        with self.assertRaises(QmpError) as ctx:
            authoritative_vm_state(dump, region=(0, 0, 240, 120))
        self.assertIn("raw sha256", str(ctx.exception))

    def test_authoritative_read_refuses_an_ambiguous_frame(self):
        path = draw_panel(self.root / "both.png", first_filled=True, second_filled=True)
        dump = _FakeScreendump(path)
        self.assertIsNone(authoritative_vm_state(dump, region=(0, 0, 240, 120)))

    def test_receipt_without_hashes_is_refused_not_silently_trusted(self):
        """A receipt-shaped object must not skip integrity verification."""
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)

        class _NoHashes:
            def __init__(self, p):
                self.path, self.nonce, self.seq = p, "n", 1

        with self.assertRaises(QmpError) as ctx:
            authoritative_vm_state(_NoHashes(path), region=(0, 0, 240, 120))
        self.assertIn("missing raw_sha256", str(ctx.exception))

    def test_receipt_missing_only_the_normalized_hash_is_refused(self):
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)
        dump = _FakeScreendump(path)
        object.__delattr__(dump, "normalized_sha256")
        with self.assertRaises(QmpError) as ctx:
            authoritative_vm_state(dump, region=(0, 0, 240, 120))
        self.assertIn("missing normalized_sha256", str(ctx.exception))

    def test_malformed_receipt_hashes_are_refused(self):
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)
        for bad in ("", "notahash", "0" * 63, "0" * 65, "A" * 64, 12345):
            dump = _FakeScreendump(path)
            object.__setattr__(dump, "raw_sha256", bad)
            with self.assertRaises(QmpError) as ctx:
                authoritative_vm_state(dump, region=(0, 0, 240, 120))
            self.assertIn("canonical lowercase", str(ctx.exception))

    def test_receipt_missing_identity_fields_is_refused(self):
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)
        for field_name in ("nonce", "seq"):
            dump = _FakeScreendump(path)
            object.__setattr__(dump, field_name, None)
            with self.assertRaises(QmpError) as ctx:
                authoritative_vm_state(dump, region=(0, 0, 240, 120))
            self.assertIn(f"missing {field_name}", str(ctx.exception))

    def test_a_genuine_screendump_receipt_is_accepted(self):
        """The real Screendump dataclass must satisfy the same requirements."""
        from sse2e.qemu_ui import Screendump

        path = draw_panel(self.root / "off.png", first_filled=False, second_filled=True)
        blob = path.read_bytes()
        receipt = Screendump(
            path=path, nonce="n1", seq=3,
            raw_sha256=sha256(blob).hexdigest(),
            normalized_sha256=normalized_frame_sha256(path),
            pid=1, start_token="tok", epoch=0, step="memory-off",
            qmp_command_id="cmd-1")
        evidence = authoritative_vm_state(receipt, region=(0, 0, 240, 120))
        self.assertIsNotNone(evidence)
        self.assertEqual(evidence.state, "off")

    def test_authoritative_read_requires_a_region(self):
        path = draw_panel(self.root / "on.png", first_filled=True, second_filled=False)
        dump = _FakeScreendump(path)
        with self.assertRaises(ValueError):
            authoritative_vm_state(dump, region=None)


class SingleBufferCase(unittest.TestCase):
    """The hashes and the classification must come from ONE read.

    Reading the path more than once is a time-of-check/time-of-use hole: the
    bytes hashed could differ from the bytes classified, and the evidence would
    then describe a frame nobody verified.
    """

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def test_path_swapped_between_hashing_and_classification_cannot_win(self):
        """The adversarial case. A frame is swapped Off->On the instant after
        its bytes are read; the answer must still describe the bytes that were
        hashed. A re-reading implementation returns 'on' here and fails."""
        path = draw_panel(self.root / "f.png", first_filled=False, second_filled=True)
        dump = _FakeScreendump(path)
        original = path.read_bytes()

        real_read = classic_ui_visual.read_frame_blob
        swapped: list[bool] = []

        def read_then_swap(target):
            blob = real_read(target)
            # Replace the artifact after its bytes are in hand.
            draw_panel(Path(target), first_filled=True, second_filled=False)
            swapped.append(True)
            return blob

        classic_ui_visual.read_frame_blob = read_then_swap
        try:
            evidence = classic_ui_visual.authoritative_vm_state(
                dump, region=(0, 0, 240, 120))
        finally:
            classic_ui_visual.read_frame_blob = real_read

        self.assertTrue(swapped, "the swap must actually have happened")
        self.assertNotEqual(path.read_bytes(), original, "file really was replaced")
        self.assertIsNotNone(evidence)
        # The classified state and the bound hash both describe the ORIGINAL blob.
        self.assertEqual(evidence.state, "off")
        self.assertEqual(evidence.frame_normalized_sha256, dump.normalized_sha256)

    def test_blob_is_immutable_against_later_modification(self):
        path = draw_panel(self.root / "f.png", first_filled=False, second_filled=True)
        blob = read_frame_blob(path)
        draw_panel(path, first_filled=True, second_filled=False)
        self.assertNotEqual(blob, path.read_bytes())
        self.assertEqual(sha256(blob).hexdigest(),
                         sha256(blob).hexdigest())      # stable, in-memory

    def test_frame_changing_during_the_read_is_refused(self):
        """A file swapped underneath the read is refused, not half-read."""
        path = draw_panel(self.root / "f.png", first_filled=False, second_filled=True)
        import os as _os
        real_fstat = _os.fstat
        seen: list[int] = []

        class _Stat:
            def __init__(self, base, bump):
                self.st_dev = base.st_dev
                self.st_ino = base.st_ino + bump
                self.st_size = base.st_size
                self.st_mtime_ns = base.st_mtime_ns

        def fstat(fd):
            base = real_fstat(fd)
            seen.append(fd)
            return _Stat(base, 0 if len(seen) == 1 else 1)

        _os.fstat = fstat
        try:
            with self.assertRaises(QmpError) as ctx:
                read_frame_blob(path)
        finally:
            _os.fstat = real_fstat
        self.assertIn("changed while it was being read", str(ctx.exception))

    def test_receipt_hashes_agree_with_a_single_blob(self):
        """Capture-side consistency: both receipt hashes describe one buffer."""
        path = draw_panel(self.root / "f.png", first_filled=False, second_filled=True)
        blob = read_frame_blob(path)
        self.assertEqual(sha256(blob).hexdigest(),
                         sha256(path.read_bytes()).hexdigest())
        self.assertEqual(normalized_frame_sha256(path),
                         _FakeScreendump(path).normalized_sha256)


def draw_panel_window(path: Path, *, first_filled: bool, second_filled: bool,
                      windows: int = 1, pairs_per_window: int = 1) -> Path:
    """Draw classic window chrome with a radio group inside its body.

    Matches what finder_visual's detector looks for: a dark title rail, a
    neutral title band, a second dark rail, and a white body below.
    """
    image = Image.new("RGB", (400, 300), (110, 110, 160))
    draw = ImageDraw.Draw(image)
    for index in range(windows):
        top = 40 + index * 110
        left, right, bottom = 20, 380, top + 18
        draw.rectangle((left, top, right, top + 1), fill=INK)
        draw.rectangle((left, top + 2, right, bottom - 1), fill=(150, 150, 150))
        draw.rectangle((left, bottom, right, bottom + 1), fill=INK)
        draw.rectangle((left, bottom + 2, right, top + 100), fill=(255, 255, 255))
        for pair in range(pairs_per_window):
            base = bottom + 14 + pair * 40
            for slot, filled in enumerate((first_filled, second_filled)):
                cx, cy, r = 60 + pair * 120, base + slot * 22, 6
                draw.ellipse((cx - r, cy - r, cx + r, cy + r), outline=INK, width=2)
                if filled:
                    draw.ellipse((cx - 3, cy - 3, cx + 3, cy + 3), fill=INK)
    image.save(path)
    return path


class SameFrameRegionCase(unittest.TestCase):
    """The panel region must come from landmarks in the frame being read."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def _image(self, path):
        from PIL import Image as _Image
        with _Image.open(path) as handle:
            return handle.convert("RGB")

    def test_region_is_derived_from_this_frames_window(self):
        path = draw_panel_window(self.root / "w.png", first_filled=False,
                                 second_filled=True)
        auth = authenticate_memory_region(self._image(path))
        self.assertTrue(auth.authenticated, auth.reason)
        self.assertIsNotNone(auth.window_title_bounds)
        # The region is the window body, not a hard-coded rectangle.
        self.assertGreaterEqual(auth.region[1], auth.window_title_bounds[3] - 1)

    def test_same_frame_read_reports_state_with_its_region(self):
        path = draw_panel_window(self.root / "w.png", first_filled=False,
                                 second_filled=True)
        evidence = same_frame_vm_state(_FakeScreendump(path))
        self.assertIsNotNone(evidence)
        self.assertEqual(evidence.state, "off")
        self.assertEqual(evidence.frame_normalized_sha256,
                         normalized_frame_sha256(path))
        self.assertIn("one window body", evidence.reason)

    def test_frame_without_window_chrome_is_not_authenticated(self):
        path = draw_panel(self.root / "bare.png", first_filled=True,
                          second_filled=False)
        auth = authenticate_memory_region(self._image(path))
        self.assertFalse(auth.authenticated)
        self.assertIsNone(same_frame_vm_state(_FakeScreendump(path)))

    def test_two_candidate_windows_are_not_attributable(self):
        """Picking one would silently read whichever panel came first."""
        path = draw_panel_window(self.root / "two.png", first_filled=False,
                                 second_filled=True, windows=2)
        auth = authenticate_memory_region(self._image(path))
        self.assertFalse(auth.authenticated)
        self.assertIn("not attributable", auth.reason)
        self.assertIsNone(same_frame_vm_state(_FakeScreendump(path)))

    def test_same_frame_read_still_refuses_a_tampered_frame(self):
        path = draw_panel_window(self.root / "w.png", first_filled=False,
                                 second_filled=True)
        dump = _FakeScreendump(path)
        draw_panel_window(path, first_filled=True, second_filled=False)
        with self.assertRaises(QmpError) as ctx:
            same_frame_vm_state(dump)
        self.assertIn("changed after capture", str(ctx.exception))

    def test_same_frame_read_requires_a_hash_bearing_receipt(self):
        path = draw_panel_window(self.root / "w.png", first_filled=False,
                                 second_filled=True)

        class _NoHashes:
            def __init__(self, p):
                self.path, self.nonce, self.seq = p, "n", 1

        with self.assertRaises(QmpError):
            same_frame_vm_state(_NoHashes(path))


class _FakeScreendump:
    """Stand-in carrying the receipt fields, hashed from the REAL file bytes.

    A hand-written hash would make the integrity check vacuous, so these are
    always computed from the artifact the test actually wrote.
    """

    def __init__(self, path, *, nonce="n1", seq=1):
        self.path = Path(path)
        self.nonce = nonce
        self.seq = seq
        self.raw_sha256 = sha256(self.path.read_bytes()).hexdigest()
        self.normalized_sha256 = normalized_frame_sha256(self.path)


if __name__ == "__main__":
    unittest.main()
