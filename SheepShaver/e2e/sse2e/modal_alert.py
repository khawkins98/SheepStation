"""Detect a guest parked on a blocking modal alert vs a genuine boot stall.

Motivation
----------
A headless boot that reaches Finder and then throws a StopAlert-style dialog (e.g. the
9.2.x "There is not enough Virtual Memory to continue booting with extensions enabled ..."
box) sits forever on a ``ModalDialog``/``GetNextEvent`` loop because nobody clicks OK. The
guest is *alive and blocked on user input* -- not hung -- yet our log-only boot heuristics
(``[SYSV]`` present but ``[READY]`` never fires, a PROGRESS high-water-mark plateau) score
it identically to a real stall. This module gives the harness a DISTINCT state:
``MODAL-AWAITING-INPUT``, and surfaces the alert's text.

Why not just read ``modalActive``/``modality``
----------------------------------------------
Those fields are a WDEF-variant INFERENCE, not a measurement (UI-INTROSPECTION.md 8.2 / #1045).
A real blocking StopAlert commonly reports ``modality:"modeless"`` and ``modalActive:false`` --
see ``tests/fixtures/uidump-assistant-quit-alert.json``. That is NOT a bug in the dialog: its
``frontWindowIsDialogRecord`` is ``true`` (the same mechanical windowKind==2 fact the guest's own
``[APP]`` log line reports as ``modal=1`` for the identical window) -- the WDEF-variant byte this
alert's window carries simply does not decode to the "modal"/"movableModal" set {1,3,5}, so the
INFERRED label comes out "modeless" while the MEASURED fact says "this is a dialog". Keying on the
inferred label would MISS the exact class of alert we are trying to catch. The robust,
calibration-free signal is structural:

    the frontmost VISIBLE window is a dialog (``isDialog``) carrying at least one
    enabled, non-hidden button -- i.e. something is on screen waiting to be clicked.

That is what ``classify()`` keys on. It deliberately ignores the ``modality`` field for the
positive decision (but reports it, for context).

This is a HOST-SIDE analyzer over the Backend-A UI-introspection snapshot JSON
(``NS_UI_DUMP_DIR``); it needs no emulator rebuild. It can run against a live boot's dump
dir (issue a fresh snapshot request) or against a snapshot JSON captured earlier.
"""
from __future__ import annotations

import argparse
import json
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional

from . import uidump


@dataclass
class ModalVerdict:
    """The classification of one snapshot.

    ``awaiting_input`` is the load-bearing bit: True iff a blocking dialog with a
    clickable dismiss button is frontmost. ``reason`` always explains the decision.
    """

    awaiting_input: bool
    reason: str
    title: str = ""
    text: str = ""
    buttons: list[str] = field(default_factory=list)
    default_button: Optional[str] = None
    modality: Optional[str] = None
    modal_active: Optional[bool] = None
    # #1045: the mechanical, source-distinct fact ([APP]'s own modal= check: front window
    # windowKind==2) captured at the SAME moment as `modality`/`modal_active` -- so a caller can
    # see the two disagree instead of trusting whichever field it happened to read.
    front_window_is_dialog_record: Optional[bool] = None
    dialog_index: Optional[int] = None
    sys_version: Optional[str] = None

    def to_dict(self) -> dict[str, object]:
        return {
            "awaitingInput": self.awaiting_input,
            "reason": self.reason,
            "title": self.title,
            "text": self.text,
            "buttons": list(self.buttons),
            "defaultButton": self.default_button,
            "modality": self.modality,
            "modalActive": self.modal_active,
            "frontWindowIsDialogRecord": self.front_window_is_dialog_record,
            "dialogIndex": self.dialog_index,
            "sysVersion": self.sys_version,
        }

    def log_line(self) -> str:
        """The single line the boot scorer emits in place of a false 'stall'."""
        if self.awaiting_input:
            body = self.text or self.title or "(no text)"
            btns = "/".join(self.buttons) if self.buttons else "?"
            return f'[MODAL] awaiting input: "{body}" buttons={btns}'
        return f"[MODAL] none ({self.reason})"


