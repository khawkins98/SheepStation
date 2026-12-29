"""Guard the TestOut probe journey. A stopped journal remains the result witness."""
from __future__ import annotations

from pathlib import Path
import re

from . import finder, guards, uidump, waits


def prepare_run(run_dir: Path) -> None:
    # A previous PASS or exported journal must not survive a missing guest
    # write. The caller may reserve an empty directory before launch.
    run_dir.mkdir(parents=True, exist_ok=True)
    if any(run_dir.iterdir()):
        raise FileExistsError(f"Probe output is not empty: {run_dir}")


def _unexpected_dialog(ctx):
    # Probes in this pipeline have no interactive dialogs. Even a dialog
    # without an actionable button must not receive the probe's quit key.
    snap = ctx.snapshot
    if snap is not None and (snap.modal_active or snap.front_window_is_dialog_record
                             or (snap.front_window() and snap.front_window().is_dialog)):
        return [guards.GuardFinding("probe", "fatal", "FAIL", "unexpected-dialog",
                                    "Unrelated dialog during probe journey. No dismissal attempted.")]
    return []


def pipeline():
    return guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard(), _unexpected_dialog])


def drive_probe(guest, driver, app_name: str, title_re: re.Pattern, finder_return_re: re.Pattern,
                *, completion_timeout: float) -> dict:
    """Require the probe's own live completion window and a dispatch-relative event."""
    finder.open_path(driver, ("TestOut",), focus_desktop=True, timeout=35.0,
                     settle_restore=waits.DEFAULT_RESTORE_SETTLE_S)

    def cursor():
        return len(guest.log_text())

    offset = finder.dispatch_open(driver, app_name, parent_title="TestOut",
                                  cursor=cursor, timeout=45.0, clear=False)
    match = None

    def completed(snap):
        nonlocal match
        owner = snap.foreground_process
        if not owner or not owner.named(app_name):
            return False
        match = title_re.search(guest.log_text()[offset:])
        return bool(match and finder.front_window_matches(
            snap, title=match.group(1), require_finder=False))

    # The former two waits allowed 45s for launch, then a probe-specific
    # completion budget. Dispatch and this wait stay outside measured work.
    driver.wait_for(completed, timeout=45.0 + completion_timeout, step=f"{app_name} completion")
    quit_offset = cursor()
    driver.type_text("q", delay=0.02)

    def returned(snap):
        return (uidump.qualified_finder_owner(snap)
                and finder_return_re.search(guest.log_text()[quit_offset:]) is not None)

    driver.wait_for(returned, timeout=40.0, step=f"{app_name} returned to Finder")
    finder.close_to_desktop(driver, timeout=25.0)
    return {"title": match.group(1), "done_ticks": int(match.group(2))}


def acknowledge_setup(driver, initial, app_name: str, expected_phrase: str):
    """Only acknowledge the same Hosted OpenGL setup alert after any capture delay."""
    def identity(snap):
        front = snap.front_window()
        owner = snap.foreground_process
        if not (owner and owner.named(app_name) and snap.nonce and front
                and front.active and front.visible and not front.suspect
                and snap.front_window_is_dialog_record is True and front.is_dialog
                and front._d.get("ptr")):
            raise RuntimeError("Unexpected Hosted OpenGL dialog or owner")
        return owner.psn, front._d["ptr"]

    before = identity(initial)
    # StandardAlert text may be absent from the DITL. Request live static
    # text only on setup media, never during a reference or timing capture.
    with uidump.foreground_snapshots(), uidump.dialog_text_snapshots():
        fresh = driver.snapshot()
    if fresh.nonce == initial.nonce or identity(fresh) != before:
        raise RuntimeError("Hosted OpenGL completion dialog changed")
    front = fresh.front_window()
    button = uidump.default_button(front)
    if not button or button.type != "button" or button.text != "OK":
        raise RuntimeError("Missing actionable Hosted OpenGL default OK")
    texts = uidump.qualified_dialog_text(fresh, front)
    if not texts or texts[0] != expected_phrase:
        raise RuntimeError("Unexpected Hosted OpenGL setup message")
    driver.key("return")
    return texts
