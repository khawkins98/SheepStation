"""Framebuffer evidence for deterministic classic Finder window stimulus.

The NewWorld ATI path can leave ``[APP] title='Desktop'`` unchanged while a
Finder volume window is visibly open.  These helpers therefore classify the
pixels the test is about to act on.  They do not claim that the Finder task ran;
callers must still require a forward/reverse transition around their input.
"""
from __future__ import annotations

from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path
from typing import Iterable

from PIL import Image


@dataclass(frozen=True)
class ClassicWindow:
    title_bounds: tuple[int, int, int, int]
    content_white_fraction: float


@dataclass(frozen=True)
class FinderFrame:
    width: int
    height: int
    pixel_digest: str
    masked_frame_hash: int
    desktop_white_fraction: float
    windows: tuple[ClassicWindow, ...]

    @property
    def has_open_window(self) -> bool:
        return bool(self.windows)


def _is_dark(pixel: tuple[int, int, int]) -> bool:
    return max(pixel) <= 72


def _is_neutral(pixel: tuple[int, int, int]) -> bool:
    return max(pixel) - min(pixel) <= 12 and min(pixel) >= 80


def _is_white(pixel: tuple[int, int, int]) -> bool:
    return min(pixel) >= 235 and max(pixel) - min(pixel) <= 12


def _runs(row: Iterable[tuple[int, int, int]], minimum: int,
          predicate=_is_dark) -> list[tuple[int, int]]:
    found: list[tuple[int, int]] = []
    start = -1
    for x, pixel in enumerate(row):
        if predicate(pixel):
            if start < 0:
                start = x
        elif start >= 0:
            if x - start >= minimum:
                found.append((start, x))
            start = -1
    if start >= 0:
        width = x + 1 - start
        if width >= minimum:
            found.append((start, x + 1))
    return found


def _fraction(image: Image.Image, box: tuple[int, int, int, int], predicate) -> float:
    crop = image.crop(box)
    pixels = list(crop.get_flattened_data())
    return sum(predicate(pixel) for pixel in pixels) / max(1, len(pixels))


def _difference_hash(image: Image.Image) -> int:
    """Return a small structural hash without adding a test-only dependency."""
    gray = image.convert("L").resize((9, 8), Image.Resampling.LANCZOS)
    value = 0
    pixels = list(gray.get_flattened_data())
    for y in range(8):
        for x in range(8):
            value = (value << 1) | (pixels[y * 9 + x] > pixels[y * 9 + x + 1])
    return value


def _find_windows(image: Image.Image) -> tuple[ClassicWindow, ...]:
    width, height = image.size
    minimum = max(180, int(width * 0.38))
    # Finder volume windows normally begin below the menu bar. Restricting the
    # lower edge prevents the segmented Control Strip from impersonating one.
    row_runs: list[tuple[int, int, int]] = []
    for y in range(max(18, int(height * 0.03)), int(height * 0.65)):
        row_runs.extend((y, x0, x1) for x0, x1 in _runs(
            (image.getpixel((x, y)) for x in range(width)), minimum))

    candidates: list[ClassicWindow] = []

    def consider(top_runs: list[tuple[int, int, int]],
                 bottom_runs: list[tuple[int, int, int]],
                 minimum_height: int, maximum_height: int) -> None:
        for top, left, right in top_runs:
            for bottom, lower_left, lower_right in bottom_runs:
                if not minimum_height <= bottom - top <= maximum_height:
                    continue
                if abs(left - lower_left) > 10 or abs(right - lower_right) > 10:
                    continue
                x0, x1 = max(left, lower_left), min(right, lower_right)
                if x1 - x0 < minimum:
                    continue
                neutral = _fraction(image, (x0, top + 1, x1, bottom), _is_neutral)
                if neutral < 0.60:
                    continue
                content_bottom = min(height - 32,
                                     bottom + max(100, int(height * 0.58)))
                white = _fraction(image, (x0, bottom + 1, x1, content_bottom),
                                  _is_white)
                if white < 0.18:
                    continue
                candidate = ClassicWindow((x0, top, x1, bottom + 1), white)
                # Parallel stripes inside a title bar can yield several pairs.
                # Keep the outermost first pair, not multiple observations of one.
                if not any(abs(top - old.title_bounds[1]) < 25 and
                           abs(x0 - old.title_bounds[0]) < 12 and
                           abs(x1 - old.title_bounds[2]) < 12 for old in candidates):
                    candidates.append(candidate)
                break

    consider(row_runs, row_runs, 12, 24)
    if not candidates:
        light_runs: list[tuple[int, int, int]] = []
        for y in range(max(18, int(height * 0.03)), int(height * 0.65)):
            light_runs.extend((y, x0, x1) for x0, x1 in _runs(
                (image.getpixel((x, y)) for x in range(width)), minimum,
                _is_white))
        # Rage128's measured accelerated Finder frame can lose the dark upper
        # title rail while retaining a white rail and the dark status separator
        # 41 px below it. Keep this fallback bounded to that compound header and
        # require the same neutral header plus white body, so isolated stale
        # fragments cannot impersonate an open window.
        consider(light_runs, row_runs, 32, 48)
    return tuple(candidates)