def _item_is_clickable_button(item: "uidump.Item") -> bool:
    """A button the guest is actually offering right now.

    Prefer #1046's live ``actionable`` verdict when present; a pre-#1046 snapshot has
    ``actionable is None`` (unmeasured), so fall back to the older enabled/not-hidden
    signal rather than treating the absence as either safe or unsafe.
    """
    if item.type != "button":
        return False
    if item.actionable is True:
        return True
    if item.actionable is False:
        return False
    # Unmeasured (pre-#1046 / legacy fixture): use the conservative structural signal.
    if item.hidden is True:
        return False
    return bool(item.enabled)


def _collect_text(win: "uidump.Window") -> str:
    """Join the dialog's static text into the alert body, in DITL order.

    Bare ``^0``..``^3`` placeholders mean ParamText was not expanded in this snapshot
    (a pre-#1046 capture); they are kept verbatim so the caller can see the substitution
    never resolved, rather than silently dropping the only text the dialog has.
    """
    parts: list[str] = []
    for it in sorted(win.items, key=lambda i: i.index):
        if it.type in ("staticText", "editText"):
            t = (it.text or "").strip()
            if t:
                parts.append(t)
    return " ".join(parts)


def classify(snap: "uidump.Snapshot") -> ModalVerdict:
    """Decide whether ``snap`` shows a guest parked on a blocking modal alert."""
    sysv = snap.raw.get("sysVersion")
    fwidr = snap.front_window_is_dialog_record
    front = snap.front_window()
    if front is None:
        return ModalVerdict(False, "no-front-window", sys_version=sysv,
                            modal_active=snap.modal_active, front_window_is_dialog_record=fwidr)
    if not front.visible:
        return ModalVerdict(False, "front-window-hidden", sys_version=sysv,
                            modal_active=snap.modal_active, front_window_is_dialog_record=fwidr)
    if front.suspect:
        # Early boot / crash state: WindowRecord pointers not yet valid. Do NOT call this a
        # modal -- it is more likely a genuinely unsettled guest.
        return ModalVerdict(False, "front-window-suspect", sys_version=sysv,
                            modal_active=snap.modal_active, front_window_is_dialog_record=fwidr)
    if not front.is_dialog:
        return ModalVerdict(False, "front-window-not-a-dialog",
                            title=front.title, sys_version=sysv,
                            modal_active=snap.modal_active,
                            front_window_is_dialog_record=fwidr,
                            modality=front._d.get("modality"))

    buttons = [it for it in front.items if _item_is_clickable_button(it)]
    modality = front._d.get("modality")
    if not buttons:
        # A frontmost dialog with no clickable button is a different animal (a bare progress
        # box, or one whose controls we couldn't read). Report it, but don't claim the guest
        # is waiting for a click it can service.
        return ModalVerdict(False, "front-dialog-has-no-clickable-button",
                            title=front.title, text=_collect_text(front),
                            modality=modality, modal_active=snap.modal_active,
                            front_window_is_dialog_record=fwidr,
                            dialog_index=front.index, sys_version=sysv)

    labels = [b.text for b in buttons]
    default = next((b.text for b in buttons if b.is_default), None)
    return ModalVerdict(
        awaiting_input=True,
        reason="frontmost-dialog-with-clickable-button",
        title=front.title,
        text=_collect_text(front),
        buttons=labels,
        default_button=default,
        modality=modality,
        modal_active=snap.modal_active,
        front_window_is_dialog_record=fwidr,
        dialog_index=front.index,
        sys_version=sysv,
    )


def from_file(path) -> ModalVerdict:
    """Classify a snapshot JSON captured earlier (after-the-fact RUNDIR analysis)."""
    data = json.loads(Path(path).read_text(errors="replace"))
    return classify(uidump.Snapshot(data))


