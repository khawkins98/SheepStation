"""Immutable, identity-bound operator review for Q1a frame regions.

The QEMU oracle has no semantic UI dump.  A human may therefore name a
rectangle visible in one exact frame, but may not transfer a coordinate from
another run or silently broaden the requested label.  This module makes that
small authority explicit and fail-closed; it does not inspect pixels or drive
guest input.
"""
from __future__ import annotations

import json
import hashlib
import os
import stat
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable

from .memory_navigation_evidence import ReviewedRegion


REQUEST_SCHEMA = "q1a-region-review-request/1"
RESPONSE_SCHEMA = "q1a-region-review-response/1"
HELD_MENU_REQUEST_SCHEMA = "held-menu-review-request/1"
HELD_MENU_RESPONSE_SCHEMA = "held-menu-review-response/1"
ALLOWED_LABELS = {
    "apple-menu-held": "Control Panels",
    "memory-item-selected": "Memory",
}
_ECHO_KEYS = (
    "nonce", "pid", "start_token", "epoch", "frame_seq",
    "frame_normalized_sha256", "frame_width", "frame_height", "role",
    "allowed_label",
)
_HELD_MENU_ECHO_KEYS = (
    "nonce", "pid", "start_token", "epoch", "frame_seq",
    "frame_file", "frame_raw_sha256", "frame_normalized_sha256",
    "frame_width", "frame_height", "role", "allowed_label", "origin_bounds",
)
HELD_MENU_LABELS = {
    "paging-volume-menu-held": "FileMappingProbe",
    "special-menu-held": "Restart",
}


class ReviewHandshakeError(RuntimeError):
    """The review channel was absent, ambiguous, or changed under observation."""


@dataclass(frozen=True)
class ReviewRequest:
    nonce: str
    pid: int
    start_token: str
    epoch: int
    frame_seq: int
    frame_normalized_sha256: str
    frame_width: int
    frame_height: int
    role: str
    allowed_label: str

    def as_record(self) -> dict[str, Any]:
        return {"schema": REQUEST_SCHEMA,
                **{key: getattr(self, key) for key in _ECHO_KEYS}}


@dataclass(frozen=True)
class HeldMenuReviewRequest:
    """One review request bound to the still-held menu and its semantic origin."""

    nonce: str
    pid: int
    start_token: str
    epoch: int
    frame_seq: int
    frame_file: str
    frame_raw_sha256: str
    frame_normalized_sha256: str
    frame_width: int
    frame_height: int
    role: str
    allowed_label: str
    origin_bounds: tuple[int, int, int, int]

    def as_record(self) -> dict[str, Any]:
        return {
            "schema": HELD_MENU_REQUEST_SCHEMA,
            **{key: (list(getattr(self, key)) if key == "origin_bounds"
                     else getattr(self, key)) for key in _HELD_MENU_ECHO_KEYS},
        }


def make_held_menu_request(*, nonce: str, pid: int, start_token: str,
                           epoch: int, frame_seq: int,
                           frame_file: str, frame_raw_sha256: str,
                           frame_normalized_sha256: str, frame_width: int,
                           frame_height: int, role: str, allowed_label: str,
                           origin_bounds: tuple[int, int, int, int]
                           ) -> HeldMenuReviewRequest:
    request = HeldMenuReviewRequest(
        nonce, pid, start_token, epoch, frame_seq, frame_file,
        frame_raw_sha256, frame_normalized_sha256, frame_width, frame_height,
        role, allowed_label, origin_bounds)
    _validate_held_menu_request(request)
    return request


def held_menu_response_record(
        request: HeldMenuReviewRequest,
        bounds: tuple[int, int, int, int]) -> dict[str, Any]:
    _validate_held_menu_request(request)
    _validate_bounds(bounds, request.frame_width, request.frame_height)
    return {"schema": HELD_MENU_RESPONSE_SCHEMA,
            **{key: (list(getattr(request, key)) if key == "origin_bounds"
                     else getattr(request, key)) for key in _HELD_MENU_ECHO_KEYS},
            "match_count": 1, "bounds": list(bounds)}