def analyze_finder_image(image: Image.Image) -> FinderFrame:
    """Classify one already-decoded frame.

    Receipt verifiers use this entry point so hashing and classification can
    share one immutable read.  Reopening a pathname here would create a TOCTOU
    gap in which the receipt described one frame and the classifier saw another.
    """
    image = image.convert("RGB")
    width, height = image.size
    masked = image.copy()
    # The clock/front-app label changes independently of drawing progress.
    masked.paste((0, 0, 0), (int(width * 0.84), 0, width, min(20, height)))
    desktop = (0, min(20, height), width, max(min(20, height), height - 32))
    return FinderFrame(
        width=width,
        height=height,
        pixel_digest=sha256(image.tobytes()).hexdigest(),
        masked_frame_hash=_difference_hash(masked),
        desktop_white_fraction=_fraction(image, desktop, _is_white),
        windows=_find_windows(image),
    )


def analyze_finder_frame(path: str | Path) -> FinderFrame:
    with Image.open(path) as image:
        return analyze_finder_image(image)


def discover_desktop_point(path: str | Path) -> tuple[int, int] | None:
    """Find a measured blank wallpaper patch suitable for a converged click.

    This intentionally does not encode the current 640x480 icon layout.  A
    quantized dominant desktop color identifies the wallpaper, then a tile scan
    rejects icons, stale white fragments, and the Control Strip.
    """
    image = Image.open(path).convert("RGB")
    width, height = image.size
    bounds = (16, max(24, int(height * 0.06)), width - 16, height - 40)
    crop = image.crop(bounds)
    histogram: dict[tuple[int, int, int], int] = {}
    for red, green, blue in crop.get_flattened_data():
        key = red // 16, green // 16, blue // 16
        histogram[key] = histogram.get(key, 0) + 1
    if not histogram:
        return None
    dominant = max(histogram, key=histogram.get)
    best: tuple[float, float, int, int] | None = None
    radius = 12
    for y in range(bounds[1] + radius, bounds[3] - radius, 12):
        for x in range(bounds[0] + radius, bounds[2] - radius, 12):
            tile = image.crop((x - radius, y - radius, x + radius, y + radius))
            pixels = list(tile.get_flattened_data())
            fraction = sum((r // 16, g // 16, b // 16) == dominant
                           for r, g, b in pixels) / len(pixels)
            center_distance = abs(x - width / 2) + abs(y - height / 2)
            score = (fraction, -center_distance, x, y)
            if best is None or score > best:
                best = score
    return (best[2], best[3]) if best is not None and best[0] >= 0.55 else None


def frames_converged(first: FinderFrame, second: FinderFrame,
                     *, max_phash_distance: int = 1) -> bool:
    """Accept only two structurally settled frames, not a single lucky capture."""
    return (first.width, first.height) == (second.width, second.height) and (
        first.masked_frame_hash ^ second.masked_frame_hash).bit_count() <= max_phash_distance


def opened_window(before: FinderFrame, after: FinderFrame,
                  *, minimum_transition: int = 4) -> bool:
    """Require a new coherent title bar and a changed framebuffer."""
    return (not before.has_open_window and after.has_open_window and
            (before.masked_frame_hash ^ after.masked_frame_hash).bit_count() >=
            minimum_transition)


def closed_window(before: FinderFrame, after: FinderFrame,
                  *, minimum_transition: int = 4) -> bool:
    """Require removal of the observed title geometry, not an APP-title guess.

    Small stale white/image fragments are deliberately allowed after close: they
    are the R100 defect under investigation. A surviving coherent title frame is
    not allowed, because that cannot discriminate a delivered Command-W from a
    transport miss.
    """
    return (before.has_open_window and not after.has_open_window and
            (before.masked_frame_hash ^ after.masked_frame_hash).bit_count() >=
            minimum_transition and
            after.desktop_white_fraction <= before.desktop_white_fraction - 0.08)
