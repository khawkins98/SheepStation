#!/usr/bin/env python3
"""Offline Hosted OpenGL contracts: journal consistency vs reference pixel agreement.

Pure-stdlib test (no SDL3, no emulator binary, no macOS-only tools). Keeps
journal lifecycle consistency strictly separate from independent pixel reference
agreement so a cleanly formatted log can never mask a pixel defect, and clean
pixels can never mask a broken/reordered guest probe lifecycle.
"""
from __future__ import annotations

import re
import unittest

GRID_TEXTURES = 300
GRID_CELLS = 256
GRID_DRAWS = 1100
CHANNEL_TOLERANCE = 2

_OPEN_TOKENS = (
    "getmemfragment=0",
    "findsymbol=0",
    "guest-query=2048",
    "triangle-metadata=pass agl=1.1 gpu=1 memory=33554432 depth=16 stencil=0 strings=1 lights=8",
)
_CLOSE_TOKENS = ("triangle=pass", "closeconnection=0", "app-exit")
_LIFECYCLE_KEYS = {
    tok.partition("=")[0]
    for line in ("app-entry", "entry-word", *_OPEN_TOKENS, *_CLOSE_TOKENS)
    for tok in line.split()
}


def validate_journal_consistency(journal: str, *, mode: str) -> None:
    """Validate ordered guest probe lifecycle and record syntax ONLY.

    Does NOT validate rendered framebuffer pixels against an independent oracle.
    """
    if mode not in ("grid", "window_pair"):
        raise ValueError(f"unsupported mode: {mode}")
    lines = journal.splitlines()
    first = 2 + len(_OPEN_TOKENS)
    last = len(lines) - len(_CLOSE_TOKENS)
    if (
        last < first
        or lines[0] != "app-entry"
        or not re.fullmatch(r"entry-word=[0-9a-f]{8}", lines[1])
        or tuple(lines[2:first]) != _OPEN_TOKENS
        or tuple(lines[last:]) != _CLOSE_TOKENS
        or "fail" in journal.lower()
    ):
        raise RuntimeError("incomplete or failed Hosted OpenGL lifecycle journal")
    body = lines[first:last]
    if any(tok.partition("=")[0] in _LIFECYCLE_KEYS for line in body for tok in line.split()):
        raise RuntimeError("duplicate or conflicting Hosted OpenGL lifecycle token")
    if mode == "grid":
        expected = [f"grid frame={f} draws={GRID_DRAWS} cells={GRID_CELLS} bad=0 error=0" for f in range(2)]
        if body != expected:
            raise RuntimeError(f"invalid grid journal records: {body}")
    else:
        expected = [
            "pair frame=0 port=0 rgb=ffff,0000,0000",
            "pair frame=0 port=1 rgb=0000,ffff,0000",
            "pair frame=1 port=0 rgb=0000,0000,ffff",
            "pair frame=1 port=1 rgb=ffff,ffff,0000",
        ]
        if body != expected:
            raise RuntimeError(f"invalid window-pair journal records: {body}")