def detect_live(dump_dir, *, timeout: float = 5.0) -> ModalVerdict:
    """Request a fresh snapshot from a live boot's ``NS_UI_DUMP_DIR`` and classify it.

    A ``TimeoutError`` from the introspection service means the guest did not reach its idle
    hook within ``timeout`` (UI-INTROSPECTION.md 8.4) -- for a ModalDialog loop that would be
    unusual (the loop idles), so a timeout points AWAY from "parked on a serviceable alert"
    and toward a genuinely busy/wedged guest. Report that as a non-modal reason rather than
    guessing.
    """
    try:
        snap = uidump.retry_unavailable(dump_dir, timeout=timeout)
    except uidump.SnapshotUnavailable as exc:
        return ModalVerdict(False, str(exc))
    except TimeoutError as exc:
        return ModalVerdict(False, f"snapshot-timeout: {exc}")
    return classify(snap)


# ---------------------------------------------------------------------------------------------
# Dismissing a KNOWN modal, and refusing an unknown one.
#
# WHY (technical): a guest modal nobody answers parks the run (TCP/IP's "Save changes?" on
# close left a net lane UNMEASURED in 2026-10), and each runner grew its own button finder
# (about six copies). Those finders matched labels by substring, so "Save" also matches
# "Don't Save". This helper clicks only a button whose label equals the rule's label, inside
# a front dialog whose text the rule names, and then requires the dialog to stay gone.
# WHY (plain): answer the dialogs we expect, the way a person would, and say "unhandled
# dialog" rather than guess at one we don't.
# ---------------------------------------------------------------------------------------------


class ModalUnmeasured(RuntimeError):
    """A blocking modal that no rule covers, or whose dismissal could not be confirmed.

    Score it UNMEASURED/INCONCLUSIVE: the guest is waiting for input the harness did not
    plan for, which says nothing about whether the behaviour under test works."""

    def __init__(self, message: str, verdict: Optional[ModalVerdict] = None):
        super().__init__(message)
        self.verdict = verdict


@dataclass(frozen=True)
class KnownModal:
    """One expected dialog and the exact button that answers it.

    ``text_contains`` fragments must ALL appear in the dialog's static text (case-folded,
    curly quotes straightened). ``title``, when set, must equal the window title. ``button``
    must equal one clickable button's label exactly (after the same normalisation), so
    "Save" never matches "Don't Save". A rule with no text and no title is refused: it would
    answer any dialog that happens to have that button."""

    name: str
    button: str
    text_contains: tuple[str, ...] = ()
    title: Optional[str] = None

    def __post_init__(self):
        if not self.text_contains and self.title is None:
            raise ValueError(f"KnownModal {self.name!r} must name dialog text or a title")


@dataclass
class Dismissal:
    rule: KnownModal
    verdict: ModalVerdict
    clicked: tuple[int, int]
    confirm_samples: int


