"""Read a classic radio-button pair out of the CURRENT frame.

The Memory control panel's Virtual Memory setting is the campaign's whole
subject, so its state has to come from the frame the campaign is about to act
on -- not from a remembered coordinate, an earlier capture, or a dialog-item
dump.  Under QEMU there is no ``NS_UI_DUMP_DIR`` to consult, so pixels are the
only honest source.

This module deliberately reports ``None`` rather than guessing.  A frame where
both glyphs look filled, neither does, or the pair cannot be located is
**ambiguous**, and the caller must treat that as INCONCLUSIVE.  Inferring "it
was probably Off" from an unreadable frame is exactly the synthesis the campaign
forbids.

It complements ``finder_visual`` (settled desktops and window transitions) and
does not duplicate it.
"""
from __future__ import annotations

import re
from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path

from PIL import Image

from .qemu_ui import QmpError, decode_frame, read_frame_blob


# A classic radio glyph is a small dark ring on a light panel; the selected one
# carries a dark centre dot. These bounds are generous on purpose -- they bracket
# the glyph across the 640x480 and 800x600 modes the rig uses, and the detector
# below still requires ring-and-interior structure rather than trusting a size.
_MIN_DIAMETER = 7
_MAX_DIAMETER = 20


@dataclass(frozen=True)
class RadioGlyph:
    """One located radio button and how strongly its centre is filled."""

    x: int
    y: int
    diameter: int
    center_dark_fraction: float

    @property
    def selected(self) -> bool:
        return self.center_dark_fraction >= 0.55

    @property
    def empty(self) -> bool:
        return self.center_dark_fraction <= 0.15


@dataclass(frozen=True)
class RadioReading:
    """What one frame supports about a radio group, and how strongly.

    ``authoritative`` is false whenever the read may not carry an acceptance
    claim: no authenticated region was supplied, or the region did not contain
    exactly one candidate pair.
    """

    glyphs: tuple[RadioGlyph, ...]
    selected_index: int | None
    reason: str
    authoritative: bool

    @property
    def unambiguous(self) -> bool:
        return self.selected_index is not None


def _is_ink(pixel: tuple[int, int, int]) -> bool:
    return max(pixel) <= 110


def _center_dark_fraction(image: Image.Image, x: int, y: int, diameter: int) -> float:
    """Fraction of ink in the glyph's interior, excluding its ring."""
    radius = max(1, diameter // 4)
    box = (x - radius, y - radius, x + radius + 1, y + radius + 1)
    crop = image.crop(box).convert("RGB")
    pixels = list(crop.get_flattened_data())
    if not pixels:
        return 0.0
    return sum(_is_ink(p) for p in pixels) / len(pixels)


def _open_rgb(path: str | Path) -> Image.Image:
    """Decode a frame from disk. Only for diagnostic, non-authoritative reads."""
    with Image.open(path) as handle:
        return handle.convert("RGB")


def _components(pixels, width: int, height: int, limit: int):
    """Label connected ink components (4-neighbour), bounded in size."""
    seen = bytearray(width * height)
    for sy in range(height):
        for sx in range(width):
            if seen[sy * width + sx] or not _is_ink(pixels[sx, sy]):
                continue
            stack = [(sx, sy)]
            seen[sy * width + sx] = 1
            min_x = max_x = sx
            min_y = max_y = sy
            count = 0
            overflow = False
            while stack:
                x, y = stack.pop()
                count += 1
                if count > limit:
                    overflow = True
                    # Keep draining so the component is not revisited, but stop
                    # tracking it: it is far too large to be a radio glyph.
                min_x, max_x = min(min_x, x), max(max_x, x)
                min_y, max_y = min(min_y, y), max(max_y, y)
                for nx, ny in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)):
                    if 0 <= nx < width and 0 <= ny < height:
                        idx = ny * width + nx
                        if not seen[idx] and _is_ink(pixels[nx, ny]):
                            seen[idx] = 1
                            stack.append((nx, ny))
            if not overflow:
                yield (min_x, min_y, max_x, max_y, count)