def expected_grid_cell_rgb(frame: int, cell: int) -> tuple[int, int, int]:
    """Independent closed-form reference RGB for the 256-cell texture-grid probe."""
    last = cell + GRID_CELLS * ((GRID_DRAWS - 1 - cell) // GRID_CELLS)
    tex_id = (last + 53 * frame) % GRID_TEXTURES
    return (
        16 + 32 * ((tex_id >> 0) & 7),
        16 + 32 * ((tex_id >> 3) & 7),
        16 + 32 * ((tex_id >> 6) & 7),
    )


def verify_grid_reference_agreement(
    frames: dict[int, list[tuple[int, int, int]]],
    *,
    tolerance: int = CHANNEL_TOLERANCE,
) -> None:
    """Compare rendered RGB frames directly against the independent closed-form oracle."""
    if set(frames.keys()) != {0, 1}:
        raise AssertionError(f"expected frames {{0, 1}}, got {sorted(frames.keys())}")
    for frame in (0, 1):
        cells = frames[frame]
        if len(cells) != GRID_CELLS:
            raise AssertionError(f"frame {frame}: expected {GRID_CELLS} cells, got {len(cells)}")
        for cell, actual in enumerate(cells):
            exp = expected_grid_cell_rgb(frame, cell)
            for ch, (got_c, exp_c) in enumerate(zip(actual, exp)):
                if abs(got_c - exp_c) > tolerance:
                    raise AssertionError(
                        f"frame {frame} cell {cell} channel {ch}: got {got_c}, expected {exp_c} (+/-{tolerance})"
                    )


def verify_pair_reference_agreement(
    samples: dict[tuple[int, int], tuple[int, int, int]],
) -> None:
    """Compare rendered pixels from both windows against independent frame/port markers."""
    expected = {
        (0, 0): (0xFF, 0x00, 0x00),
        (0, 1): (0x00, 0xFF, 0x00),
        (1, 0): (0x00, 0x00, 0xFF),
        (1, 1): (0xFF, 0xFF, 0x00),
    }
    if set(samples.keys()) != set(expected.keys()):
        raise AssertionError(f"missing pair samples: {sorted(samples.keys())}")
    for key, exp in expected.items():
        if samples[key] != exp:
            raise AssertionError(f"pair {key}: got {samples[key]}, expected {exp}")


def _make_journal(body_lines: tuple[str, ...]) -> str:
    return "\n".join(("app-entry", "entry-word=5058fcf8", *_OPEN_TOKENS, *body_lines, *_CLOSE_TOKENS))


def _make_clean_grid_frames() -> dict[int, list[tuple[int, int, int]]]:
    return {
        frame: [expected_grid_cell_rgb(frame, cell) for cell in range(GRID_CELLS)]
        for frame in (0, 1)
    }


def _make_clean_pair_samples() -> dict[tuple[int, int], tuple[int, int, int]]:
    return {
        (0, 0): (0xFF, 0x00, 0x00),
        (0, 1): (0x00, 0xFF, 0x00),
        (1, 0): (0x00, 0x00, 0xFF),
        (1, 1): (0xFF, 0xFF, 0x00),
    }


class HostOpenGLContractsTests(unittest.TestCase):
    GRID_BODY = (
        "grid frame=0 draws=1100 cells=256 bad=0 error=0",
        "grid frame=1 draws=1100 cells=256 bad=0 error=0",
    )
    PAIR_BODY = (
        "pair frame=0 port=0 rgb=ffff,0000,0000",
        "pair frame=0 port=1 rgb=0000,ffff,0000",
        "pair frame=1 port=0 rgb=0000,0000,ffff",
        "pair frame=1 port=1 rgb=ffff,ffff,0000",
    )

    def test_journal_consistency_alone_does_not_catch_pixel_mismatch(self) -> None:
        # Clean journal passes consistency even when actual framebuffer pixels are corrupted.
        clean_grid_journal = _make_journal(self.GRID_BODY)
        validate_journal_consistency(clean_grid_journal, mode="grid")

        bad_frames = _make_clean_grid_frames()
        r, g, b = bad_frames[1][70]
        bad_frames[1][70] = (r, g, b + (CHANNEL_TOLERANCE + 1))  # single-cell single-channel drift
        # Journal consistency still passes on the same run's log:
        validate_journal_consistency(clean_grid_journal, mode="grid")
        # Independent reference agreement catches the single-cell defect:
        with self.assertRaises(AssertionError):
            verify_grid_reference_agreement(bad_frames)

        # Swapped R/B channels on frame 0 cell 0:
        swapped = _make_clean_grid_frames()
        r0, g0, b0 = swapped[0][0]
        swapped[0][0] = (b0, g0, r0)
        validate_journal_consistency(clean_grid_journal, mode="grid")
        with self.assertRaises(AssertionError):
            verify_grid_reference_agreement(swapped)

    def test_pair_cross_window_bleed_caught_by_reference_oracle_even_with_valid_journal(self) -> None:
        clean_pair_journal = _make_journal(self.PAIR_BODY)
        validate_journal_consistency(clean_pair_journal, mode="window_pair")

        bleed = _make_clean_pair_samples()
        bleed[(1, 0)] = bleed[(1, 1)]  # window 1's swap overwrote window 0
        validate_journal_consistency(clean_pair_journal, mode="window_pair")
        with self.assertRaises(AssertionError):
            verify_pair_reference_agreement(bleed)

    def test_reference_tolerance_boundary_is_enforced(self) -> None:
        frames = _make_clean_grid_frames()
        r, g, b = frames[0][13]
        frames[0][13] = (r + CHANNEL_TOLERANCE, g - CHANNEL_TOLERANCE, b)
        verify_grid_reference_agreement(frames)

        frames[0][13] = (r + CHANNEL_TOLERANCE + 1, g, b)
        with self.assertRaises(AssertionError):
            verify_grid_reference_agreement(frames)

    def test_clean_pixels_do_not_mask_corrupted_journal_lifecycle(self) -> None:
        clean_frames = _make_clean_grid_frames()
        verify_grid_reference_agreement(clean_frames)
        for bad_body in (
            self.GRID_BODY[:-1],
            self.GRID_BODY[::-1],
            self.GRID_BODY + self.GRID_BODY,
            (*self.GRID_BODY, "lights=4"),
        ):
            with self.subTest(bad_body=bad_body), self.assertRaises(RuntimeError):
                validate_journal_consistency(_make_journal(bad_body), mode="grid")

        clean_pair = _make_clean_pair_samples()
        verify_pair_reference_agreement(clean_pair)
        for bad_body in (
            self.PAIR_BODY[:-1],
            self.PAIR_BODY[::-1],
            (*self.PAIR_BODY, "closeconnection=-50"),
        ):
            with self.subTest(bad_body=bad_body), self.assertRaises(RuntimeError):
                validate_journal_consistency(_make_journal(bad_body), mode="window_pair")


if __name__ == "__main__":
    unittest.main()