_QUOTES = str.maketrans({"\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"'})
# HideDialogItem moves a hidden item by +16384 (#1046); a legacy dump may not flag it.
_OFFSCREEN = 16384


def _norm(text: Optional[str]) -> str:
    return " ".join((text or "").translate(_QUOTES).casefold().split())


def _identity(win: "uidump.Window") -> tuple:
    ptr = win._d.get("ptr")
    return ("ptr", ptr) if ptr else ("text", _norm(win.title), _norm(_collect_text(win)))


def match_known(snap: "uidump.Snapshot", rules) -> Optional[tuple[KnownModal, "uidump.Window",
                                                                   "uidump.Item"]]:
    """The first rule answering the front dialog, with its window and button, else None."""
    if not classify(snap).awaiting_input:
        return None
    front = snap.front_window()
    text = _norm(_collect_text(front))
    for rule in rules:
        if rule.title is not None and _norm(front.title) != _norm(rule.title):
            continue
        if not all(_norm(fragment) in text for fragment in rule.text_contains):
            continue
        buttons = [it for it in front.items if _item_is_clickable_button(it)
                   and _norm(it.text) == _norm(rule.button) and it.rect.left < _OFFSCREEN]
        if len(buttons) == 1:
            return rule, front, buttons[0]
    return None


def dismiss_known(vnc, dump_dir, rules, *, snap: Optional["uidump.Snapshot"] = None,
                  alive=None, timeout: float = 10.0, samples: int = 2,
                  settle: float = 1.0, poll: float = 0.3) -> Optional[Dismissal]:
    """Answer the front modal if a rule covers it; return None when no modal is waiting.

    Raises ``ModalUnmeasured`` when a modal is waiting that no rule covers (nothing is
    clicked), or when the clicked dialog is still frontmost after ``timeout``. Confirmation
    needs ``samples`` consecutive readable, non-empty snapshots in which that same dialog
    (same WindowRecord pointer, else same title and text) is not listed at all: one dump
    taken mid-redraw is not proof it closed.

    Limits: it acts on the FRONT dialog only, one dialog per call (call again for a chain),
    and a rule is only as specific as its text fragments. It does not verify what the
    button did (a "Save" may still fail later); the caller checks its own outcome.
    """
    if samples < 1:
        raise ValueError("samples must be >= 1")
    if snap is None:
        snap = uidump.retry_unavailable(dump_dir)
    verdict = classify(snap)
    if not verdict.awaiting_input:
        return None
    found = match_known(snap, rules)
    if found is None:
        raise ModalUnmeasured(
            f"unhandled modal: title={verdict.title!r} text={verdict.text!r} "
            f"buttons={verdict.buttons}; no KnownModal rule covers it", verdict)
    rule, window, button = found
    if not snap.clickable(window):
        raise ModalUnmeasured(f"modal {rule.name!r} is not clickable right now", verdict)
    identity = _identity(window)
    uidump.sync_guest_geometry(vnc, snap)
    point = button.rect.center
    vnc.held_click(*point, settle=settle)
    deadline = time.monotonic() + timeout
    streak = 0
    last_error = None
    while time.monotonic() < deadline and (alive is None or alive()):
        try:
            after = uidump.snapshot(dump_dir, timeout=min(3.0, max(0.0, deadline - time.monotonic())))
        except (TimeoutError, uidump.SnapshotUnavailable) as exc:
            if isinstance(exc, uidump.SnapshotUnavailable) or last_error is None:
                last_error = exc
            streak = 0
            time.sleep(min(poll, max(0.0, deadline - time.monotonic())))
            continue
        last_error = None
        listed = any(_identity(w) == identity for w in after.windows if w.visible)
        streak = streak + 1 if (after.windows and not listed) else 0
        if streak >= samples:
            return Dismissal(rule, verdict, point, streak)
        time.sleep(min(poll, max(0.0, deadline - time.monotonic())))
    raise ModalUnmeasured(
        f"clicked {rule.button!r} on modal {rule.name!r} but could not confirm it closed "
        f"within {timeout}s" + (f": {last_error}" if last_error else ""), verdict)


def _main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Detect a guest parked on a blocking modal alert (vs a real stall).")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--dump-dir", type=Path,
                     help="live NS_UI_DUMP_DIR: request a fresh snapshot and classify it")
    src.add_argument("--snapshot", type=Path,
                     help="a snapshot JSON file (ns_ui.A.json) captured earlier")
    ap.add_argument("--timeout", type=float, default=5.0,
                    help="live snapshot request timeout (seconds; --dump-dir only)")
    ap.add_argument("--json", action="store_true", help="emit the full verdict as JSON")
    args = ap.parse_args(argv)

    if args.dump_dir is not None:
        verdict = detect_live(args.dump_dir, timeout=args.timeout)
    else:
        verdict = from_file(args.snapshot)

    if args.json:
        print(json.dumps(verdict.to_dict(), indent=2))
    else:
        print(verdict.log_line())
    # Exit 10 == awaiting input (a distinct, scriptable code); 0 == not a modal.
    return 10 if verdict.awaiting_input else 0


if __name__ == "__main__":
    sys.exit(_main())
