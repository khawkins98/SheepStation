"""Position-sensitive qualification for the canonical NewWorld Finder scene."""
from __future__ import annotations

from dataclasses import asdict, dataclass
from pathlib import Path
import hashlib
import json
import re

from PIL import Image, ImageChops, ImageFilter, ImageStat

SDL2_DIRTY_RE = re.compile(r"\[VNC\] SDL2 dirty producer rects=(?P<count>\d+) first=(?P<x>-?\d+),(?P<y>-?\d+),(?P<w>\d+),(?P<h>\d+)")
FIXTURE_DIR = Path(__file__).resolve().parents[1] / "testdata" / "finder-presentation"
FIXTURE_MANIFEST = FIXTURE_DIR / "manifest.json"
# Guest time and focus change this menu corner. No body pixels are masked:
# doing so would hide the window occlusions this fixed-scene oracle owns.
VOLATILE_REGION = (480, 0, 640, 20)
SIGNATURE_SIZE = (40, 30)
EDGE_SIGNATURE_SIZE = (80, 60)
MAX_CANONICAL_CELL_ERROR = 4.0
MAX_CANONICAL_PEAK_CELL_ERROR = 15.0
MAX_CANONICAL_EDGE_ERROR = 10.0
MAX_CANONICAL_DETAIL_ERROR = 2.0