def find_radio_glyphs(path,
                      region: tuple[int, int, int, int] | None = None
                      ) -> tuple[RadioGlyph, ...]:
    """Locate radio glyphs as ring-shaped ink components, ordered top-down.

    A radio button is a RING, so it is found by shape rather than by a
    horizontal run: a roughly square component of glyph size whose ink covers
    only a minority of its bounding box. That rejects both the label text beside
    it (too wide) and the selected button's inner dot (too solid), without
    encoding any screen mode's coordinates.
    """
    image = path if isinstance(path, Image.Image) else _open_rgb(path)
    if region is not None:
        image = image.crop(region)
        offset_x, offset_y = region[0], region[1]
    else:
        offset_x = offset_y = 0
    width, height = image.size
    pixels = image.load()

    found: list[RadioGlyph] = []
    for min_x, min_y, max_x, max_y, count in _components(
            pixels, width, height, limit=_MAX_DIAMETER * _MAX_DIAMETER):
        span_x = max_x - min_x + 1
        span_y = max_y - min_y + 1
        if not (_MIN_DIAMETER <= span_x <= _MAX_DIAMETER):
            continue
        if not (_MIN_DIAMETER <= span_y <= _MAX_DIAMETER):
            continue
        if abs(span_x - span_y) > 3:            # a ring is round, not a bar
            continue
        if count / float(span_x * span_y) > 0.55:   # solid: the inner dot, not a ring
            continue
        cx = (min_x + max_x) // 2
        cy = (min_y + max_y) // 2
        found.append(RadioGlyph(
            x=cx + offset_x, y=cy + offset_y, diameter=max(span_x, span_y),
            center_dark_fraction=_center_dark_fraction(image, cx, cy,
                                                       max(span_x, span_y)),
        ))
    found.sort(key=lambda g: (g.y, g.x))
    return tuple(found)


def read_radio_pair(path,
                    region: tuple[int, int, int, int] | None = None
                    ) -> RadioReading:
    """Read a radio group from the current frame, failing closed on ambiguity.

    ``region`` authenticates WHICH group is being read. Without it the frame is
    searched whole, which cannot distinguish the Virtual Memory pair from any
    other radio group on screen, so the reading is marked non-authoritative and
    is for diagnosis only.

    More than two candidates is never resolved by taking the first two: on a
    real control panel that would silently read a different setting. It is
    reported as undecidable.
    """
    glyphs = find_radio_glyphs(path, region)
    authoritative = region is not None and len(glyphs) == 2

    if not glyphs:
        return RadioReading(glyphs, None, "no radio glyph located", False)
    if len(glyphs) == 1:
        return RadioReading(glyphs, None, "only one radio glyph located", False)
    if len(glyphs) > 2:
        return RadioReading(
            glyphs, None,
            f"{len(glyphs)} radio glyphs located; a pair is not identifiable "
            "without a narrower authenticated region", False)

    first, second = glyphs
    if first.selected and second.selected:
        return RadioReading(glyphs, None,
                            "both glyphs read as filled; frame is not decidable",
                            False)
    if first.empty and second.empty:
        return RadioReading(glyphs, None,
                            "neither glyph reads as filled; frame is not decidable",
                            False)
    if first.selected and second.empty:
        return RadioReading(glyphs, 0, "first glyph filled, second empty",
                            authoritative)
    if second.selected and first.empty:
        return RadioReading(glyphs, 1, "second glyph filled, first empty",
                            authoritative)
    return RadioReading(glyphs, None,
                        "glyph fill is between the selected and empty thresholds",
                        False)


def virtual_memory_state(path: str | Path,
                         region: tuple[int, int, int, int] | None = None
                         ) -> str | None:
    """Diagnostic read: ``"on"``, ``"off"`` or ``None`` (undecidable).

    The Memory control panel lists Virtual Memory's On above its Off, so the
    first located glyph is On. This helper does NOT establish an acceptance
    claim -- use :func:`authoritative_vm_state`, which requires an authenticated
    region and binds the answer to the frame receipt it came from.
    """
    reading = read_radio_pair(path, region)
    if not reading.unambiguous:
        return None
    return "on" if reading.selected_index == 0 else "off"


_CANONICAL_SHA256 = re.compile(r"\A[0-9a-f]{64}\Z")


