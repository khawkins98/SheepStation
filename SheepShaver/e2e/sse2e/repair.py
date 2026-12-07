"""Host-side Disk First Aid completed-alert detection and dismissal.

With the in-emulator gate (NS_AUTO_CONFIRM_REPAIR) default-on, this module is no longer the
primary dismissal mechanism -- it is the independent second detection method. A host-side
dismissal firing now means the in-emulator gate FAILED, so `check_and_dismiss` reports loudly
rather than silently papering over the regression.
"""
from __future__ import annotations

import json
from pathlib import Path

import imagehash
from PIL import Image

from . import uidump


REPAIR_DIALOG_HASH = imagehash.hex_to_hash(
    "f4552b7fc2be855a9544d605ad41c0a035007a247a036e9bc3f8b57e176ecbf5")
REPAIR_DONE_HASH = imagehash.hex_to_hash("fa918c67811a966f")

# Bound on host-side dismiss attempts before we stop trusting the loop and fail loudly instead
# of polling forever. Matches the original pre-consolidation cap.
MAX_DISMISS_ATTEMPTS = 4

# The completed alert's Done button in the fixed 640x480 layout the visual fallback recognizes
# (there is no UIDUMP rect to click when the button was found by pixel hash, not by name).
_VISUAL_DONE_POINT = (500, 263)


class DiskRepairStuckError(RuntimeError):
    """A completed Disk First Aid alert would not clear within MAX_DISMISS_ATTEMPTS dismissals.

    Distinct from a generic "did not reach settled Finder" timeout so a stuck alert is diagnosed
    immediately instead of producing ~MAX_DISMISS_ATTEMPTS x (poll interval) of identical
    WARNING lines followed by an unrelated-looking boot timeout.
    """


def completed_disk_repair_button(snap: uidump.Snapshot):
    """Return the completed Disk First Aid alert's Done button, never an active repair.

    #848: `ui_introspect.cpp` serializes static-text items straight from the inline DITL
    resource bytes, which never change at runtime (the live text lives in the item's Handle,
    e.g. via SetDialogItemText/ParamText) -- so a joined-item-text scan for "repairs completed
    successfully" can never actually match and this detector was silently dead. `ui_introspect.cpp`
    DOES report the default button's title live (read from the ControlRecord), and that title
    flips Stop -> Done on completion, so the button title is the primary completion signal here,
    mirroring the C++ fix in disk_repair_text.h's repair_alert_is_confirmable() (#852). The
    inline-phrase text match is kept only as a secondary/alternative signal in case a future ROM
    build does make the status text live. This function must stay in step with
    disk_repair_text.h -- both are independent detectors for the same alert, and if either one's
    signal goes dead the other must still catch it.
    """
    dialog = snap.front_dialog()
    if dialog is None:
        return None
    text = " ".join([dialog.title, *(item.text for item in dialog.items)]).lower()
    repair_identity = "disk first aid" in text or "not shut down properly" in text
    if not repair_identity:
        return None
    try:
        default_button = uidump.find_item(dialog, type="button", default=True)
    except AssertionError:
        default_button = None
    completed_by_button = (
        default_button is not None and default_button.text.strip().lower() == "done")
    completed_by_text = (
        "verification and repairs completed successfully" in text
        or "repairs completed successfully" in text
    )
    if not (completed_by_button or completed_by_text):
        return None
    if default_button is not None:
        return default_button
    try:
        return uidump.find_item(dialog, text="Done", type="button")
    except AssertionError:
        return None


def is_completed_disk_repair_frame(path: Path, *, on_unsupported_size=None) -> bool:
    """Recognize the fixed 640x480 completed-repair frame while UIDUMP is blocked.

    The signature is a grayscale perceptual hash of the guest-only dialog crop,
    calibrated from two independently captured completed alerts with different
    desktop palettes. It is paired with the Done-button crop and a neutral-light
    dialog-area check; ordinary Finder and Photoshop frames are over 100 hash
    bits away (acceptance radius 16).

    The hashes are calibrated ONLY at 640x480 -- there are no captures at any other size to
    recalibrate against. A frame at another resolution (e.g. the 800x600 the e2e template
    actually boots) cannot be evaluated at all, so this declines rather than guessing. Declining
    is NOT the same as a negative match: a caller relying on this as the sole fallback would
    silently never see it fire. `on_unsupported_size`, if given, is called once per invocation
    with the frame's actual `(width, height)` so a caller polling in a loop can log the
    resolution mismatch once per run instead of staying silent (see check_and_dismiss).
    """
    try:
        with Image.open(path) as source:
            image = source.convert("RGB")
    except (OSError, ValueError):
        return False
    if image.size != (640, 480):
        if on_unsupported_size is not None:
            on_unsupported_size(image.size)
        return False
    dialog = image.crop((88, 45, 551, 301))
    raw = dialog.tobytes()
    pixels = zip(raw[0::3], raw[1::3], raw[2::3])
    neutral_light = sum(
        max(pixel) - min(pixel) <= 4 and sum(pixel) // 3 >= 180
        for pixel in pixels
    ) / (dialog.width * dialog.height)
    if neutral_light < 0.60:
        return False
    dialog_hash = imagehash.phash(dialog, hash_size=16)
    if dialog_hash - REPAIR_DIALOG_HASH > 16:
        return False
    done_hash = imagehash.phash(image.crop((460, 242, 538, 282)), hash_size=8)
    return done_hash - REPAIR_DONE_HASH <= 4