def publish_held_menu_request(path: str | Path,
                              request: HeldMenuReviewRequest) -> None:
    _publish_exclusive(Path(path), request.as_record())


def publish_held_menu_response(path: str | Path,
                               request: HeldMenuReviewRequest,
                               bounds: tuple[int, int, int, int]) -> None:
    _publish_exclusive(Path(path), held_menu_response_record(request, bounds))


def load_held_menu_request(path: str | Path) -> HeldMenuReviewRequest:
    """Load and verify the exact immutable request and its sibling frame."""
    request_path = Path(path)
    record = _read_record(request_path)
    if set(record) != {"schema", *_HELD_MENU_ECHO_KEYS} or \
            record.get("schema") != HELD_MENU_REQUEST_SCHEMA:
        raise ReviewHandshakeError(
            "held-menu review request has an unexpected schema or key set")
    origin = record.get("origin_bounds")
    if not isinstance(origin, list) or len(origin) != 4:
        raise ReviewHandshakeError("held-menu request origin is not four integers")
    request = make_held_menu_request(
        **{key: record[key] for key in _HELD_MENU_ECHO_KEYS
           if key != "origin_bounds"}, origin_bounds=tuple(origin))
    if request.as_record() != record:
        raise ReviewHandshakeError("held-menu request does not round-trip exactly")
    _verify_held_menu_frame(request_path, request)
    return request


def wait_for_held_menu_response(
        request_path: str | Path, response_path: str | Path,
        request: HeldMenuReviewRequest, *, timeout: float = 120.0,
        poll_interval: float = 0.05,
        clock: Callable[[], float] | None = None,
        sleep: Callable[[float], None] | None = None) -> ReviewedRegion:
    """Consume one exact target rectangle without releasing the caller's gesture."""
    clock = time.monotonic if clock is None else clock
    sleep = time.sleep if sleep is None else sleep
    _validate_held_menu_request(request)
    request_path, response_path = Path(request_path), Path(response_path)
    expected_request = request.as_record()
    initial_request, request_identity = _read_record_with_identity(request_path)
    if initial_request != expected_request:
        raise ReviewHandshakeError("published held-menu request differs from expected identity")
    frame_identity = _verify_held_menu_frame(request_path, request)
    if timeout <= 0 or poll_interval <= 0:
        raise ReviewHandshakeError("review wait bounds must be positive")
    deadline = clock() + timeout
    while clock() < deadline:
        try:
            record = _read_record(response_path)
        except FileNotFoundError:
            sleep(min(poll_interval, max(0.0, deadline - clock())))
            continue
        expected_keys = {"schema", *_HELD_MENU_ECHO_KEYS, "match_count", "bounds"}
        if set(record) != expected_keys or record.get("schema") != HELD_MENU_RESPONSE_SCHEMA:
            raise ReviewHandshakeError(
                "held-menu review response has an unexpected schema or key set")
        for key in _HELD_MENU_ECHO_KEYS:
            expected = (list(getattr(request, key)) if key == "origin_bounds"
                        else getattr(request, key))
            if record.get(key) != expected:
                raise ReviewHandshakeError(
                    f"held-menu review response does not echo {key}")
        if record.get("match_count") != 1:
            raise ReviewHandshakeError(
                "held-menu review did not attest exactly one target-label match")
        bounds = record["bounds"]
        if not isinstance(bounds, list) or len(bounds) != 4 or \
                any(type(value) is not int for value in bounds):
            raise ReviewHandshakeError(
                "held-menu review response bounds are not four integers")
        rectangle = tuple(bounds)
        _validate_bounds(rectangle, request.frame_width, request.frame_height)
        final_request, final_identity = _read_record_with_identity(request_path)
        if final_request != expected_request or final_identity != request_identity:
            raise ReviewHandshakeError("held-menu review request was replaced during review")
        if _verify_held_menu_frame(request_path, request) != frame_identity:
            raise ReviewHandshakeError("held-menu frame was replaced during review")
        return ReviewedRegion(request.role, request.allowed_label,
                              request.frame_normalized_sha256, rectangle)
    raise ReviewHandshakeError("timed out waiting for held-menu operator review response")