@dataclass(frozen=True)
class FinderPresentation:
    path: str
    width: int
    height: int
    mode: str
    format: str
    canonical_cell_error: float
    canonical_max_cell_error: float
    canonical_peak_cell_error: float
    canonical_edge_error: float
    canonical_max_edge_error: float
    canonical_detail_error: float
    canonical_max_detail_error: float
    ok: bool
    failures: tuple[str, ...]

    def to_dict(self) -> dict[str, object]:
        return asdict(self)


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(128 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def verify_finder_fixture_bundle() -> dict[str, object]:
    """Fail closed if review samples are missing or detached from their receipt."""
    manifest = json.loads(FIXTURE_MANIFEST.read_text())
    for name, expected in manifest["files"].items():
        actual = _sha256(FIXTURE_DIR / name)
        if actual != expected:
            raise ValueError(f"Finder fixture hash mismatch for {name}: {actual} != {expected}")
    return manifest


def _signature(image: Image.Image, reference: Image.Image) -> Image.Image:
    candidate = image.convert("RGB")
    candidate.paste(reference.crop(VOLATILE_REGION), VOLATILE_REGION[:2])
    return candidate.resize(SIGNATURE_SIZE, Image.Resampling.BOX)


def _cell_errors(image: Image.Image, reference: Image.Image) -> tuple[float, float]:
    difference = ImageChops.difference(_signature(image, reference), _signature(reference, reference))
    cell_errors = [sum(pixel) / 3.0 for pixel in difference.get_flattened_data()]
    return sum(cell_errors) / len(cell_errors), max(cell_errors)


def _edge_signature(image: Image.Image, reference: Image.Image) -> Image.Image:
    """Retain native-pixel structure before reducing it to reviewable cells."""
    candidate = image.convert("L")
    candidate.paste(reference.convert("L").crop(VOLATILE_REGION), VOLATILE_REGION[:2])
    horizontal = ImageChops.difference(candidate, ImageChops.offset(candidate, 1, 0))
    vertical = ImageChops.difference(candidate, ImageChops.offset(candidate, 0, 1))
    # The coarse RGB signature owns geometry between 16px cells. This native
    # gradient is computed first so mean-preserving corruption inside a cell
    # cannot erase text/icon edges before the 8px evidence grid is formed.
    return ImageChops.lighter(horizontal, vertical).resize(
        EDGE_SIGNATURE_SIZE, Image.Resampling.BOX)


def _edge_error(image: Image.Image, reference: Image.Image) -> float:
    difference = ImageChops.difference(
        _edge_signature(image, reference), _edge_signature(reference, reference))
    values = list(difference.get_flattened_data())
    return sum(values) / len(values)


def _signed_gradient_planes(image: Image.Image, reference: Image.Image) -> tuple[Image.Image, ...]:
    """Return position- and orientation-sensitive local-detail evidence."""
    candidate = image.convert("L")
    candidate.paste(reference.convert("L").crop(VOLATILE_REGION), VOLATILE_REGION[:2])
    candidate = candidate.filter(ImageFilter.GaussianBlur(1))
    expected = reference.convert("L").filter(ImageFilter.GaussianBlur(1))
    planes = []
    for offset in ((2, 0), (0, 2)):
        shifted_candidate = ImageChops.offset(candidate, *offset)
        shifted_expected = ImageChops.offset(expected, *offset)
        # Preserve both gradient polarities separately. An unsigned magnitude
        # would let an 8px rotation keep the same aggregate edge energy and
        # falsely qualify a desktop whose text and icons are mirrored fragments.
        planes.extend((
            ImageChops.subtract(candidate, shifted_candidate),
            ImageChops.subtract(shifted_candidate, candidate),
            ImageChops.subtract(expected, shifted_expected),
            ImageChops.subtract(shifted_expected, expected),
        ))
    return tuple(planes)


def _detail_error(image: Image.Image, reference: Image.Image) -> float:
    planes = _signed_gradient_planes(image, reference)
    errors = []
    for index in (0, 1, 4, 5):
        errors.extend(ImageChops.difference(planes[index], planes[index + 2]).get_flattened_data())
    return sum(errors) / len(errors)


def parse_sdl2_dirty_producer(text: str) -> dict[str, int] | None:
    match = SDL2_DIRTY_RE.search(text)
    if match is None:
        return None
    values = {name: int(value) for name, value in match.groupdict().items()}
    if values["count"] <= 0 or values["w"] <= 0 or values["h"] <= 0:
        return None
    return values


def assess_finder_presentation(path: str | Path) -> FinderPresentation:
    """Compare one frame with the fixed 640x480 ``newworld-e2e`` scene.

    The 16-pixel cell signature preserves canonical geometry, while an 8-pixel
    signature of native-resolution gradients preserves local text/icon detail.
    The edge-error ceiling is above a clean capture from an independent
    exact-tip lifecycle (0.0) and the retained +/-7 aliasing control (8.402), but below the exact
    within-cell mean-preserving corruption (14.193). Its 4.0 mean
    channel-error bound is above the measured +/-7 checker (0.735) and all
    retained clean frames (0.0), but below the reviewed shear (13.704),
    within-region tile permutations (>=15.223), smallest black occlusion
    (29.416), and retained rejected frame (36.340). This is deliberately not
    an arbitrary-Finder oracle. A native-position comparison of signed,
    lightly blurred directional gradients additionally distinguishes the
    independent benign captures (0.0) and +/-7 checker (0.208) from reviewed
    4px-block (5.217) and 8px-rotation (5.205) corruptions. Blurring rejects
    those geometry changes without treating one-pixel capture noise as layout.
    """
    verify_finder_fixture_bundle()
    with Image.open(path) as source:
        width, height = source.size
        mode = source.mode
        image_format = source.format or ""
        image = source.convert("RGB")
    with Image.open(FIXTURE_DIR / "canonical-finder.png") as source:
        reference = source.convert("RGB")

    failures: list[str] = []
    if (width, height) != (640, 480):
        failures.append(f"dimensions={width}x{height}, expected 640x480")
    if mode != "RGB" or image_format != "PNG":
        failures.append(f"pixel artifact={image_format or 'unknown'}/{mode}, expected PNG/RGB8")
    cell_error, peak_cell_error = _cell_errors(image, reference)
    edge_error = _edge_error(image, reference)
    detail_error = _detail_error(image, reference)
    if cell_error > MAX_CANONICAL_CELL_ERROR:
        failures.append(f"canonical cell error={cell_error:.3f}, expected <=4.000")
    if peak_cell_error > MAX_CANONICAL_PEAK_CELL_ERROR:
        failures.append(f"canonical peak cell error={peak_cell_error:.3f}, expected <=15.000")
    if edge_error > MAX_CANONICAL_EDGE_ERROR:
        failures.append(f"canonical edge error={edge_error:.3f}, expected <=10.000")
    if detail_error > MAX_CANONICAL_DETAIL_ERROR:
        failures.append(f"canonical detail error={detail_error:.3f}, expected <=2.000")
    return FinderPresentation(
        path=str(path), width=width, height=height, mode=mode, format=image_format,
        canonical_cell_error=round(cell_error, 3),
        canonical_max_cell_error=MAX_CANONICAL_CELL_ERROR,
        canonical_peak_cell_error=round(peak_cell_error, 3),
        canonical_edge_error=round(edge_error, 3),
        canonical_max_edge_error=MAX_CANONICAL_EDGE_ERROR,
        canonical_detail_error=round(detail_error, 3),
        canonical_max_detail_error=MAX_CANONICAL_DETAIL_ERROR,
        ok=not failures, failures=tuple(failures))