def _require_receipt(screendump) -> tuple[str, str]:
    """Demand a genuine hash-bearing capture receipt.

    An acceptance read is only as good as the receipt it verifies against, so a
    receipt-shaped object that simply omits its hashes must not be allowed to
    skip verification. Both hashes are required, in canonical lowercase 64-hex,
    alongside the fields that identify which capture this is.
    """
    for field_name in ("path", "nonce", "seq"):
        if getattr(screendump, field_name, None) is None:
            raise QmpError(f"capture receipt is missing {field_name}")
    hashes = []
    for field_name in ("raw_sha256", "normalized_sha256"):
        value = getattr(screendump, field_name, None)
        if value is None:
            raise QmpError(
                f"capture receipt is missing {field_name}; an authoritative read "
                "may not skip integrity verification")
        if not isinstance(value, str) or not _CANONICAL_SHA256.match(value):
            raise QmpError(
                f"capture receipt {field_name} is not a canonical lowercase "
                f"64-hex sha256: {value!r}")
        hashes.append(value)
    return hashes[0], hashes[1]


@dataclass(frozen=True)
class VmStateEvidence:
    """A VM On/Off read bound to the exact frame bytes that support it."""

    state: str
    frame_nonce: str
    frame_seq: int
    frame_normalized_sha256: str
    region: tuple[int, int, int, int]
    reason: str

    def as_record(self) -> dict:
        return {"state": self.state, "frame_nonce": self.frame_nonce,
                "frame_seq": self.frame_seq,
                "frame_normalized_sha256": self.frame_normalized_sha256,
                "region": list(self.region), "reason": self.reason}


def authoritative_vm_state(screendump, region: tuple[int, int, int, int]
                           ) -> VmStateEvidence | None:
    """Read Virtual Memory state as ACCEPTANCE evidence, or return ``None``.

    Requires an authenticated Memory-panel ``region`` and exactly one valid pair
    inside it.

    The receipt must be a genuine hash-bearing capture receipt: both hashes
    present and canonical, plus the fields identifying the capture. A
    receipt-shaped object that omits its hashes is refused rather than allowed
    to skip verification.

    Before classifying anything, the file's hashes are RECOMPUTED from the exact
    bytes about to be read and compared against the capture receipt. A frame
    replaced, truncated or rewritten between capture and read would otherwise let
    an acceptance claim be made about pixels the campaign never captured; that is
    a `QmpError` (INCONCLUSIVE), never a quiet re-read. The hashes bound into the
    evidence are the recomputed ones, so the record describes what was actually
    classified.
    """
    if region is None:
        raise ValueError("an authoritative read requires an authenticated region")

    expected_raw, expected_normalized = _require_receipt(screendump)

    path = Path(screendump.path)
    if not path.is_file():
        raise QmpError(f"captured frame is missing at read time: {path}")

    # ONE read, ONE decode. The hashes below and the classification further down
    # both derive from this single immutable buffer, so a path swapped between
    # hashing and classification cannot make the evidence describe one frame
    # while the state came from another.
    try:
        blob = read_frame_blob(path)
        raw_now = sha256(blob).hexdigest()
        image = decode_frame(blob)
        normalized_now = sha256(image.tobytes()).hexdigest()
    except QmpError:
        raise
    except Exception as exc:
        raise QmpError(f"captured frame is unreadable at read time: {path} ({exc})") from exc

    if raw_now != expected_raw:
        raise QmpError(
            f"captured frame changed after capture: raw sha256 {raw_now} != "
            f"receipt {expected_raw} ({path})")
    if normalized_now != expected_normalized:
        raise QmpError(
            f"captured frame changed after capture: normalized sha256 "
            f"{normalized_now} != receipt {expected_normalized} ({path})")

    reading = read_radio_pair(image, region)     # same buffer, never reopened
    if not (reading.authoritative and reading.unambiguous):
        return None
    return VmStateEvidence(
        state="on" if reading.selected_index == 0 else "off",
        frame_nonce=screendump.nonce,
        frame_seq=screendump.seq,
        frame_normalized_sha256=normalized_now,
        region=region,
        reason=reading.reason,
    )


# -- same-frame region authentication --------------------------------------