def make_request(*, nonce: str, pid: int, start_token: str, epoch: int,
                 frame_seq: int, frame_normalized_sha256: str,
                 frame_width: int, frame_height: int, role: str,
                 allowed_label: str) -> ReviewRequest:
    request = ReviewRequest(nonce, pid, start_token, epoch, frame_seq,
                            frame_normalized_sha256, frame_width, frame_height,
                            role, allowed_label)
    _validate_request(request)
    return request


def response_record(request: ReviewRequest,
                    bounds: tuple[int, int, int, int]) -> dict[str, Any]:
    """Build the exact response shape; publication remains a separate act."""
    _validate_request(request)
    _validate_bounds(bounds, request.frame_width, request.frame_height)
    return {"schema": RESPONSE_SCHEMA,
            **{key: getattr(request, key) for key in _ECHO_KEYS},
            "bounds": list(bounds)}


def publish_review_request(path: str | Path, request: ReviewRequest) -> None:
    _publish_exclusive(Path(path), request.as_record())


def publish_review_response(path: str | Path, request: ReviewRequest,
                            bounds: tuple[int, int, int, int]) -> None:
    """Publish a response without replacement, useful to an operator frontend."""
    _publish_exclusive(Path(path), response_record(request, bounds))


def wait_for_review_response(request_path: str | Path,
                             response_path: str | Path,
                             request: ReviewRequest, *, timeout: float = 120.0,
                             poll_interval: float = 0.05,
                             clock: Callable[[], float] | None = None,
                             sleep: Callable[[float], None] | None = None
                             ) -> ReviewedRegion:
    """Wait boundedly for one exact response and return its bound region.

    Both files are rechecked through no-follow descriptors.  This matters in a
    shared work directory: otherwise a pathname swap could make a reviewer
    appear to have approved pixels they never saw.
    """
    clock = time.monotonic if clock is None else clock
    sleep = time.sleep if sleep is None else sleep
    _validate_request(request)
    request_path, response_path = Path(request_path), Path(response_path)
    expected_request = request.as_record()
    initial_request, request_identity = _read_record_with_identity(request_path)
    if initial_request != expected_request:
        raise ReviewHandshakeError("published review request differs from expected identity")
    if timeout <= 0 or poll_interval <= 0:
        raise ReviewHandshakeError("review wait bounds must be positive")
    deadline = clock() + timeout
    while clock() < deadline:
        try:
            record = _read_record(response_path)
        except FileNotFoundError:
            sleep(min(poll_interval, max(0.0, deadline - clock())))
            continue
        expected_keys = {"schema", *_ECHO_KEYS, "bounds"}
        if set(record) != expected_keys or record.get("schema") != RESPONSE_SCHEMA:
            raise ReviewHandshakeError("review response has an unexpected schema or key set")
        for key in _ECHO_KEYS:
            if record.get(key) != getattr(request, key):
                raise ReviewHandshakeError(f"review response does not echo {key}")
        bounds = record["bounds"]
        if not isinstance(bounds, list) or len(bounds) != 4 or \
                any(type(value) is not int for value in bounds):
            raise ReviewHandshakeError("review response bounds are not four integers")
        rectangle = tuple(bounds)
        _validate_bounds(rectangle, request.frame_width, request.frame_height)
        # The request must still be the same named artifact after the operator
        # response is consumed; approval cannot race a replaced prompt.
        final_request, final_identity = _read_record_with_identity(request_path)
        if final_request != expected_request or final_identity != request_identity:
            raise ReviewHandshakeError("review request was replaced during review")
        return ReviewedRegion(request.role, request.allowed_label,
                              request.frame_normalized_sha256, rectangle)
    raise ReviewHandshakeError("timed out waiting for operator review response")


