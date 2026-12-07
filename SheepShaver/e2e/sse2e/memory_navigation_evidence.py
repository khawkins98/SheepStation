"""Fail-closed calibration contract for QEMU's Memory-panel navigation.

QEMU has no Backend-A UIDUMP.  A VNC click can therefore be selected only from
an item visible in a retained calibration frame, while QMP screendumps remain
the authoritative pixels.  This module describes and validates the minimum
capture set; it does not manufacture coordinates from a screen mode or menu
ordering.
"""
from __future__ import annotations

from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path
from typing import Any, Iterable

from .qemu_ui import decode_frame, read_frame_blob


@dataclass(frozen=True)
class CalibrationNeed:
    role: str
    count: int
    semantic_evidence: str
    acquisition: str


@dataclass(frozen=True)
class ReviewedRegion:
    """A named rectangle reviewed in one exact QMP frame."""

    role: str
    label: str
    frame_normalized_sha256: str
    bounds: tuple[int, int, int, int]


@dataclass(frozen=True)
class CalibrationVerdict:
    ready: bool
    reason: str
    missing_roles: tuple[str, ...]


MINIMUM_QEMU_MEMORY_CALIBRATION = (
    CalibrationNeed(
        "finder-settled", 2,
        "two adjacent QMP frames converge on the Finder desktop",
        "capture twice without input after Finder becomes visible"),
    CalibrationNeed(
        "apple-menu-held", 1,
        "held Apple menu visibly contains the unique Control Panels row",
        "hold button on the visually discovered Apple title; QMP screendump; cancel"),
    CalibrationNeed(
        "control-panels-settled", 2,
        "two adjacent QMP frames converge on the newly opened Control Panels window",
        "select only the reviewed row, then capture twice without input"),
    CalibrationNeed(
        "memory-item-selected", 1,
        "Control Panels shows one visibly selected item labelled Memory",
        "type-select 'Memory' without opening it, then QMP screendump"),
    CalibrationNeed(
        "memory-panel-settled", 2,
        "two adjacent QMP frames converge and same-frame landmarks locate one VM radio pair",
        "open the reviewed item, then capture twice without input"),
)


_REGION_LABELS = {
    "apple-menu-held": "Control Panels",
    "memory-item-selected": "Memory",
}


def required_frame_count() -> int:
    return sum(need.count for need in MINIMUM_QEMU_MEMORY_CALIBRATION)


def _authenticate_receipt(receipt: Any) -> tuple[int, int, str]:
    path = Path(receipt.path)
    blob = read_frame_blob(path)
    if sha256(blob).hexdigest() != receipt.raw_sha256:
        raise ValueError(f"raw hash mismatch for {path}")
    image = decode_frame(blob)
    normalized = sha256(image.tobytes()).hexdigest()
    if normalized != receipt.normalized_sha256:
        raise ValueError(f"normalized hash mismatch for {path}")
    return image.width, image.height, normalized


def assess_calibration(receipts: Iterable[Any],
                       reviewed_regions: Iterable[ReviewedRegion]) -> CalibrationVerdict:
    """Validate a prospective calibration set without inferring missing stages.

    Receipts use their ``step`` as the role. Named menu/item regions must be
    bound to the exact normalized frame hash and lie inside that frame. Text is
    externally reviewed because the current image stack has no authenticated
    OCR; this validator ensures that review cannot drift to another capture.
    """
    grouped: dict[str, list[Any]] = {}
    dimensions: dict[str, tuple[int, int]] = {}
    role_hashes: dict[str, set[str]] = {}
    campaign_identity: tuple[Any, ...] | None = None
    seen_sequences: set[int] = set()
    last_sequence = -1
    role_order = {need.role: index
                  for index, need in enumerate(MINIMUM_QEMU_MEMORY_CALIBRATION)}
    last_role = -1
    for receipt in receipts:
        if receipt.step not in {need.role for need in MINIMUM_QEMU_MEMORY_CALIBRATION}:
            raise ValueError(f"unknown calibration role {receipt.step!r}")
        width, height, normalized = _authenticate_receipt(receipt)
        identity = (receipt.nonce, receipt.pid, receipt.start_token, receipt.epoch)
        if campaign_identity is None:
            campaign_identity = identity
        elif identity != campaign_identity:
            raise ValueError("calibration receipts cross process or guest epoch")
        if receipt.seq in seen_sequences or receipt.seq <= last_sequence:
            raise ValueError("calibration receipt sequence is not unique and increasing")
        if role_order[receipt.step] < last_role:
            raise ValueError("calibration roles are out of recipe order")
        seen_sequences.add(receipt.seq)
        last_sequence = receipt.seq
        last_role = role_order[receipt.step]
        dimensions[normalized] = (width, height)
        role_hashes.setdefault(receipt.step, set()).add(normalized)
        grouped.setdefault(receipt.step, []).append(receipt)

    missing: list[str] = []
    for need in MINIMUM_QEMU_MEMORY_CALIBRATION:
        rows = grouped.get(need.role, [])
        if len(rows) != need.count:
            missing.append(f"{need.role}:{need.count - len(rows):+d}")
            continue
        if need.count == 2:
            rows.sort(key=lambda row: row.seq)
            if rows[1].seq != rows[0].seq + 1:
                missing.append(f"{need.role}:non-adjacent")
            identity = ("nonce", "pid", "start_token", "epoch")
            if any(getattr(rows[0], name) != getattr(rows[1], name)
                   for name in identity):
                missing.append(f"{need.role}:identity-change")

    regions = list(reviewed_regions)
    for role, expected_label in _REGION_LABELS.items():
        matches = [region for region in regions if region.role == role]
        if len(matches) != 1:
            missing.append(f"{role}:reviewed-region")
            continue
        region = matches[0]
        if region.label != expected_label:
            missing.append(f"{role}:wrong-label")
            continue
        size = dimensions.get(region.frame_normalized_sha256)
        if size is None:
            missing.append(f"{role}:unbound-frame")
            continue
        if region.frame_normalized_sha256 not in role_hashes.get(role, set()):
            missing.append(f"{role}:wrong-stage-frame")
            continue
        left, top, right, bottom = region.bounds
        if not (0 <= left < right <= size[0] and 0 <= top < bottom <= size[1]):
            missing.append(f"{role}:out-of-bounds")

    if missing:
        return CalibrationVerdict(False,
                                  "semantic calibration set is incomplete or ambiguous",
                                  tuple(missing))
    return CalibrationVerdict(True, "minimum semantic calibration set is complete", ())
