#!/usr/bin/env python3
"""Packaged SheepStation ExtFS plain-file round trip across authentic Restart (#523)."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import tempfile
import time
from pathlib import Path

from sse2e.library_manifest import read_manifest

from typing import Any
from sse2e import fast_path, native_nvram, siliconsheep, uidump
from sse2e import vnc as vnc_driver
from sse2e.finder import FINDER_SIG_HEX, FINDER_TYPE_HEX
from sse2e.session import powerdown_ack_count, reset_ack_count

import run_newworld
import run_newworld_restart
import run_siliconsheep_import as imported
import run_siliconsheep_install as installer
import run_siliconsheep_optical as optical


SOURCE_NAME = "host523.txt"
GUEST_NAME = "guest523.txt"
SOURCE_BYTES = (
    b"NewSheep ExtFS host-origin proof 523\r"
    + b"The guest must preserve these bytes through Finder Duplicate.\r" * 64
)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


# The restarted boot's own precondition before Finder input (#2519 rec. 3). Same marker the
# first boot waits for; a distinct message so a mount miss after Restart is never reported as
# a Finder open failure.
EXTFS_MOUNTED_MARKER = "[EXTFS-NEWWORLD] install mounted"
RESTART_EXTFS_ERROR = "ExtFS not mounted after Restart"
POWERBOOK_SLEEP_ALERT = (
    "Your computer can't sleep because some system software is missing. "
    "Reinstall the software that came with your computer."
)


def powerbook_sleep_dialog(snap: uidump.Snapshot) -> uidump.Window | None:
    """Require the live dialog and controls alongside the global ParamText."""
    owner = snap.foreground_process
    front = snap.front_window()
    if (owner is None or not owner.named("Finder") or owner.type_hex != FINDER_TYPE_HEX or
            owner.signature_hex != FINDER_SIG_HEX or not snap.front_window_is_dialog_record or
            front is None or front.title != "" or not front.is_dialog or
            not front.active or not snap.clickable(front)):
        return None
    buttons = [item for item in front.items if item.type == "button" and item.hidden is False]
    if [(item.text, item.is_default, item.actionable) for item in buttons] != [
        ("OK", True, True), ("Shut Down", False, True),
    ]:
        return None
    messages = [item for item in front.items if item.type == "staticText" and item.hidden is False]
    if (len(messages) == 1 and messages[0].authored is not None and
            messages[0].authored.text == "^0" and " ".join(messages[0].text.split()) == POWERBOOK_SLEEP_ALERT):
        return front
    return None

# Container opens (volume `Unix`) may re-issue a dropped select/Cmd-O at most this many times,
# under uidump's guard (qualified Finder, Desktop only, no modal). Documents never re-issue
# blindly; see DOCUMENT_REOPENS for the one recovery they do get.
UNIX_REISSUES = 2

# The two journey documents. Both hold SOURCE_BYTES once guest523.txt exists, both open in
# SimpleText, and they are the only items in the shared folder, so a type-to-select that misses
# one lands on the other (#2519 mode C, OPEN-WRONG-ITEM).
JOURNEY_DOCUMENTS = (SOURCE_NAME, GUEST_NAME)

# A document open that ended with the OTHER journey document in front (OPEN-WRONG-ITEM) may be
# recovered at most this many times: quit that unmodified viewer through the existing guarded
# Cmd-Q, prove its host bytes unchanged, re-authenticate Finder's Unix window, and open again.
# Recovery never applies to any other verdict, owner or window. The target must still open
# front under its own viewer, and every recovery is printed and counted in lifecycle.json.
DOCUMENT_REOPENS = 1


def stage_overlays(ui: Path) -> dict[str, str]:
    """Explicit emulator env for this stage's guests (the packaged launcher forwards only these).

    NS_ADB_KEY_TRACE=1 (#2519 rec. 2) is diagnostic only. It prints `[ADB-KEY]` enqueue/deliver
    edges (capped at 64 lines per class per emulator process, so a late open in a long boot can
    fall past the cap -- that open's edges are then UNPRINTED, not absent), an atexit
    conservation summary, and shutdown-phase key-path samples. It writes no guest state. This is
    a functional stage, not a timing-qualified one, so the small stderr cost is acceptable here;
    do not copy it onto timing pairs.
    """
    return {
        "NS_INPUT_LOCKOUT": "1",
        "NS_UI_DUMP_DIR": str(ui), "NS_UI_FOREGROUND_SNAPSHOT": "1",
        "NS_ADB_KEY_TRACE": "1",
    }


def describe_open(entry: dict) -> str | None:
    """The stdout line for an open that needed a re-issue, or None when it did not."""
    issues = entry.get("issues") or []
    if len(issues) < 2:
        return None
    states = [issue.get("state") or issue.get("outcome") for issue in issues[:-1]]
    final = issues[-1].get("outcome") or entry.get("outcome")
    verb = "succeeded" if entry.get("outcome") == "PASS" else "failed"
    return (f"shared-folder: open {entry.get('target')!r} {verb} on retry "
            f"{len(issues) - 1}/{UNIX_REISSUES} ({' then '.join(states + [final])})")


def wrong_document_to_recover(entry: dict | None, target: str) -> str | None:
    """The journey document to quit before re-opening `target`, or None. Pure.

    Only an OPEN-WRONG-ITEM receipt whose wrong window is the OTHER journey document, opened by
    SimpleText, qualifies. Anything else -- another verdict, another app, an unknown title --
    stays a failure.
    """
    if not entry or entry.get("outcome") != "FAIL":
        return None
    if entry.get("verdict") != uidump.OPEN_WRONG_ITEM or entry.get("finalOwner") != "SimpleText":
        return None
    wrong = entry.get("wrongItem")
    if wrong not in JOURNEY_DOCUMENTS or wrong == target:
        return None
    return wrong


class OpenLedger:
    """Every Finder open this stage makes, persisted after each one (#2519 rec. 1/4).

    Written to `artifacts/open-attempts.json` in a finally, so a failing run leaves the record
    on disk too; the PASS receipt copies it into lifecycle.json. A pass that needed a re-issue
    is printed, so it cannot hide inside a green stage.
    """

    def __init__(self, artifacts: Path):
        self.artifacts = artifacts
        self.path = artifacts / "open-attempts.json"
        self.entries: list[dict] = []

    def open(self, vnc: Any, ui: Path, proc, name: str, *, site: str, **kwargs):
        record: list[dict] = []
        try:
            return installer.finder_open_and_wait(
                vnc, ui, proc, name, failure_dir=self.artifacts, record=record, **kwargs)
        finally:
            for entry in record:
                entry["site"] = site
                self.entries.append(entry)
                line = describe_open(entry)
                if line is not None:
                    print(line, flush=True)
            self.path.write_text(json.dumps(self.entries, indent=2) + "\n")


def open_journey_document(opens: "OpenLedger", vnc: Any, ui: Path, proc, shared: Path,
                          name: str, *, site: str):
    """Open a journey document from Finder's Unix window, recovering only OPEN-WRONG-ITEM.

    Precondition (new, #2519): Finder owns the keyboard with `Unix` in front, re-measured right
    before typing -- type-to-select addresses the front window, so this is what the name is typed
    into. The open itself is the unchanged single-Open qualified primitive.
    """
    for attempt in range(DOCUMENT_REOPENS + 1):
        require_unix_owner(ui)
        try:
            return opens.open(
                vnc, ui, proc, name, site=site if attempt == 0 else f"{site}-reopen{attempt}",
                window_title=name, require_front_window=True, siblings=JOURNEY_DOCUMENTS)
        except siliconsheep.AcceptanceError:
            wrong = wrong_document_to_recover(opens.entries[-1] if opens.entries else None, name)
            if wrong is None or attempt == DOCUMENT_REOPENS:
                raise
        opens.entries[-1]["recovery"] = "quit-wrong-document-and-reopen"
        print(f"shared-folder: open {name!r} opened {wrong!r} instead "
              f"({uidump.OPEN_WRONG_ITEM}); quitting that unmodified viewer and re-opening "
              f"({attempt + 1}/{DOCUMENT_REOPENS})", flush=True)
        # Cmd-Q only under SimpleText with exactly this title in front (quit_unmodified_viewer's
        # own guard); then the same live byte guard the source gets before Duplicate.
        quit_unmodified_viewer(vnc, ui, proc, wrong)
        if (shared / wrong).read_bytes() != SOURCE_BYTES:
            raise siliconsheep.AcceptanceError(
                f"{wrong} changed while it was open by mistake; not re-opening {name}")
    raise AssertionError("unreachable: the document open loop always returns or raises")


def wait_for_file(path: Path, expected_size: int, timeout: float = 30.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            if path.is_file() and path.stat().st_size == expected_size:
                return
        except FileNotFoundError:
            pass
        time.sleep(0.2)
    raise siliconsheep.AcceptanceError(
        f"guest operation did not create {path.name!r} with {expected_size} bytes"
    )


def wait_for_duplicate(shared: Path, timeout: float = 30.0) -> Path:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        candidates = [
            path for path in shared.iterdir()
            if path.is_file() and path.name not in {SOURCE_NAME, GUEST_NAME}
            and not path.name.startswith(".") and path.stat().st_size == len(SOURCE_BYTES)
        ]
        if len(candidates) == 1:
            return candidates[0]
        if len(candidates) > 1:
            raise siliconsheep.AcceptanceError(
                f"Finder Duplicate produced ambiguous host files: {[p.name for p in candidates]}"
            )
        time.sleep(0.2)
    raise siliconsheep.AcceptanceError("Finder Duplicate produced no complete host file")


def finder_owns_keyboard(snap) -> bool:
    """Require authentic frontmost Finder, not a background Finder's menu."""
    menus = {menu.title for menu in snap.menu_bar.menus} if snap.menu_bar else set()
    owner = getattr(snap, "foreground_process", None)
    return (owner is not None and owner.named("Finder") and
            owner.type_hex == "464e4452" and owner.signature_hex == "4d414353" and
            not snap.modal_active and not getattr(snap, "front_window_is_dialog_record", False)
            and {"File", installer.FINDER_MENU} <= menus)


def activate_desktop_candidate(vnc: Any, snap) -> None:
    """Attempt activation outside measured windows; this never certifies Finder."""
    screen = snap.raw.get("screen", {})
    width, height = int(screen.get("width", 0)), int(screen.get("height", 0))
    if width <= 40 or height <= 40:
        raise siliconsheep.AcceptanceError("desktop activation lacks measured guest geometry")
    x, y = width - 20, height - 20
    for window in snap.windows:
        # Skip invisible windows and Finder's own full-screen Desktop backdrop (role="desktop",
        # contentBounds=(0, 20, width, height)), which covers the desktop click target by design.
        if not window.visible or getattr(window, "role", None) == "desktop":
            continue
        for bounds in (window.content_bounds, window.struct_bounds):
            if bounds.left <= x < bounds.right and bounds.top <= y < bounds.bottom:
                raise siliconsheep.AcceptanceError("desktop candidate overlaps a measured window")
    # UIDUMP reports guest coordinates; the ATI product canvas can be scaled
    # (640x480 guest in 800x600). Without this, an apparent desktop margin lands
    # inside the document. This click is only an attempt: fresh File/Special
    # snapshots must authenticate Finder before any filename input follows.
    uidump.sync_guest_geometry(vnc, snap)
    vnc.click_when_converged(x, y)


def quit_unmodified_viewer(vnc: Any, dump_dir: Path, proc, title: str) -> None:
    """Converge on Finder after opening this journey's unmodified text file."""
    last = None
    finder_confirmations = 0
    # Eight original 3s observations plus their 0.5s settles allowed 28s.
    # A full owned ProcessManager reply can itself take more than 3s: replacing
    # its nonce repeatedly loses valid late replies. Share that existing budget
    # across observations; neither a missing reply nor a dialog permits input.
    deadline = time.monotonic() + 28.0
    for _ in range(8):
        if proc.poll() is not None or time.monotonic() >= deadline:
            break
        try:
            last = uidump.snapshot(dump_dir, timeout=max(0.0, deadline - time.monotonic()))
        except TimeoutError:
            time.sleep(0.5)
            continue
        if time.monotonic() >= deadline:
            break  # a late reply cannot authorize Quit or count as convergence
        if finder_owns_keyboard(last):
            finder_confirmations += 1
            if finder_confirmations >= 3:
                return
            time.sleep(0.5)
            continue
        # An unreadable utility snapshot contributes no positive evidence, but
        # does not contradict earlier fresh Finder observations. Return only
        # on a fresh third positive; known foreign ownership resets/refuses.
        # Cmd-Q is safe only for the unmodified viewer we opened, never for an
        # unknown app or a save dialog. A dropped Quit must not turn subsequent
        # Finder name input into edits to the host source (observed 2026-10-04).
        front = last.front_window()
        menus = last.menu_bar.menus if last.menu_bar else []
        owner = getattr(last, "foreground_process", None)
        simpletext = (owner is not None and owner.named("SimpleText") and
                      owner.type_hex == "4150504c" and
                      any(item.text.startswith("About SimpleText")
                          for menu in menus for item in menu.items))
        if last.modal_active or getattr(last, "front_window_is_dialog_record", False):
            raise siliconsheep.AcceptanceError(
                f"unmodified viewer ownership is unmeasured before Quit:\n{last.render()}"
            )
        if not simpletext or front is None or front.title != title:
            # Quit can briefly publish zero-sized content with unreadable menus;
            # that does not identify the owning app. Attempt only bounded desktop
            # activation outside measured windows; only fresh Finder snapshots
            # can complete this transition. Never Quit an unknown visible app.
            bounds = getattr(front, "content_bounds", None)
            transient = front is None or (bounds is not None and
                (bounds.right <= bounds.left or bounds.bottom <= bounds.top))
            if transient:
                if menus:
                    finder_confirmations = 0
                if finder_confirmations == 0:
                    activate_desktop_candidate(vnc, last)
                time.sleep(0.5)
                continue
            raise siliconsheep.AcceptanceError(
                f"unmodified viewer ownership is unmeasured before Quit:\n{last.render()}"
            )
        finder_confirmations = 0
        vnc.key("super-q")
        time.sleep(0.5)
    detail = last.render() if last is not None else "no guest UI snapshot"
    raise siliconsheep.AcceptanceError(f"text viewer did not return keyboard ownership to Finder:\n{detail}")


# finder_focus_desktop budgets (#2519 mode B). The base budget and round cap are the original
# eight (3 s observation + 1 s close) rounds; the extension is new.
FOCUS_BUDGET = 32.0
FOCUS_ROUNDS = 8
FOCUS_CONFIRMATIONS = 3
# Observation-only extension, granted at most once, and only when the most recent fresh
# snapshot already showed the wanted state (qualified Finder, no visible window) and merely
# lacked its third confirmation. One recorded failure (2026-10-20, receipt-d3b) ended on a
# Desktop-only screen after Restart, with no record of whether Finder had been seen; a guest
# that is in the wanted state but answers slowly (post-Restart, loaded host) must not fail for
# lack of time, while any contradiction during the extension still fails. Sends no input.
# Same shape as the base window: at most FOCUS_ROUNDS more observations within this many seconds.
FOCUS_EXTENSION = 30.0

FOCUS_UNMEASURED = "FOCUS-UNMEASURED"
FOCUS_FOREIGN_OWNER = "FOCUS-FOREIGN-OWNER"
FOCUS_WINDOWS_REMAIN = "FOCUS-WINDOWS-REMAIN"
FOCUS_UNCONFIRMED = "FOCUS-UNCONFIRMED"


def _owner_name(snap) -> str | None:
    owner = getattr(snap, "foreground_process", None)
    if owner is None:
        return None
    try:
        return bytes.fromhex(owner.name_hex).decode("mac_roman", "replace")
    except (AttributeError, ValueError, TypeError):
        return "Finder" if owner.named("Finder") else "<unreadable>"


def classify_focus_failure(trail: list[dict]) -> tuple[str, str]:
    """Name a finder_focus_desktop failure from its per-round trail. Pure.

    Keys on the LAST measured round (a reply inside the budget); earlier rounds are context.
    Not established: why the owner was foreign, or why Cmd-W did not close a window.
    """
    measured = [r for r in trail if r.get("state") not in ("no-reply", "late")]
    if not measured:
        return FOCUS_UNMEASURED, f"no owned UI reply inside the budget ({len(trail)} round(s))"
    last = measured[-1]
    seen = sum(1 for r in measured if r["state"] == "finder-clear")
    if last["state"] == "finder-clear":
        return FOCUS_UNCONFIRMED, (f"Finder owned an empty desktop in {seen} round(s) but not "
                                   f"{FOCUS_CONFIRMATIONS} consecutive")
    if last["state"] == "finder-windows":
        return FOCUS_WINDOWS_REMAIN, f"Finder still shows {last.get('visible')} after Cmd-W"
    return FOCUS_FOREIGN_OWNER, (f"keyboard owner {last.get('owner')!r} menus "
                                 f"{last.get('menus')} is not authenticated Finder")


def finder_focus_desktop(vnc: Any, dump_dir: Path, proc, *, failure_dir: Path | None = None,
                         site: str = "focus") -> None:
    """Close Finder windows and authenticate desktop keyboard ownership.

    Converges on THREE consecutive fresh snapshots of authenticated Finder with no visible
    window, within FOCUS_ROUNDS rounds and FOCUS_BUDGET seconds. If that window closes while
    the latest fresh snapshot shows exactly that wanted state, one observation-only extension
    of the same shape follows (FOCUS_EXTENSION). A failure names its state (FOCUS-*), and with
    `failure_dir` writes a screenshot, the last render and the per-round trail (#2519).
    """
    last = None
    finder_confirmations = 0
    inputs = 0
    trail: list[dict] = []
    extended = False
    started = time.monotonic()
    # Preserve the original maximum eight (3s observation + 1s close) rounds, but let an owned
    # reply finish within the shared window. Short per-query cutoffs can starve the three
    # fresh Finder confirmations even on Desktop.
    deadline = started + FOCUS_BUDGET
    rounds_left = FOCUS_ROUNDS
    while proc.poll() is None:
        if time.monotonic() >= deadline or rounds_left <= 0:
            measured = [r for r in trail if r["state"] not in ("no-reply", "late")]
            if (extended or finder_confirmations == 0 or not measured
                    or measured[-1]["state"] != "finder-clear"):
                break
            extended = True
            deadline = time.monotonic() + FOCUS_EXTENSION
            rounds_left = FOCUS_ROUNDS
            print(f"shared-folder: {site}: Finder seen on an empty desktop "
                  f"{finder_confirmations}/{FOCUS_CONFIRMATIONS}; observing up to "
                  f"{FOCUS_EXTENSION:.0f}s more (no input)", flush=True)
        rounds_left -= 1
        try:
            last = uidump.snapshot(dump_dir, timeout=max(0.0, deadline - time.monotonic()))
        except TimeoutError:
            trail.append({"t": round(time.monotonic() - started, 2), "state": "no-reply"})
            time.sleep(0.5)
            continue
        if time.monotonic() >= deadline:
            # no close/activation input or success from expired authority
            trail.append({"t": round(time.monotonic() - started, 2), "state": "late"})
            continue
        visible = [
            window for window in last.windows
            if window.visible and window.role != "desktop" and not window.suspect
            and window.content_bounds.right > window.content_bounds.left
            and window.content_bounds.bottom > window.content_bounds.top
        ]
        owns = finder_owns_keyboard(last)
        trail.append({
            "t": round(time.monotonic() - started, 2), "ticks": uidump._ticks(last),
            "state": ("finder-clear" if owns and not visible else
                      "finder-windows" if owns else "not-finder"),
            "owner": _owner_name(last),
            "menus": [m.title for m in last.menu_bar.menus] if last.menu_bar else None,
            "visible": [getattr(w, "title", "?") for w in visible],
        })
        if owns:
            if not visible:
                finder_confirmations += 1
                if finder_confirmations >= FOCUS_CONFIRMATIONS:
                    return
                time.sleep(0.5)
                continue
            finder_confirmations = 0
            if extended:
                break  # the extension observes only; a contradiction ends it
            inputs += 1
            vnc.key("super-w")
            time.sleep(1.0)
            continue
        if (visible or last.modal_active or getattr(last, "front_window_is_dialog_record", False)):
            # An empty window list describes only the current process. Never
            # close/type in another app or infer Finder from window absence.
            raise siliconsheep.AcceptanceError(
                f"Finder does not own desktop navigation:\n{last.render()}"
            )
        # A zero-sized Control Strip/Folder Actions utility can own the menu
        # bar. Click the desktop below the ordinary upper-right volume icons,
        # then require a NEW Special-menu snapshot; the click itself proves
        # nothing about keyboard ownership.
        if last.menu_bar and last.menu_bar.menus:
            finder_confirmations = 0
        if extended:
            break  # the extension observes only; a contradiction ends it
        # Missing menu readout scores zero, not a contradictory owner. Once
        # Finder has been positively seen, observe until another positive or a
        # real contradiction; repeating activation would change that context.
        if finder_confirmations == 0:
            inputs += 1
            activate_desktop_candidate(vnc, last)
        time.sleep(0.5)
    detail = last.render() if last is not None else "no guest UI snapshot"
    verdict, reason = classify_focus_failure(trail)
    where = ""
    if failure_dir is not None:
        where = "; receipt=" + str(_write_focus_failure(
            vnc, Path(failure_dir), site=site, verdict=verdict, reason=reason, trail=trail,
            last=last, inputs=inputs, extended=extended,
            elapsed=time.monotonic() - started))
    raise siliconsheep.AcceptanceError(
        f"Finder baseline windows did not close before desktop navigation "
        f"(verdict={verdict}: {reason}; inputs={inputs}; rounds={len(trail)}; "
        f"extended={extended}){where}:\n{detail}"
    )


def _write_focus_failure(vnc, failure_dir: Path, *, site, verdict, reason, trail, last,
                         inputs, extended, elapsed) -> Path:
    failure_dir.mkdir(parents=True, exist_ok=True)
    index = 1
    while (failure_dir / f"focus-failure-{index:02d}-{site}.json").exists():
        index += 1
    stem = failure_dir / f"focus-failure-{index:02d}-{site}"
    files = {}
    try:
        vnc.capture(str(stem.with_suffix(".png")))
        files["screenshot"] = str(stem.with_suffix(".png"))
    except Exception as error:  # a failed capture must not mask the focus failure
        files["screenshotError"] = f"{type(error).__name__}: {error}"
    if last is not None:
        stem.with_suffix(".txt").write_text(last.render() + "\n")
        files["snapshot"] = str(stem.with_suffix(".txt"))
    receipt = {
        "schemaVersion": 1, "site": site, "outcome": "FAIL", "verdict": verdict,
        "reason": reason, "inputs": inputs, "extended": extended,
        "elapsedSeconds": round(elapsed, 3), "rounds": trail, "artifacts": files,
        "claimBoundary": ("states of fresh owned snapshots only; does not establish why the "
                          "owner was foreign or why a close was not acted on"),
    }
    stem.with_suffix(".json").write_text(json.dumps(receipt, indent=2) + "\n")
    return stem.with_suffix(".json")


def clear_stale_guest_copy(shared: Path) -> None:
    """Remove a previous attempt's guest copy so this run starts from the documented state.

    The rename target is a fixed name. A resumed `shared-folder` therefore inherits its own
    earlier output, and the round trip is no longer proving what it claims to prove. Only this
    journey's own output name is touched, inside this run's own shared folder.
    """
    stale = shared / GUEST_NAME
    if stale.exists():
        stale.unlink()
        print(f"cleared a previous attempt's {GUEST_NAME} from the shared folder", flush=True)


def require_unix_owner(ui: Path, *, timeout: float = 10.0) -> None:
    # Match the owned snapshot's normal observation envelope; a full census
    # can exceed 3s. Callers with a transition deadline pass its remainder.
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = uidump.snapshot(ui, timeout=max(0.0, deadline - time.monotonic()))
        if time.monotonic() >= deadline:
            break
        front = last.front_window()
        if finder_owns_keyboard(last) and front is not None:
            if front.title == "Unix":
                return
            # ExtFS publishes the complete data fork before Finder closes its
            # copy-progress window. Host file size therefore does not authorize
            # rename input. Only observe this fixed-profile Finder progress
            # window with Unix behind it; never dismiss it or accept other owners.
            if (front.title.strip() == 'Copy to “Unix”' and
                    last.find(title="Unix", visible=True)):
                time.sleep(min(0.2, max(0.0, deadline - time.monotonic())))
                continue
        detail = last.render()
        raise siliconsheep.AcceptanceError(
            f"shared-folder input requires foreground Finder's Unix window:\n{detail}")
    detail = last.render() if last is not None else "no guest UI snapshot"
    raise siliconsheep.AcceptanceError(
        f"Finder copy did not return to Unix within {timeout}s:\n{detail}")


def duplicate_with_convergence(vnc: Any, shared: Path, *, ui: Path | None = None, timeout: float = 90.0,
                               settle: float = 20.0) -> Path:
    """Type-to-select the source and Duplicate it, re-issuing while nothing appears.

    Both halves are ordinary guest input and either can be dropped -- one run typed the name,
    pressed Cmd-D, and no copy was ever created, which `wait_for_duplicate` could only report as
    "produced no complete host file" after burning its whole 30s budget. The host directory is
    the observable, so re-issuing is gated on it: once a copy exists this returns and never types
    again.
    """
    attempts = 0
    deadline = time.monotonic() + timeout
    while True:
        if ui is not None:
            require_unix_owner(ui, timeout=max(0.0, deadline - time.monotonic()))
        if time.monotonic() >= deadline:
            break
        vnc.type_text(SOURCE_NAME, delay=0.06)
        time.sleep(2.0)
        vnc.key("super-d")
        attempts += 1
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        try:
            return wait_for_duplicate(shared, timeout=min(settle, remaining))
        except siliconsheep.AcceptanceError as error:
            # Ambiguity is a real failure -- more than one candidate means the guest did too
            # much, not too little, and repeating would compound it.
            if "ambiguous" in str(error):
                raise
    raise siliconsheep.AcceptanceError(
        f"Finder Duplicate produced no complete host file after {attempts} attempt(s) in "
        f"{timeout:.0f}s"
    )


def finder_duplicate_and_rename(vnc: Any, shared: Path, *, ui: Path | None = None) -> str:
    # The Unix Finder window is frontmost. Type-to-select the host file, then use Finder's
    # Duplicate command. The output file itself is only a convergence observable here; its bytes
    # are not trusted until both guest processes have shut down.
    duplicate = duplicate_with_convergence(vnc, shared, ui=ui)

    # Mac OS 9 Finder leaves the *source* selected after Duplicate. Explicitly type-select the
    # host-observed copy name before entering label editing; otherwise this silently renames the
    # source and weakens the preservation proof.
    if ui is not None:
        require_unix_owner(ui)
    vnc.type_text(duplicate.name, delay=0.06)
    time.sleep(2.0)
    vnc.key("enter")
    time.sleep(1.0)
    vnc.key("super-a")
    vnc.type_text(GUEST_NAME, delay=0.06)
    vnc.key("enter")
    wait_for_file(shared / GUEST_NAME, len(SOURCE_BYTES))
    if duplicate.exists():
        raise siliconsheep.AcceptanceError(
            f"guest rename left the Finder duplicate at its old name {duplicate.name!r}"
        )
    return duplicate.name


def _main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path,
                        default=Path(os.environ.get(
                            "NS_E2E_NEWWORLD_IMPORT", imported.DEFAULT_SOURCE)))
    parser.add_argument("--work", type=Path)
    parser.add_argument("--existing-library", type=Path)
    parser.add_argument("--existing-vm-id")
    parser.add_argument("--shared", type=Path)
    parser.add_argument("--package-binary", type=Path, default=installer.PACKAGED_BINARY)
    parser.add_argument("--emulator", type=Path, default=installer.EMULATOR)
    args = parser.parse_args(argv)

    if bool(args.existing_library) != bool(args.existing_vm_id):
        raise siliconsheep.AcceptanceError(
            "--existing-library and --existing-vm-id must be supplied together"
        )
    source = args.source.expanduser().resolve()
    if not args.existing_library and not source.is_file():
        raise siliconsheep.AcceptanceError(
            f"installed 9.2.2 import source is absent: {source}; set NS_E2E_NEWWORLD_IMPORT"
        )
    work = args.work or Path(tempfile.mkdtemp(prefix="siliconsheep-shared-folder-e2e-"))
    work.mkdir(parents=True, exist_ok=True)
    artifacts = work / "artifacts"
    ui = work / "ui"
    library = (args.existing_library.resolve() if args.existing_library else work / "VMs")
    shared = (args.shared.resolve() if args.shared else work / "shared")
    for path in (artifacts, ui, shared):
        path.mkdir(exist_ok=True)
    sleep_alert_path = artifacts / "powerbook-sleep-alert.json"
    sleep_alert_path.unlink(missing_ok=True)
    host_source = shared / SOURCE_NAME
    guest_copy = shared / GUEST_NAME
    host_source.write_bytes(SOURCE_BYTES)
    # A resumed run inherits its own earlier output under the same fixed name, which would let
    # the round trip "pass" on a file the previous attempt made.
    clear_stale_guest_copy(shared)
    source_disk_sha = imported.sha256(source) if not args.existing_library else None

    adapter = siliconsheep.PackagedAcceptance(
        args.package_binary, library, emulator=args.emulator,
    )
    # #29: the SDL3 Console opens no VNC listener; this process drives the guest over RPC/SHM
    # as the engine's console owner (the app checks this PID is its parent).
    adapter.console_owner_pid = os.getpid()
    created = None
    if args.existing_library:
        vm_id = str(args.existing_vm_id)
        profiles = read_manifest(library)
        if len(profiles) != 1 or profiles[0].get("id") != vm_id:
            raise siliconsheep.AcceptanceError(
                "existing shared-folder run requires exactly the requested isolated VM"
            )
    else:
        request = work / "create.json"
        imported.create_request(request, source)
        created = adapter.create(request)
        vm_id = str(created["profile"]["id"])
        # Standalone shared-folder lane pins SheepSSL off; --existing-library keeps golden-path's default (#3757).
        adapter.set_sheepssl(vm_id, "off")
    vm_home = library / vm_id
    if not args.existing_library:
        connected = adapter.set_shared_folder(vm_id, shared)["setting"]
        if connected != {"connected": True, "path": str(shared.resolve())}:
            raise siliconsheep.AcceptanceError(
                f"packaged shared-folder setter returned an unexpected contract: {connected}"
            )
    pref_lines = (vm_home / "prefs").read_text().splitlines()
    if [line for line in pref_lines if line.startswith("extfs ")] != [f"extfs {shared.resolve()}"]:
        raise siliconsheep.AcceptanceError("packaged setter did not persist one canonical ExtFS path")
    if created is not None:
        (artifacts / "created.json").write_text(json.dumps(created, indent=2) + "\n")

    previous_log = None
    if args.existing_library:
        try:
            previous_log = (vm_home / "last_run.log").resolve(strict=True)
        except OSError:
            pass
    proc = adapter.launch(vm_id, {
        **siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY, **stage_overlays(ui),
    })
    opens = OpenLedger(artifacts)
    installer.ACTIVE_LAUNCHES.append((proc, vm_home))
    reader = run_newworld.OutputReader(proc)
    first_log = (installer.wait_for_new_packaged_boot_log(
        vm_home, previous_log, proc, timeout=60.0, expected_generation=1,
    ) if previous_log is not None else installer.wait_for_packaged_boot_log(
        vm_home, proc, timeout=45.0,
    ))
    if first_log is None:
        raise siliconsheep.AcceptanceError("shared-folder boot did not publish a boot log")
    first_text, first_ready = run_newworld.wait_for_text(
        first_log, "[READY] desktop settled", 180.0, proc,
    )
    if first_ready is None or "[SYSV] osVersion=0x0922" not in first_text:
        raise siliconsheep.AcceptanceError("shared-folder boot did not reach Mac OS 9.2.2 Finder")
    laptop_golden = os.environ.get("NS_SILICONSHEEP_UI_TEST_MACHINE_TYPE") == "laptop"
    if laptop_golden and "[MACHINE-FORM] form_factor=laptop model=PowerBook3,2 via=pmu " not in first_text:
        raise siliconsheep.AcceptanceError("shared-folder boot did not use the PowerBook profile")
    if created is not None:  # only a Mac this lane created; an existing library may predate #2759
        native = native_nvram.app_default_witness(adapter.profile(vm_id)["profile"],
                                                       first_log.read_text(errors="replace"))
        (artifacts / "native-nvram.json").write_text(json.dumps(native, indent=2) + "\n")
        if not native["ok"]:
            raise siliconsheep.AcceptanceError(native["reason"])
    first_text, extfs_ready = run_newworld.wait_for_text(
        first_log, EXTFS_MOUNTED_MARKER, 30.0, proc,
    )
    if extfs_ready is None:
        raise siliconsheep.AcceptanceError(
            "shared-folder boot reached Finder but did not mount the ExtFS Unix volume"
        )
    if laptop_golden and "[EXTFS-SINGLE-OWNER] VERIFIED " not in first_text:
        raise siliconsheep.AcceptanceError("PowerBook boot did not mount through the single-owner driver")
    first_socket = installer.packaged_rpc_socket(first_log.read_text(errors="replace"))
    if first_socket is None:
        raise siliconsheep.AcceptanceError("shared-folder boot log has no unique RPC listener")
    vnc = installer.packaged_console(first_socket)
    if not args.existing_library:
        # Import medium: it has no Setup Assistant startup item (see quit_first_boot_assistant).
        installer.quit_first_boot_assistant(vnc, ui, proc, first_log, required=False)
    optical.wait_for_installed(adapter, vm_id)

    finder_focus_desktop(vnc, ui, proc, failure_dir=artifacts,
                         site="first-boot-focus")
    unix = opens.open(vnc, ui, proc, "Unix", site="first-boot-open",
                      container_reissue=UNIX_REISSUES)
    (artifacts / "01-unix-volume.txt").write_text(unix.render() + "\n")
    opened_source = open_journey_document(opens, vnc, ui, proc, shared, SOURCE_NAME,
                                          site="first-boot-source")
    (artifacts / "02-host-source-open.txt").write_text(opened_source.render() + "\n")
    vnc.capture(str(artifacts / "02-host-source-open.png"))
    # Quit the unmodified viewer before returning to Finder. Leaving SimpleText alive behind the
    # Unix window makes a later empty-desktop click land in its document and corrupt the source.
    quit_unmodified_viewer(vnc, ui, proc, SOURCE_NAME)
    if host_source.read_bytes() != SOURCE_BYTES:
        raise siliconsheep.AcceptanceError("host source changed while its unmodified viewer was open")
    duplicate_name = finder_duplicate_and_rename(vnc, shared, ui=ui)
    # Reopen the volume so Finder enumerates the just-renamed host entry before type-to-select.
    # Acting immediately in the old icon view can retain the source/desktop selection even though
    # ExtFS has already published the new pathname on the host.
    finder_focus_desktop(vnc, ui, proc, failure_dir=artifacts,
                         site="first-boot-refocus")
    opens.open(vnc, ui, proc, "Unix", site="first-boot-reopen", container_reissue=UNIX_REISSUES)
    opened_copy = open_journey_document(opens, vnc, ui, proc, shared, GUEST_NAME,
                                        site="first-boot-copy")
    (artifacts / "03-guest-copy-open.txt").write_text(opened_copy.render() + "\n")
    vnc.capture(str(artifacts / "03-guest-copy-open.png"))
    quit_unmodified_viewer(vnc, ui, proc, GUEST_NAME)
    finder_focus_desktop(vnc, ui, proc, failure_dir=artifacts,
                         site="first-boot-final-focus")

    # Use the established semantic Finder restart driver. It first verifies Special -> Restart is
    # enabled in UIDUMP, then selects the measured fixed-profile menu row over authentic VNC/ADB.
    # Converge on the selection rather than firing it once. A run selected Restart, the drag was
    # dropped, and the journey then waited 120s for a `restarted` event the guest was never going
    # to send -- the guest log shows Finder sitting at its `Unix` window for the whole window.
    # Re-issuing is gated on the supervisor's own event, so a selection that landed is never
    # repeated.
    accepted_events = ("restarted", "vm-samepid-restarted")

    def restart_began() -> bool:
        return any(event.get("event") in accepted_events
                   for event in siliconsheep.parse_events(reader.text()))

    sleep_alert = None
    last_sleep_click = 0.0
    def acknowledge_sleep_alert(snap):
        nonlocal sleep_alert, last_sleep_click
        dialog = powerbook_sleep_dialog(snap)
        if dialog is None:
            return False
        if sleep_alert is None:
            sleep_alert = {"text": POWERBOOK_SLEEP_ALERT, "bootLog": str(first_log), "attempts": []}
            sleep_alert_path.write_text(json.dumps(sleep_alert, indent=2) + "\n")
        elif len(sleep_alert["attempts"]) >= 2 or time.monotonic() - last_sleep_click < 1.5:
            return True
        item = uidump.find_item(dialog, text="OK", type="button", default=True, actionable=True)
        uidump.sync_guest_geometry(vnc, snap)
        x, y = item.rect.center
        vnc.move(x, y, settle=0)

        def cursor_at_ok():
            point = vnc.cursor_point()
            return (point is not None and item.rect.left <= point[0] < item.rect.right
                    and item.rect.top <= point[1] < item.rect.bottom)

        # A press during pointer travel could hit the adjacent Shut Down button.
        until = time.monotonic() + 2.0
        while time.monotonic() < until and not cursor_at_ok():
            time.sleep(0.05)
        if not cursor_at_ok():
            raise siliconsheep.AcceptanceError("guest cursor did not reach the PowerBook sleep alert's OK button")
        fresh = uidump.snapshot(ui, timeout=2.0)
        fresh_dialog = powerbook_sleep_dialog(fresh)
        if fresh_dialog is None:
            return True
        fresh_item = uidump.find_item(fresh_dialog, text="OK", type="button", default=True, actionable=True)
        if fresh_item.rect != item.rect or not cursor_at_ok():
            return True
        attempt = {"snapshotNonce": fresh.nonce, "guestTicks": fresh.raw.get("ticks"), "action": "none"}
        sleep_alert["attempts"].append(attempt)
        sleep_alert_path.write_text(json.dumps(sleep_alert, indent=2) + "\n")
        # A quick tap left this alert visible on the PowerBook. Hold through a
        # guest event poll and requalify the alert before any retry.
        vnc.held_click(x, y, settle=0, hold=0.5)
        last_sleep_click = time.monotonic()
        attempt["action"] = "OK submitted"
        sleep_alert_path.write_text(json.dumps(sleep_alert, indent=2) + "\n")
        print(f"PowerBook guest sleep alert: submitted OK; evidence={sleep_alert_path}", flush=True)
        return True

    run_newworld_restart._finder_restart(
        vnc, ui, confirm=restart_began,
        acknowledge_alert=acknowledge_sleep_alert if laptop_golden else None,
        review_menu=laptop_golden,
    )
    # Still assert through await_restart: it reports the event stream with exit codes, which is
    # what separates "the menu never took" from "the emulator exited by a path the supervisor
    # does not count as a restart".
    installer.await_restart(vm_home, proc, reader, None, 1, "Finder")
    if sleep_alert is not None:
        sleep_alert["finderRestartConfirmed"] = True
        sleep_alert_path.write_text(json.dumps(sleep_alert, indent=2) + "\n")
    restart_log = installer.wait_for_new_packaged_boot_log(
        vm_home, first_log, proc, timeout=60.0, expected_generation=2,
    )
    if restart_log is None:
        raise siliconsheep.AcceptanceError("Restart did not publish a distinct boot log")
    restart_text, restart_ready = run_newworld.wait_for_text(
        restart_log, "[READY] desktop settled", 180.0, proc,
        expected_count=2,
    )
    if restart_ready is None or "[SYSV] osVersion=0x0922" not in installer.post_restart_slice(restart_text):
        raise siliconsheep.AcceptanceError("restarted guest did not return to 9.2.2 Finder")
    # The first boot waits for the ExtFS mount before any Finder input; the restarted boot used
    # to wait only for [READY] (#2519 rec. 3). Same marker and budget, its own error, so a
    # volume that is not mounted yet cannot be scored as Finder ignoring an Open of `Unix`.
    # Not established by this wait: that Finder has drawn the volume icon.
    restart_text, restart_extfs = run_newworld.wait_for_text(
        restart_log, EXTFS_MOUNTED_MARKER, 30.0, proc,
        expected_count=2,
    )
    if restart_extfs is None:
        raise siliconsheep.AcceptanceError(
            f"{RESTART_EXTFS_ERROR}: restarted guest reached Finder but "
            f"{EXTFS_MOUNTED_MARKER!r} did not appear within 30s"
        )
    if laptop_golden and "[EXTFS-SINGLE-OWNER] VERIFIED " not in installer.post_restart_slice(restart_text):
        raise siliconsheep.AcceptanceError("PowerBook Restart did not mount through the single-owner driver")
    restart_socket = installer.packaged_rpc_socket(restart_log.read_text(errors="replace"))
    if restart_socket is None:
        raise siliconsheep.AcceptanceError("restarted boot log has no unique RPC listener")
    second_vnc = installer.packaged_console(restart_socket)
    finder_focus_desktop(second_vnc, ui, proc, failure_dir=artifacts,
                         site="restart-focus")
    opens.open(second_vnc, ui, proc, "Unix", site="restart-open", container_reissue=UNIX_REISSUES)
    reopened = open_journey_document(opens, second_vnc, ui, proc, shared, GUEST_NAME,
                                     site="restart-copy")
    (artifacts / "04-restarted-copy-open.txt").write_text(reopened.render() + "\n")
    second_vnc.capture(str(artifacts / "04-restarted-copy-open.png"))
    quit_unmodified_viewer(second_vnc, ui, proc, GUEST_NAME)
    finder_focus_desktop(second_vnc, ui, proc, failure_dir=artifacts,
                         site="restart-final-focus")
    installer.stop_authentically(vm_home, proc, boot_log=restart_log)

    first_final = first_log.read_text(errors="replace")
    restart_final = restart_log.read_text(errors="replace")
    if reset_ack_count(first_final) < 1:
        raise siliconsheep.AcceptanceError("first boot lacks authentic guest RESET evidence")
    if powerdown_ack_count(installer.post_restart_slice(restart_final)) < 1:
        raise siliconsheep.AcceptanceError("restarted boot lacks authentic guest POWERDOWN evidence")
    if not guest_copy.is_file():
        raise siliconsheep.AcceptanceError("guest-created copy disappeared after shutdown")
    source_after = host_source.read_bytes()
    guest_after = guest_copy.read_bytes()
    if source_after != SOURCE_BYTES or guest_after != SOURCE_BYTES:
        raise siliconsheep.AcceptanceError(
            "ExtFS round trip did not preserve the exact host-originated data fork"
        )
    if source_disk_sha is not None and imported.sha256(source) != source_disk_sha:
        raise siliconsheep.AcceptanceError("shared-folder lifecycle changed its import source disk")

    disconnected = adapter.disconnect_shared_folder(vm_id)["setting"]
    if disconnected != {"connected": False, "path": None}:
        raise siliconsheep.AcceptanceError("packaged Disconnect returned an unexpected contract")
    disconnected_extfs = [
        line for line in (vm_home / "prefs").read_text().splitlines()
        if line.startswith("extfs ")
    ]
    if disconnected_extfs != ["extfs false"]:
        raise siliconsheep.AcceptanceError(
            "Disconnect did not persist the explicit ExtFS-off preference"
        )

    evidence = {
        "schemaVersion": 1,
        "verdict": "PASS",
        "sharedFolder": str(shared.resolve()),
        "source": {"name": SOURCE_NAME, "size": len(SOURCE_BYTES),
                   "sha256": sha256_bytes(source_after)},
        "guestCopy": {"name": GUEST_NAME, "finderDuplicateName": duplicate_name,
                      "size": len(guest_after), "sha256": sha256_bytes(guest_after)},
        "logs": {"first": str(first_log), "restart": str(restart_log)},
        "bootLogReceipts": {
            "first": fast_path.receipts(first_final, runner="siliconsheep-shared-folder (first)"),
            "restart": fast_path.receipts(restart_final, runner="siliconsheep-shared-folder (restart)"),
        },
        "lifecycle": {"finder922": True, "hostSourceOpenedInGuest": True,
                      "guestDuplicateRenamed": True, "authenticRestart": True,
                      "copyReopenedAfterRestart": True, "authenticPowerDown": True,
                      "disconnectedAfterRun": True},
        "finderOpens": opens.entries,
        "reissuedOpens": sum(1 for entry in opens.entries if len(entry.get("issues") or []) > 1),
        "wrongDocumentRecoveries": sum(1 for entry in opens.entries if entry.get("recovery")),
        "powerbookSleepAlert": sleep_alert,
        "diagnostics": {"NS_ADB_KEY_TRACE": "1"},
        "claimBoundary": "ordinary data fork only; no resource-fork or Finder-metadata claim",
        "webviewConfigured": bool(args.existing_library),
        "noForge": (
            "The harness created only host523.txt before launch. It did not create, copy, rename, "
            "or rewrite guest523.txt; Finder operated the real ExtFS volume. Host byte comparison "
            "for final acceptance ran after both emulator processes completed; a live source "
            "guard also refused viewer-induced edits before Duplicate."
        ),
    }
    (artifacts / "lifecycle.json").write_text(json.dumps(evidence, indent=2) + "\n")
    print(f"PASS: packaged ExtFS byte-preserving round trip across Restart; artifacts={artifacts}")
    return 0


def main(argv: list[str] | None = None) -> int:
    # Backend A sees the current idle process, which need not receive keyboard
    # input. Include this journey's semantic helpers in the qualified protocol;
    # do not silently add guest queries to other runners or RPC.
    with uidump.foreground_snapshots():
        return _main(argv)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    finally:
        installer.cleanup_active_launches()
        vnc_driver.shutdown()
