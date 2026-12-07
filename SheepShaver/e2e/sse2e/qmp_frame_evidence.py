"""Verifier-owned loading and classification of QMP frame artifacts.

The arm driver may report where it asked QEMU to write a frame, but it cannot
assert what that frame contains.  This module opens every artifact beneath the
arm run directory without following symlinks, reads it once through a stable
descriptor, re-derives both receipt hashes, and classifies those exact bytes.
"""
from __future__ import annotations

from dataclasses import dataclass
from hashlib import sha256
import os
from pathlib import Path, PurePath
import stat
from typing import Any, Iterable

from .classic_ui_visual import authenticate_memory_region, read_radio_pair
from .finder_visual import FinderFrame, analyze_finder_image
from .qemu_ui import decode_frame


class FrameEvidenceError(ValueError):
    """The frame set cannot support a verifier-owned claim."""


@dataclass(frozen=True)
class VerifiedQmpFrame:
    relative_path: str
    nonce: str
    seq: int
    epoch: int
    step: str
    raw_sha256: str
    normalized_sha256: str
    finder: FinderFrame
    vm_state: str | None
    vm_region: tuple[int, int, int, int] | None


def _relative_components(run_dir: Path, candidate: Path) -> tuple[str, ...]:
    root = Path(os.path.abspath(run_dir))
    path = Path(os.path.abspath(candidate))
    try:
        relative = path.relative_to(root)
    except ValueError as exc:
        raise FrameEvidenceError(f"frame path escapes arm run directory: {candidate}") from exc
    parts = PurePath(relative).parts
    if not parts or any(part in ("", ".", "..") for part in parts):
        raise FrameEvidenceError(f"invalid frame path beneath arm run directory: {candidate}")
    return tuple(parts)


def _read_no_follow(run_dir: Path, candidate: Path) -> tuple[str, bytes]:
    """Read one regular file below ``run_dir`` through no-follow directory FDs."""
    parts = _relative_components(run_dir, candidate)
    directory_flags = os.O_RDONLY | getattr(os, "O_DIRECTORY", 0) | \
        getattr(os, "O_NOFOLLOW", 0)
    file_flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0)
    descriptors: list[int] = []
    try:
        current = os.open(run_dir, directory_flags)
        descriptors.append(current)
        for component in parts[:-1]:
            current = os.open(component, directory_flags, dir_fd=current)
            descriptors.append(current)
        fd = os.open(parts[-1], file_flags, dir_fd=current)
        descriptors.append(fd)
        before = os.fstat(fd)
        if not stat.S_ISREG(before.st_mode):
            raise FrameEvidenceError(f"QMP frame is not a regular file: {candidate}")
        chunks: list[bytes] = []
        while True:
            chunk = os.read(fd, 1 << 20)
            if not chunk:
                break
            chunks.append(chunk)
        after = os.fstat(fd)
        identity = lambda row: (row.st_dev, row.st_ino, row.st_size, row.st_mtime_ns,
                                row.st_ctime_ns)
        if identity(before) != identity(after):
            raise FrameEvidenceError(f"QMP frame changed during verifier read: {candidate}")
        blob = b"".join(chunks)
        if len(blob) != after.st_size:
            raise FrameEvidenceError(f"short verifier read for QMP frame: {candidate}")
        return str(PurePath(*parts)), blob
    except OSError as exc:
        raise FrameEvidenceError(f"cannot open QMP frame without following links: {candidate}") from exc
    finally:
        for fd in reversed(descriptors):
            os.close(fd)


def _verify_one(run_dir: Path, receipt: Any) -> VerifiedQmpFrame:
    required = ("path", "nonce", "seq", "epoch", "step", "raw_sha256",
                "normalized_sha256")
    missing = [name for name in required if getattr(receipt, name, None) is None]
    if missing:
        raise FrameEvidenceError(f"QMP frame receipt is missing {', '.join(missing)}")
    relative, blob = _read_no_follow(run_dir, Path(receipt.path))
    raw = sha256(blob).hexdigest()
    if raw != receipt.raw_sha256:
        raise FrameEvidenceError(f"QMP frame raw hash differs from receipt: {relative}")
    try:
        image = decode_frame(blob)
    except Exception as exc:
        raise FrameEvidenceError(f"QMP frame is undecodable: {relative}") from exc
    normalized = sha256(image.tobytes()).hexdigest()
    if normalized != receipt.normalized_sha256:
        raise FrameEvidenceError(f"QMP frame normalized hash differs from receipt: {relative}")

    # Both classifiers consume the image decoded from the same immutable blob.
    finder = analyze_finder_image(image)
    authentication = authenticate_memory_region(image)
    vm_state = None
    if authentication.authenticated:
        reading = read_radio_pair(image, authentication.region)
        if reading.authoritative and reading.unambiguous:
            vm_state = "on" if reading.selected_index == 0 else "off"
    return VerifiedQmpFrame(
        relative, receipt.nonce, receipt.seq, receipt.epoch, receipt.step,
        raw, normalized, finder, vm_state, authentication.region)


def verify_qmp_frame_set(run_dir: str | Path, receipts: Iterable[Any],
                         expected_steps: Iterable[tuple[int, str]]) -> tuple[VerifiedQmpFrame, ...]:
    """Verify and consume the complete QMP screendump set for one arm.

    Every ``*.ppm`` below the run directory must have exactly one receipt and
    every receipt must occupy exactly one expected ``(epoch, step)`` position.
    Extra artifacts and unconsumed driver receipts are rejected rather than
    ignored, because either can hide a contradictory frame.
    """
    root = Path(run_dir)
    expected = tuple(expected_steps)
    rows = tuple(receipts)
    if len(rows) != len(expected):
        raise FrameEvidenceError(
            f"QMP frame receipt count {len(rows)} != expected {len(expected)}")
    actual_steps = tuple((row.epoch, row.step) for row in rows)
    if actual_steps != expected:
        raise FrameEvidenceError(
            f"QMP frame receipt order {actual_steps!r} != expected {expected!r}")
    verified = tuple(_verify_one(root, row) for row in rows)
    relative_receipts = [row.relative_path for row in verified]
    if len(set(relative_receipts)) != len(relative_receipts):
        raise FrameEvidenceError("more than one receipt consumes the same QMP frame")

    # lstat sees symlinks instead of following them. A symlink named *.ppm is
    # itself an unexpected artifact and cannot disappear from the census.
    artifacts = sorted(str(path.relative_to(root)) for path in root.rglob("*.ppm"))
    if artifacts != sorted(relative_receipts):
        extra = sorted(set(artifacts) - set(relative_receipts))
        absent = sorted(set(relative_receipts) - set(artifacts))
        raise FrameEvidenceError(
            f"QMP frame set is not fully consumed: extra={extra!r} absent={absent!r}")
    return verified