def _validate_request(request: ReviewRequest) -> None:
    expected_label = ALLOWED_LABELS.get(request.role)
    if expected_label is None or request.allowed_label != expected_label:
        raise ReviewHandshakeError("review role/label is not admitted by Q1a calibration")
    if not request.nonce or not request.start_token or request.pid <= 0 or \
            request.epoch < 0 or request.frame_seq < 0:
        raise ReviewHandshakeError("review request has invalid process/frame identity")
    digest = request.frame_normalized_sha256
    if len(digest) != 64 or any(ch not in "0123456789abcdef" for ch in digest):
        raise ReviewHandshakeError("review request has an invalid normalized frame hash")
    if request.frame_width <= 0 or request.frame_height <= 0:
        raise ReviewHandshakeError("review request has invalid frame dimensions")


def _validate_held_menu_request(request: HeldMenuReviewRequest) -> None:
    expected_label = HELD_MENU_LABELS.get(request.role)
    if expected_label is None or request.allowed_label != expected_label:
        raise ReviewHandshakeError(
            "held-menu review role/label is not admitted by acceptance")
    if not request.nonce or not request.start_token or request.pid <= 0 or \
            request.epoch < 0 or request.frame_seq < 0:
        raise ReviewHandshakeError(
            "held-menu review request has invalid process/frame identity")
    if (not request.frame_file or Path(request.frame_file).name != request.frame_file
            or request.frame_file in {".", ".."}):
        raise ReviewHandshakeError(
            "held-menu review request has an invalid frame filename")
    digests = (request.frame_raw_sha256, request.frame_normalized_sha256)
    if any(len(digest) != 64 or
           any(ch not in "0123456789abcdef" for ch in digest)
           for digest in digests):
        raise ReviewHandshakeError(
            "held-menu review request has an invalid normalized frame hash")
    if request.frame_width <= 0 or request.frame_height <= 0:
        raise ReviewHandshakeError(
            "held-menu review request has invalid frame dimensions")
    _validate_bounds(request.origin_bounds,
                     request.frame_width, request.frame_height)


def _validate_bounds(bounds: tuple[int, ...], width: int, height: int) -> None:
    if len(bounds) != 4 or any(type(value) is not int for value in bounds):
        raise ReviewHandshakeError("review bounds are not four integers")
    left, top, right, bottom = bounds
    if not (0 <= left < right <= width and 0 <= top < bottom <= height):
        raise ReviewHandshakeError("review bounds lie outside the authenticated frame")


def _verify_held_menu_frame(request_path: Path,
                            request: HeldMenuReviewRequest) -> tuple[int, int]:
    """Verify the immutable sibling frame named by the exact request."""
    frame_path = request_path.parent / request.frame_file
    blob, identity = _read_blob_with_identity(frame_path)
    if hashlib.sha256(blob).hexdigest() != request.frame_raw_sha256:
        raise ReviewHandshakeError("held-menu frame raw hash differs from request")
    try:
        from io import BytesIO
        from PIL import Image
        with Image.open(BytesIO(blob)) as source:
            image = source.convert("RGB")
            size = image.size
            normalized = hashlib.sha256(image.tobytes()).hexdigest()
    except Exception as exc:
        raise ReviewHandshakeError("held-menu frame is not a decodable image") from exc
    if size != (request.frame_width, request.frame_height) or \
            normalized != request.frame_normalized_sha256:
        raise ReviewHandshakeError("held-menu frame pixels differ from request")
    return identity


def _read_blob_with_identity(path: Path) -> tuple[bytes, tuple[int, int]]:
    flags = os.O_RDONLY
    if hasattr(os, "O_NOFOLLOW"):
        flags |= os.O_NOFOLLOW
    try:
        fd = os.open(path, flags)
    except OSError as exc:
        raise ReviewHandshakeError(f"cannot open immutable frame {path}: {exc}") from exc
    try:
        before = os.fstat(fd)
        if not stat.S_ISREG(before.st_mode) or before.st_mode & 0o222:
            raise ReviewHandshakeError(f"held-menu frame is not immutable: {path}")
        chunks = []
        while True:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            chunks.append(chunk)
        after = os.fstat(fd)
    finally:
        os.close(fd)
    if (before.st_dev, before.st_ino, before.st_size, before.st_mtime_ns) != \
            (after.st_dev, after.st_ino, after.st_size, after.st_mtime_ns):
        raise ReviewHandshakeError(f"held-menu frame changed while reading: {path}")
    try:
        named = path.lstat()
    except FileNotFoundError as exc:
        raise ReviewHandshakeError(f"held-menu frame disappeared: {path}") from exc
    if stat.S_ISLNK(named.st_mode) or (named.st_dev, named.st_ino) != \
            (after.st_dev, after.st_ino):
        raise ReviewHandshakeError(f"held-menu frame was replaced while reading: {path}")
    return b"".join(chunks), (after.st_dev, after.st_ino)