@dataclass(frozen=True)
class RegionAuthentication:
    """A Memory-panel region located from landmarks in the CURRENT frame."""

    region: tuple[int, int, int, int] | None
    window_title_bounds: tuple[int, int, int, int] | None
    reason: str

    @property
    def authenticated(self) -> bool:
        return self.region is not None


def authenticate_memory_region(image) -> RegionAuthentication:
    """Locate the Memory panel by landmarks visible in this very frame.

    A hard-coded rectangle would silently read whatever happened to sit at those
    coordinates once the layout moved, so the region is derived instead: classic
    window chrome is located in this frame (reusing ``finder_visual``'s detector
    on the same decoded image), and the body below each title bar is searched for
    a radio pair.

    Exactly one window body must contain exactly one pair. Zero is not locatable
    and more than one is not attributable, and both are reported as unauthenticated
    so the caller can resolve them as INCONCLUSIVE rather than pick one.
    """
    from .finder_visual import _find_windows

    width, height = image.size
    windows = _find_windows(image)
    if not windows:
        return RegionAuthentication(None, None, "no classic window located in this frame")

    # A body must stop where the next window begins. Running it to the bottom of
    # the frame would let one window's "body" swallow the panels below it, so a
    # frame with two panels would look like a single unambiguous one.
    ordered = sorted(windows, key=lambda w: w.title_bounds[1])
    matches: list[tuple[tuple[int, int, int, int], tuple[int, int, int, int]]] = []
    for index, window in enumerate(ordered):
        x0, _top, x1, title_bottom = window.title_bounds
        floor = height
        for later in ordered[index + 1:]:
            if later.title_bounds[1] > title_bottom:
                floor = min(floor, later.title_bounds[1])
        body = (max(0, x0), min(height, title_bottom), min(width, x1), floor)
        if body[2] - body[0] < 8 or body[3] - body[1] < 8:
            continue
        if len(find_radio_glyphs(image, body)) == 2:
            matches.append((body, window.title_bounds))

    if not matches:
        return RegionAuthentication(
            None, None,
            f"{len(windows)} window(s) located, none containing exactly one radio pair")
    if len(matches) > 1:
        return RegionAuthentication(
            None, None,
            f"{len(matches)} windows each contain a radio pair; the Memory panel "
            "is not attributable from this frame")
    region, title_bounds = matches[0]
    return RegionAuthentication(region, title_bounds,
                                "one window body containing exactly one radio pair")


def same_frame_vm_state(screendump) -> VmStateEvidence | None:
    """Read Virtual Memory state with the region authenticated from THIS frame.

    One blob serves the integrity check, the region authentication and the
    classification, so the region, the hashes and the state all describe the same
    bytes. Returns ``None`` when the frame does not decide the question -- an
    unlocatable or ambiguous panel, or an undecidable pair -- which the caller
    maps to INCONCLUSIVE. A hash mismatch is a ``QmpError``, not a ``None``.
    """
    expected_raw, expected_normalized = _require_receipt(screendump)

    path = Path(screendump.path)
    if not path.is_file():
        raise QmpError(f"captured frame is missing at read time: {path}")
    try:
        blob = read_frame_blob(path)
        raw_now = sha256(blob).hexdigest()
        image = decode_frame(blob)
        normalized_now = sha256(image.tobytes()).hexdigest()
    except QmpError:
        raise
    except Exception as exc:
        raise QmpError(f"captured frame is unreadable at read time: {path} ({exc})") from exc

    if raw_now != expected_raw:
        raise QmpError(
            f"captured frame changed after capture: raw sha256 {raw_now} != "
            f"receipt {expected_raw} ({path})")
    if normalized_now != expected_normalized:
        raise QmpError(
            f"captured frame changed after capture: normalized sha256 "
            f"{normalized_now} != receipt {expected_normalized} ({path})")

    authentication = authenticate_memory_region(image)
    if not authentication.authenticated:
        return None
    reading = read_radio_pair(image, authentication.region)
    if not (reading.authoritative and reading.unambiguous):
        return None
    return VmStateEvidence(
        state="on" if reading.selected_index == 0 else "off",
        frame_nonce=screendump.nonce,
        frame_seq=screendump.seq,
        frame_normalized_sha256=normalized_now,
        region=authentication.region,
        reason=f"{authentication.reason}; {reading.reason}",
    )
