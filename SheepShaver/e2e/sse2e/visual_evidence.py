"""Verifier-owned visual evidence contracts for QEMU classic-Mac journeys.

QMP screendumps authenticate pixels, not the application that drew them.  VNC
can transport input, but does not identify a menu item or control.  These
contracts therefore prove only what the artifacts support: two-frame visual
convergence and a visual transition joined to an action that was present in an
immutable campaign plan.  They never upgrade that join into proof that a
particular guest control consumed the input.
"""
from __future__ import annotations

from dataclasses import dataclass
from hashlib import sha256
import json
from pathlib import Path
from typing import Any

from .finder_visual import (
    FinderFrame, analyze_finder_image, closed_window, frames_converged,
    opened_window,
)
from .qemu_ui import QmpError, decode_frame, read_frame_blob


class VisualEvidenceError(ValueError):
    """The artifacts cannot carry the requested visual claim."""


@dataclass(frozen=True)
class ConvergedFramePair:
    nonce: str
    pid: int
    start_token: str
    epoch: int
    first_seq: int
    second_seq: int
    first_normalized_sha256: str
    second_normalized_sha256: str
    first: FinderFrame
    second: FinderFrame


@dataclass(frozen=True)
class PlannedInput:
    """One action recovered from an immutable, externally preregistered plan."""

    plan_sha256: str
    action_id: str
    transport: str
    semantic_target: str
    expected_transition: str


@dataclass(frozen=True)
class InputTransitionEvidence:
    action: PlannedInput
    before: ConvergedFramePair
    after: ConvergedFramePair
    transition: str

    @property
    def proves_guest_input_delivery(self) -> bool:
        # A visible response establishes liveness around the planned action, but
        # neither QMP nor VNC identifies the guest-side consumer.
        return False


@dataclass(frozen=True)
class NavigationAssessment:
    status: str
    reason: str
    missing: tuple[str, ...]


def _frame_from_receipt(receipt: Any) -> FinderFrame:
    required = ("path", "nonce", "seq", "raw_sha256", "normalized_sha256",
                "pid", "start_token", "epoch", "step", "qmp_command_id")
    missing = tuple(name for name in required if getattr(receipt, name, None) is None)
    if missing:
        raise VisualEvidenceError(f"capture receipt is missing {', '.join(missing)}")
    path = Path(receipt.path)
    if not path.is_file():
        raise VisualEvidenceError(f"captured frame is missing: {path}")
    try:
        blob = read_frame_blob(path)
        raw = sha256(blob).hexdigest()
        image = decode_frame(blob)
    except Exception as exc:
        raise VisualEvidenceError(f"cannot authenticate frame {path}: {exc}") from exc
    normalized = sha256(image.tobytes()).hexdigest()
    if raw != receipt.raw_sha256:
        raise VisualEvidenceError(f"raw frame hash changed after capture: {path}")
    if normalized != receipt.normalized_sha256:
        raise VisualEvidenceError(f"normalized frame hash changed after capture: {path}")
    return analyze_finder_image(image)


def verify_converged_pair(first_receipt: Any, second_receipt: Any,
                          *, max_phash_distance: int = 1) -> ConvergedFramePair:
    """Verify two adjacent captures from one process/epoch as converged."""
    identity_fields = ("nonce", "pid", "start_token", "epoch", "step")
    for name in identity_fields:
        if getattr(first_receipt, name, None) != getattr(second_receipt, name, None):
            raise VisualEvidenceError(f"frame pair changes {name}")
    if second_receipt.seq != first_receipt.seq + 1:
        raise VisualEvidenceError("convergence frames are not adjacent captures")
    if first_receipt.qmp_command_id == second_receipt.qmp_command_id:
        raise VisualEvidenceError("convergence frames reuse one QMP command receipt")
    first = _frame_from_receipt(first_receipt)
    second = _frame_from_receipt(second_receipt)
    if not frames_converged(first, second, max_phash_distance=max_phash_distance):
        raise VisualEvidenceError("two frames did not visually converge")
    return ConvergedFramePair(
        nonce=first_receipt.nonce, pid=first_receipt.pid,
        start_token=first_receipt.start_token, epoch=first_receipt.epoch,
        first_seq=first_receipt.seq, second_seq=second_receipt.seq,
        first_normalized_sha256=first_receipt.normalized_sha256,
        second_normalized_sha256=second_receipt.normalized_sha256,
        first=first, second=second)


def planned_input_from_manifest(blob: bytes, expected_sha256: str,
                                action_id: str) -> PlannedInput:
    """Recover an action from exact preregistered manifest bytes.

    The expected digest must come from the campaign's prior immutable
    publication.  Computing a digest here and calling it preregistration would
    merely let a post-hoc plan bless itself.
    """
    actual = sha256(blob).hexdigest()
    if actual != expected_sha256:
        raise VisualEvidenceError("campaign plan does not match preregistered sha256")
    try:
        document = json.loads(blob)
        actions = document["visual_input_plan"]["actions"]
    except (UnicodeDecodeError, json.JSONDecodeError, KeyError, TypeError) as exc:
        raise VisualEvidenceError("campaign plan has no typed visual input actions") from exc
    matches = [item for item in actions
               if isinstance(item, dict) and item.get("action_id") == action_id]
    if len(matches) != 1:
        raise VisualEvidenceError(
            f"action {action_id!r} occurs {len(matches)} times in campaign plan")
    item = matches[0]
    required = ("transport", "semantic_target", "expected_transition")
    if any(not isinstance(item.get(name), str) or not item[name] for name in required):
        raise VisualEvidenceError("planned input is missing typed action fields")
    if item["expected_transition"] not in ("open-window", "close-window"):
        raise VisualEvidenceError("planned input requests an unsupported visual transition")
    return PlannedInput(actual, action_id, item["transport"],
                        item["semantic_target"], item["expected_transition"])


def verify_input_transition(action: PlannedInput, before: ConvergedFramePair,
                            after: ConvergedFramePair) -> InputTransitionEvidence:
    """Join a preregistered action to converged before/after visual states."""
    for name in ("nonce", "pid", "start_token", "epoch"):
        if getattr(before, name) != getattr(after, name):
            raise VisualEvidenceError(f"input transition changes {name}")
    if after.first_seq <= before.second_seq:
        raise VisualEvidenceError("after frames do not follow before frames")
    if action.transport != "vnc":
        raise VisualEvidenceError("only the audited VNC input transport is admitted")
    if action.expected_transition == "open-window":
        accepted = opened_window(before.second, after.first)
    else:
        accepted = closed_window(before.second, after.first)
    if not accepted:
        raise VisualEvidenceError(
            f"frames do not exhibit planned {action.expected_transition} transition")
    return InputTransitionEvidence(action, before, after,
                                   action.expected_transition)


def assess_memory_panel_navigation(*, held_apple_menu: bool,
                                   control_panels_window: bool,
                                   memory_item_identity: bool) -> NavigationAssessment:
    """State whether artifacts authenticate Apple > Control Panels > Memory.

    Pixel coordinates and a final Memory-looking radio pair are insufficient:
    they neither identify the held Apple-menu item nor the Finder child selected
    inside Control Panels.  Missing stages are an explicit NO-GO.
    """
    checks = ((held_apple_menu, "held Apple-menu item capture"),
              (control_panels_window, "Control Panels window identity"),
              (memory_item_identity, "Memory item identity before activation"))
    missing = tuple(label for present, label in checks if not present)
    if missing:
        return NavigationAssessment(
            "NO-GO", "semantic navigation chain is not authenticated", missing)
    return NavigationAssessment("GO", "all semantic navigation stages are present", ())