def _publish_exclusive(path: Path, record: dict[str, Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    blob = (json.dumps(record, sort_keys=True, separators=(",", ":")) + "\n").encode("ascii")
    flags = os.O_CREAT | os.O_EXCL | os.O_WRONLY
    if hasattr(os, "O_NOFOLLOW"):
        flags |= os.O_NOFOLLOW
    try:
        fd = os.open(path, flags, 0o444)
    except OSError as exc:
        raise ReviewHandshakeError(f"refusing to replace review artifact {path}: {exc}") from exc
    try:
        written = 0
        while written < len(blob):
            count = os.write(fd, blob[written:])
            if count <= 0:
                raise ReviewHandshakeError(f"short write publishing review artifact {path}")
            written += count
        os.fsync(fd)
    finally:
        os.close(fd)
    directory = os.open(path.parent, os.O_RDONLY)
    try:
        os.fsync(directory)
    finally:
        os.close(directory)


def _read_record(path: Path) -> dict[str, Any]:
    return _read_record_with_identity(path)[0]


def _read_record_with_identity(path: Path) -> tuple[dict[str, Any], tuple[int, int]]:
    flags = os.O_RDONLY
    if hasattr(os, "O_NOFOLLOW"):
        flags |= os.O_NOFOLLOW
    try:
        fd = os.open(path, flags)
    except FileNotFoundError:
        raise
    except OSError as exc:
        raise ReviewHandshakeError(f"cannot open review artifact {path}: {exc}") from exc
    try:
        before = os.fstat(fd)
        if not stat.S_ISREG(before.st_mode):
            raise ReviewHandshakeError(f"review artifact is not a regular file: {path}")
        if before.st_mode & 0o222:
            raise ReviewHandshakeError(f"review artifact is not immutable: {path}")
        chunks = []
        while True:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            chunks.append(chunk)
        after = os.fstat(fd)
    finally:
        os.close(fd)
    if (before.st_dev, before.st_ino, before.st_size, before.st_mtime_ns) != \
            (after.st_dev, after.st_ino, after.st_size, after.st_mtime_ns):
        raise ReviewHandshakeError(f"review artifact changed while being read: {path}")
    try:
        named = path.lstat()
    except FileNotFoundError as exc:
        raise ReviewHandshakeError(f"review artifact disappeared after read: {path}") from exc
    if stat.S_ISLNK(named.st_mode) or (named.st_dev, named.st_ino) != \
            (after.st_dev, after.st_ino):
        raise ReviewHandshakeError(f"review artifact was replaced during read: {path}")

    def unique_object(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ReviewHandshakeError(f"duplicate JSON key in review artifact: {key}")
            result[key] = value
        return result

    try:
        record = json.loads(b"".join(chunks).decode("ascii"),
                            object_pairs_hook=unique_object)
    except ReviewHandshakeError:
        raise
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ReviewHandshakeError(f"malformed review artifact {path}") from exc
    if not isinstance(record, dict):
        raise ReviewHandshakeError(f"review artifact is not an object: {path}")
    return record, (after.st_dev, after.st_ino)


def _main(argv: list[str] | None = None) -> int:
    import argparse
    parser = argparse.ArgumentParser(
        description="Publish one immutable held-menu review response")
    parser.add_argument("request", type=Path)
    parser.add_argument("response", type=Path)
    parser.add_argument("bounds", nargs=4, type=int,
                        metavar=("LEFT", "TOP", "RIGHT", "BOTTOM"))
    args = parser.parse_args(argv)
    request = load_held_menu_request(args.request)
    publish_held_menu_response(args.response, request, tuple(args.bounds))
    return 0


if __name__ == "__main__":
    raise SystemExit(_main())
