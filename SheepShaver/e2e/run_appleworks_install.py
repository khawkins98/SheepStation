#!/usr/bin/env python3
"""Install or verify AppleWorks 6.2 on a dedicated reusable system disk.

This is a persistent, private-asset setup driver, not a benchmark and not a
clone-based safety gate. It intentionally writes the disk selected by
``NS_E2E_APPLEWORKS_DISK`` and refuses to press Install unless guest UI evidence
names the requested destination.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import time

from run_newworld import LifecycleLeaseNotPublished
from run_newworld_benchmark import SlotRunner, wait_for_port
from sse2e import drive, fast_path, ocr, scenario, uidump, vm_policy
from sse2e.vnc import Vnc


HERE = Path(__file__).resolve().parent
PROFILE = "newworld-e2e-v0228"
DEFAULT_DISK = Path("/Users/Shared/macemu/appleworks-install-system.dsk")


def _capture(vnc: Vnc, dump_dir: Path, artifacts: Path, stem: str):
    try:
        vnc.capture(str(artifacts / f"{stem}.png"))
    except Exception as exc:
        (artifacts / f"{stem}-capture-error.txt").write_text(f"{exc}\n")
    snap = uidump.snapshot(dump_dir, timeout=10.0)
    (artifacts / f"{stem}.txt").write_text(snap.render() + "\n")
    (artifacts / f"{stem}.json").write_text(
        json.dumps(snap.raw, indent=2, sort_keys=True) + "\n")
    print(snap.render(), flush=True)
    return snap


def _open_selected(vnc: Vnc, name: str, delay: float = 3.0) -> None:
    """Fire-and-forget open. Only for launching an APPLICATION, where no window titled
    `name` ever appears, so there is nothing to converge on -- the caller converges on the
    front-app event instead. To open a folder/volume, use _open_and_wait."""
    uidump.finder_open(vnc, name)
    time.sleep(delay)


def _open_and_wait(vnc: Vnc, dump_dir: Path, title: str, attempts: int = 3,
                   parent: str | None = None):
    # close_stale_front: a window left over from an earlier step would silently capture
    # type-to-select. `parent` is the folder we are typing INTO -- it is legitimately front
    # and must be exempt, or a single miss closes it and no later attempt can converge.
    return uidump.finder_open_and_wait(vnc, dump_dir, title, attempts=attempts,
                                       timeout=15.0, close_stale_front=True,
                                       parent_title=parent)


def _walk_folders(vnc: Vnc, dump_dir: Path, folders) -> None:
    """Open a nested chain, each folder inside the previous one."""
    parent = None
    for folder in folders:
        _open_and_wait(vnc, dump_dir, folder, parent=parent)
        parent = folder


def _visible_text(snap) -> str:
    values: list[str] = []
    for window in snap.windows:
        values.extend((window.title, getattr(window, "app", "")))
        values.extend(item.text for item in window.items)
    return "\n".join(value for value in values if value)


def _button(snap, labels: tuple[str, ...]):
    windows = ([snap.front_dialog()] if snap.front_dialog() else []) + snap.windows
    for label in labels:
        for window in windows:
            if window is None:
                continue
            for item in window.items:
                if (item.type == "button" and item.enabled
                        and label.casefold() in (item.text or "").casefold()):
                    return item
    return None


def _ocr(path: Path) -> str:
    """Read VISE custom-control text that classic Window Manager omits.

    OCR failure raises ocr.OcrUnmeasured, which this runner scores INCONCLUSIVE (sse2e/ocr.py).
    """
    return ocr.read(path)


def _focus_desktop(vnc: Vnc, dump_dir: Path) -> None:
    """Wait out spatial restore and close observed Finder documents."""
    time.sleep(8.0)
    deadline = time.monotonic() + 120.0
    closes = 0
    probe = dump_dir.parent / ".desktop-probe.png"
    while time.monotonic() < deadline:
        snap = uidump.snapshot(dump_dir, timeout=10.0)
        front = snap.front_window()
        if front is not None and front.title == "Desktop":
            probe.unlink(missing_ok=True)
            return
        vnc.capture(str(probe))
        if "rebuilding the desktop file" in _ocr(probe).casefold():
            time.sleep(2.0)
            continue
        if closes >= 16:
            break
        vnc.key("super-w")
        closes += 1
        time.sleep(1.0)
    probe.unlink(missing_ok=True)
    raise RuntimeError("Finder did not settle to Desktop")


def _write_result(artifacts: Path, result: dict[str, object]) -> None:
    (artifacts / "result.json").write_text(
        json.dumps(result, indent=2, sort_keys=True) + "\n")


def _record_pass(runner: SlotRunner, result: dict[str, object]) -> None:
    """Give PASS the same ``verdict``/``slot_outcome`` keys as the failure paths.

    Call only after the relay has been waited on, so the wrapper's EXIT= is
    normally available.  An unavailable outcome is omitted, never inferred.
    ``slot_outcome`` re-validates the pinned lease and may raise; callers sit
    inside their ``try`` so a refusal here falls into the failure path (and
    becomes INCONCLUSIVE there) instead of scoring a PASS whose ownership was
    lost.  Same contract as run_photoshop_smoke._record_pass (#1876).
    """
    outcome = runner.slot_outcome()
    if outcome is not None:
        result["slot_outcome"] = outcome
    result["verdict"] = "PASS"


def _report_failure(runner: SlotRunner | None, artifacts: Path,
                    result: dict[str, object], exc: Exception, *,
                    label: str, log_name: str) -> int:
    """Record a failed run as FAIL or INCONCLUSIVE; never raises a lease error.

    #1880 (the #1876 mechanism): a failure path runs exactly when the guest
    may already have exited, while the slot wrapper is still tearing down.
    ``SlotRunner.report_log`` settles that window against the pinned lease,
    records the wrapper's EXIT=/TIMED_OUT= once the relay has exited, and
    turns a genuine lease refusal into ``verdict: INCONCLUSIVE`` with
    ``lease_refusal``.  An INCONCLUSIVE run publishes no log, because nothing
    proved the log is this run's.  Returns the process exit code: 4 for
    INCONCLUSIVE (the non-scored harness outcome), 1 for FAIL.
    """
    result["error"] = str(exc)
    result["verdict"] = "FAIL"
    if isinstance(exc, ocr.OcrUnmeasured):
        # OCR may confirm, never refute (sse2e/ocr.py): an unreadable or non-matching reading
        # is a harness outcome. The boot log is still retained below for diagnosis.
        result["verdict"] = "INCONCLUSIVE"
        result["ocr_unmeasured"] = str(exc)
    if isinstance(exc, LifecycleLeaseNotPublished):
        # #2326: this invocation's lease never appeared, so nothing about the guest was observed:
        # a harness outcome, never a guest FAIL (and never an expected-failure "xfail"). Other
        # LifecycleLeaseErrors keep #1880's handling: a pinned lease whose emulator exited is a
        # real guest FAIL, which report_log settles.
        result["verdict"] = "INCONCLUSIVE"
        result["lease_refusal"] = str(exc)
    elif runner is not None:
        log = runner.report_log(result)
        if log is not None:
            (artifacts / log_name).write_text(log)
    _write_result(artifacts, result)
    if result["verdict"] == "INCONCLUSIVE":
        reason = result.get("lease_refusal", result.get("ocr_unmeasured", str(exc)))
        print(f"INCONCLUSIVE: {label}: {reason} (after: {exc})")
        print(f"artifacts: {artifacts}")
        return 4
    outcome = result.get("slot_outcome")
    suffix = (f" (slot EXIT={outcome['exit']} TIMED_OUT={int(outcome['timed_out'])})"
              if isinstance(outcome, dict) else "")
    print(f"FAIL: {label}: {exc}{suffix}")
    print(f"artifacts: {artifacts}")
    return 1


def _refresh_failure(runner: SlotRunner, artifacts: Path,
                     result: dict[str, object], *, log_name: str) -> None:
    """After ``terminate()``, refresh a FAIL's log tail and slot outcome.

    A guest-side failure (e.g. an OCR miss) is reported while the relay still
    runs, so ``slot_outcome`` is unmeasured at that point; once the wrapper has
    exited it becomes measurable.  Only a FAIL is refreshed: an INCONCLUSIVE
    stays without a published log, and a refusal on this second read is kept
    as ``artifact_refresh_refusal`` without overturning the verdict, because
    the first read was already validated against the pinned identity.
    """
    if result.get("verdict") != "FAIL":
        return
    log = runner.report_log(result, refresh=True)
    if log is not None:
        (artifacts / log_name).write_text(log)
    _write_result(artifacts, result)


def _finish_pass(runner: SlotRunner, artifacts: Path, result: dict[str, object],
                 message: str, log: str) -> int:
    result["clean_shutdown"] = True
    # This writable setup disk can carry either saved VM setting. Check the
    # receipts from the same log that established clean shutdown.
    failures = vm_policy.policy_failures(log)
    if failures:
        raise RuntimeError("VM policy: " + "; ".join(failures))
    _record_pass(runner, result)
    _write_result(artifacts, result)
    print(f"PASS: {message}; artifacts: {artifacts}")
    return 0


def main() -> int:
    media = Path(os.environ.get("NS_E2E_APPLEWORKS_DISK", str(DEFAULT_DISK))).resolve()
    shared_source = os.environ.get("NS_E2E_APPLEWORKS_SHARED_SOURCE", "1") == "1"
    install_target = os.environ.get("NS_E2E_APPLEWORKS_TARGET", "untitled")
    verify_only = os.environ.get("NS_E2E_APPLEWORKS_VERIFY") == "1"
    if not media.is_file():
        print(f"FAIL: AppleWorks install disk is absent: {media}")
        return 1
    artifacts = HERE / "artifacts" / f"appleworks-install-{time.strftime('%Y%m%d-%H%M%S')}"
    artifacts.mkdir(parents=True)
    dump_dir = artifacts / "ui"
    dump_dir.mkdir()
    runner = SlotRunner(media, dump_dir, int(os.environ.get("NS_E2E_SLOT", "3")),
                        profile=PROFILE,
                        emulator_args=("--mousebus", "adb", "--noclipboard", "true"))
    vnc: Vnc | None = None
    # Same precedence as the branches below: PREPARE is checked first.
    if os.environ.get("NS_E2E_APPLEWORKS_PREPARE") == "1":
        mode = "prepare"
    elif verify_only:
        mode = "inspect" if os.environ.get("NS_E2E_APPLEWORKS_INSPECT") == "1" else "verify"
    else:
        mode = "install"
    result: dict[str, object] = {
        "schema_version": 1,
        "media": str(media),
        "mode": mode,
        "install_target": install_target,
        "shared_source": shared_source,
    }
    try:
        runner.start()
        port = runner.vnc_port()
        if port <= 0 or not wait_for_port(port):
            raise RuntimeError("emulator did not expose VNC")
        vnc = Vnc(port=port)
        if not drive._await_ready(runner, 240.0, vnc=vnc, artifacts=artifacts):
            raise RuntimeError("emulator did not reach settled Finder")
        time.sleep(4.0)
        ready = _capture(vnc, dump_dir, artifacts, "00-ready")

        if os.environ.get("NS_E2E_APPLEWORKS_PREPARE") == "1":
            vnc.close()
            vnc = None
            runner.request_shutdown()
            code = runner.wait(90.0)
            log = runner.log_text()
            if code != 0 or not drive.clean_shutdown(code, log):
                raise RuntimeError(
                    f"prepared disk did not shut down cleanly (exit={code})")
            if runner.run_dir is not None:
                shutil.copy2(runner.boot_log, artifacts / "boot.log")
            return _finish_pass(runner, artifacts, result, "AppleWorks setup disk prepared", log)

        if verify_only:
            if not any(window.title == "AppleWorks 6" for window in ready.windows):
                _focus_desktop(vnc, dump_dir)
                _walk_folders(vnc, dump_dir,
                              (install_target, "Applications (Mac OS 9)", "AppleWorks 6"))
            _capture(vnc, dump_dir, artifacts, "01-appleworks-folder")
            if os.environ.get("NS_E2E_APPLEWORKS_INSPECT") == "1":
                vnc.close()
                vnc = None
                runner.request_shutdown()
                code = runner.wait(90.0)
                log = runner.log_text()
                if code != 0 or not drive.clean_shutdown(code, log):
                    raise RuntimeError("AppleWorks inspection did not shut down cleanly")
                return _finish_pass(runner, artifacts, result, "AppleWorks folder inspected", log)
            since = scenario._nlines(runner)
            _open_selected(vnc, "AppleWorks 6.app", delay=1.0)
            if scenario._await_since(
                    runner, since,
                    lambda event: "appleworks" in event.app.casefold(),
                    60.0, "AppleWorks first launch") is None:
                raise RuntimeError("installed AppleWorks did not launch")
            time.sleep(5.0)
            _capture(vnc, dump_dir, artifacts, "01-appleworks-live")
            vnc.key("super-q")
            time.sleep(5.0)
            vnc.close()
            vnc = None
            runner.request_shutdown()
            code = runner.wait(90.0)
            log = runner.log_text()
            if code != 0 or not drive.clean_shutdown(code, log):
                raise RuntimeError(
                    f"AppleWorks verification did not shut down cleanly (exit={code})")
            if runner.run_dir is not None:
                shutil.copy2(runner.boot_log, artifacts / "boot.log")
            return _finish_pass(runner, artifacts, result, "AppleWorks 6 launch verified", log)

        if shared_source:
            # Let saved spatial windows finish restoring, then close each
            # observed Finder document until type-to-select addresses Desktop.
            _focus_desktop(vnc, dump_dir)
            _walk_folders(vnc, dump_dir,
                          ("Unix", "Users", "Shared", "NewSheep Project Files",
                           "AppleWorks 6 Installer"))
        else:
            # The reusable disk normally restores with this volume already
            # open. Re-opening it can act on an arbitrary retained selection.
            if not any(window.title == "E2E Apps" for window in ready.windows):
                _open_and_wait(vnc, dump_dir, "E2E Apps")
            # "E2E Apps" is the folder we type into here, whether it was already open or we
            # just opened it -- exempt it from the stale-front close.
            _open_and_wait(vnc, dump_dir, "AppleWorks 6 Installer", parent="E2E Apps")
        _capture(vnc, dump_dir, artifacts, "01-installer-folder")
        since = scenario._nlines(runner)
        _open_selected(vnc, "Appleworks 6.2 Installer", delay=1.0)
        if scenario._await_since(
                runner, since,
                lambda event: "install" in event.app.casefold()
                or "appleworks" in event.app.casefold(),
                60.0, "AppleWorks installer launch") is None:
            raise RuntimeError("AppleWorks installer did not become the front application")

        installed = False
        for step in range(180):
            stem = f"02-installer-{step:02d}"
            snap = _capture(vnc, dump_dir, artifacts, stem)
            ocr_text = _ocr(artifacts / f"{stem}.png")
            (artifacts / f"{stem}.ocr.txt").write_text(ocr_text)
            text = f"{_visible_text(snap)}\n{ocr_text}"
            folded = text.casefold()
            if "installation was successful" in folded or "successfully installed" in folded:
                installed = True
            terminal = _button(snap, ("Quit", "Done")) if installed else None
            if terminal is not None:
                vnc.held_click(*terminal.rect.center)
                time.sleep(3.0)
                break
            if installed:
                # VISE's restart alert is a custom control that UIDUMP omits.
                # OCR has already positively identified its success message;
                # choose visible Continue (not Restart), then Quit the panel.
                vnc.held_click(400, 297)
                time.sleep(3.0)
                continue

            action = _button(snap, ("Agree", "Accept", "Continue", "Install", "OK"))
            if action is not None:
                if ("install" in (action.text or "").casefold()
                        and install_target.casefold() not in folded):
                    # A safety refusal, not a guest defect: the destination is read from
                    # UIDUMP text plus OCR, and an OCR misread must not score FAIL.
                    raise ocr.OcrUnmeasured(
                        "refusing Install: guest UI did not identify "
                        f"{install_target!r} as destination")
                print(f"  [drive] click {action.text!r} at {action.rect.center}", flush=True)
                vnc.held_click(*action.rect.center)
                time.sleep(3.0)
                continue

            if "installing" in folded and "items remaining" in folded:
                time.sleep(5.0)
                continue

            # VISE panels sometimes expose the window but not their custom controls.
            # Return is safe before the final Install boundary; the Install action
            # itself is never taken without a visible E2E Apps destination above.
            if "license" in folded or "welcome" in folded or "read me" in folded:
                vnc.key("enter")
                time.sleep(3.0)
                continue
            raise RuntimeError(f"unrecognized AppleWorks installer state at step {step}")
        else:
            raise RuntimeError("AppleWorks installer exceeded its 15-minute state sequence")

        if not installed:
            raise RuntimeError("AppleWorks installer did not report successful completion")
        _capture(vnc, dump_dir, artifacts, "03-installed")
        vnc.close()
        vnc = None
        runner.request_shutdown()
        code = runner.wait(90.0)
        log = runner.log_text()
        result["bootLogReceipts"] = fast_path.receipts(log, runner="appleworks-install")
        if code != 0 or not drive.clean_shutdown(code, log):
            raise RuntimeError(f"install disk did not shut down cleanly (exit={code})")
        if runner.run_dir is not None:
            shutil.copy2(runner.boot_log, artifacts / "boot.log")
        return _finish_pass(runner, artifacts, result, "AppleWorks 6.2 installed", log)
    except Exception as exc:
        if vnc is not None:
            try:
                vnc.capture(str(artifacts / "99-failure.png"))
            except Exception:
                pass
        return _report_failure(runner, artifacts, result, exc,
                               label="AppleWorks install", log_name="boot.log")
    finally:
        if vnc is not None:
            vnc.close()
        runner.terminate()
        _refresh_failure(runner, artifacts, result, log_name="boot.log")


if __name__ == "__main__":
    raise SystemExit(main())