def _warn_unsupported_frame_size_once(runner, size) -> None:
    """Log the visual-fallback resolution mismatch once per boot, not once per poll.

    State lives on `runner` -- the object the caller already creates fresh per boot -- rather
    than a module global, so it cannot leak the "already warned" flag from one boot's runner
    into the next boot's (a module global would persist for the lifetime of the process, e.g.
    across the multiple boots a single test session or long-lived script can run).
    """
    if getattr(runner, "_repair_size_warned", False):
        return
    runner._repair_size_warned = True
    print(f"  [repair] NOTE: visual fallback cannot evaluate {size[0]}x{size[1]} frames "
          "(hashes calibrated for 640x480 only); this poll relies on UIDUMP alone until a "
          "completed alert is found that way", flush=True)


def check_and_dismiss(runner, vnc, artifacts) -> bool:
    """Dismiss a completed Disk First Aid alert if one is up. Returns True if it fired.

    With the in-emulator gate (NS_AUTO_CONFIRM_REPAIR) default-on, a host-side dismissal is
    no longer a workaround -- it is evidence that gate failed. So this reports loudly rather
    than papering over the regression. It stays as the independent second method precisely
    because a silent single method cannot tell us when it has broken.

    Bounded by MAX_DISMISS_ATTEMPTS: raises DiskRepairStuckError instead of retrying forever,
    alternates Return with a held pointer click (the repair-time modal loop can finish disk I/O
    before it resumes native mouse polling, so one input method alone can silently fail to
    land), and saves evidence (`00-disk-first-aid-complete.png`/`.json`) the first time the
    alert is seen so a CI failure leaves an image of what was actually on screen.

    The attempt count lives on `runner`, for the same non-leaking reason as
    `_warn_unsupported_frame_size_once` above: `runner` is already a fresh, per-boot object (see
    `_await_ready` in drive.py), so an attribute on it cannot carry a count from one boot into
    the next the way a module-level counter would.
    """
    try:
        snap = uidump.retry_unavailable(runner.dump_dir, timeout=1.25)
    except TimeoutError:
        snap = None
    button = completed_disk_repair_button(snap) if snap is not None else None
    probe = artifacts / ".boot-repair-probe.png"
    visual = False
    if button is None:
        # Disk First Aid's modal loop does not service the idle-hook UIDUMP request,
        # so VNC remains the only reliable guest observable while it is up.
        vnc.capture(str(probe))
        visual = is_completed_disk_repair_frame(
            probe, on_unsupported_size=lambda size: _warn_unsupported_frame_size_once(runner, size))
    if button is None and not visual:
        if probe.exists():
            probe.unlink()
        return False

    attempts = getattr(runner, "_repair_dismiss_attempts", 0)
    if attempts >= MAX_DISMISS_ATTEMPTS:
        raise DiskRepairStuckError(
            "completed Disk First Aid alert remained after four dismiss attempts")

    if attempts == 0:
        evidence = artifacts / "00-disk-first-aid-complete.png"
        if visual:
            probe.replace(evidence)
        else:
            vnc.capture(str(evidence))
            (artifacts / "00-disk-first-aid-complete.json").write_text(
                json.dumps(snap.raw, indent=2, sort_keys=True) + "\n")
        print("  [repair] completed Disk First Aid alert identified", flush=True)
    elif probe.exists():
        probe.unlink()

    attempts += 1
    runner._repair_dismiss_attempts = attempts
    print("  [repair] WARNING: host-side dismissal fired; the in-emulator gate did not",
          flush=True)
    # Done is visibly the default button, but the repair-time modal loop can finish disk I/O
    # before it resumes native mouse polling -- alternate Return with a converged pointer click
    # so one input method alone can't silently fail to land.
    if attempts % 2:
        vnc.key("enter")
        action = "Return"
    else:
        vnc.held_click(*(_VISUAL_DONE_POINT if visual else button.rect.center))
        action = "Done click"
    print(f"  [repair] Disk First Aid {action} {attempts}/{MAX_DISMISS_ATTEMPTS}", flush=True)
    return True
