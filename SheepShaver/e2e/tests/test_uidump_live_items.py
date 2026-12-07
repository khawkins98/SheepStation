"""Offline tests for run_uidump_live_items.py's pure helpers (no emulator, no boot).

#1046: the live gate's main loop must turn an expected guest/dialog failure (a timed-out wait, a
missing item) into a bounded, recorded FAIL -- not an uncaught crash that skips the FAIL branch
and its cleanup. `failure_result()` is the pure mapping that branch relies on; testing it directly
proves the contract without needing a real boot to exercise every failure path.
"""
from pathlib import Path

from PIL import Image

from run_uidump_live_items import (
    EXPECTED_FAILURE_TYPES,
    GateFailure,
    dark_ring_fraction,
    failure_result,
    nonbackground_fraction,
    source_identity,
)
from sse2e.uidump import Rect


def test_gate_failure_maps_to_bounded_fail():
    result = failure_result(GateFailure("no actionable default button"))
    assert result == {"verdict": "FAIL", "error": "GateFailure: no actionable default button"}


def test_timeout_error_maps_to_bounded_fail():
    """A `uidump.wait_for_window`/`.snapshot` TimeoutError must degrade the same way as our own
    GateFailure -- this is the exact bug the #1046 live runner hit (timeout escaped uncaught)."""
    result = failure_result(TimeoutError("no window matching title=None within 240.0s"))
    assert result["verdict"] == "FAIL"
    assert result["error"].startswith("TimeoutError: ")
    assert "240.0s" in result["error"]


def test_assertion_error_maps_to_bounded_fail():
    """A `uidump.find_item`/`.click_item` AssertionError (e.g. a hidden/non-actionable item) must
    also degrade to a recorded FAIL rather than propagate."""
    result = failure_result(AssertionError("item 'OK' is not actionable (owner-mismatch)"))
    assert result["verdict"] == "FAIL"
    assert result["error"] == "AssertionError: item 'OK' is not actionable (owner-mismatch)"


def test_expected_failure_types_covers_all_three():
    assert set(EXPECTED_FAILURE_TYPES) == {GateFailure, TimeoutError, AssertionError}
    for exc_type in EXPECTED_FAILURE_TYPES:
        assert isinstance(exc_type("x"), EXPECTED_FAILURE_TYPES)


def test_source_identity_reports_size_and_mtime(tmp_path):
    f = tmp_path / "disk.dsk"
    f.write_bytes(b"x" * 128)
    identity = source_identity(f)
    assert identity is not None
    assert identity["path"] == str(f)
    assert identity["size"] == 128
    assert isinstance(identity["mtime"], float)


def test_source_identity_none_for_missing_file(tmp_path):
    assert source_identity(tmp_path / "does-not-exist.dsk") is None


def _solid_png(path: Path, size: tuple[int, int], color) -> None:
    Image.new("RGB", size, color).save(path)


def test_nonbackground_fraction_all_background(tmp_path):
    png = tmp_path / "blank.png"
    _solid_png(png, (40, 40), (255, 255, 255))
    rect = Rect(5, 5, 35, 35)
    assert nonbackground_fraction(png, rect) == 0.0


def test_nonbackground_fraction_detects_content(tmp_path):
    png = tmp_path / "button.png"
    img = Image.new("RGB", (40, 40), (255, 255, 255))
    # Paint the whole probed rect a color far from the white corners.
    for y in range(10, 30):
        for x in range(10, 30):
            img.putpixel((x, y), (0, 0, 0))
    img.save(png)
    rect = Rect(10, 10, 30, 30)
    assert nonbackground_fraction(png, rect) == 1.0


def test_dark_ring_fraction_detects_ring(tmp_path):
    png = tmp_path / "ring.png"
    img = Image.new("RGB", (40, 40), (255, 255, 255))
    rect = Rect(15, 15, 25, 25)
    # Paint a dark band just outside the rect (within the default 4px margin).
    for y in range(11, 29):
        for x in range(11, 29):
            if not (rect.left <= x < rect.right and rect.top <= y < rect.bottom):
                img.putpixel((x, y), (0, 0, 0))
    img.save(png)
    assert dark_ring_fraction(png, rect) > 0.9


def test_dark_ring_fraction_zero_with_no_ring(tmp_path):
    png = tmp_path / "no-ring.png"
    _solid_png(png, (40, 40), (255, 255, 255))
    rect = Rect(15, 15, 25, 25)
    assert dark_ring_fraction(png, rect) == 0.0
