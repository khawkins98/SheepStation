#!/usr/bin/env python3
"""Install or verify AppleWorks 6.2 on a dedicated reusable system disk.

This is a persistent, private-asset setup driver, not a benchmark and not a
clone-based safety gate. It intentionally writes the disk selected by
``NS_E2E_APPLEWORKS_DISK`` and refuses to press Install unless guest UI evidence
names the requested destination. For a private install, set
NS_E2E_APPLEWORKS_INSTALLER_DIR to the directory containing the installer
application. Only that directory is shared, read-only, and verification
boots with the share disabled.
"""

from __future__ import annotations

from contextlib import ExitStack
import json
import re
import os
from pathlib import Path
import shutil
import time

from run_newworld import LifecycleLeaseNotPublished
from run_newworld_benchmark import SlotRunner
from sse2e import drive, fast_path, finder, ocr, observe, scenario, session, uidump, vm_policy
from sse2e.vnc import Vnc


HERE = Path(__file__).resolve().parent
PROFILE = "newworld-e2e-v0228"
DEFAULT_DISK = Path("/Users/Shared/macemu/appleworks-install-system.dsk")


def _capture(vnc, dump_dir: Path, artifacts: Path, stem: str):
    snap = uidump.retry_unavailable(dump_dir, timeout=15.0)
    try:
        vnc.capture(str(artifacts / f"{stem}.png"))
    except Exception as exc:
        (artifacts / f"{stem}-capture-error.txt").write_text(f"{exc}\n")
        raise
    (artifacts / f"{stem}.txt").write_text(snap.render() + "\n")
    (artifacts / f"{stem}.json").write_text(
        json.dumps(snap.raw, indent=2, sort_keys=True) + "\n")
    print(snap.render(), flush=True)
    return snap


def _launch(runner, vnc, name, parent):
    with uidump.lease_bound_snapshots(runner.verify):
        return finder.dispatch_open(
            runner, name, parent_title=parent, vnc=runner.guarded_client(vnc),
            select_settle=uidump.FINDER_SELECT_SETTLE, cursor=lambda: scenario._nlines(runner),
        )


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


INSTALLER = "Appleworks 6.2 Installer"


def _button(snap, labels: tuple[str, ...]):
    # VISE leaves enabled buttons behind its modal alerts. Never click
    # through to those panels or match e.g. Uninstall for Install.
    front = snap.front_dialog()
    if not (front and front.active and front.visible and not front.suspect):
        return None
    for label in labels:
        matches = [item for item in front.items if item.type == "button"
                   and item.enabled and item.actionable is True
                   and (item.text or "").rstrip("…").casefold() == label.casefold()]
        if len(matches) == 1:
            return matches[0]
    return None


def _destination(text, target):
    # The Desktop disk icon also appears in OCR, even on a different target.
    return bool(target.strip() and re.search(
        r"on the disk\s+[^\w\n]*" + re.escape(target) + r"[^\w\n]*$",
        text, re.IGNORECASE | re.MULTILINE))


def _installer_action(before, current, text, target, started):
    """Never reuse an OCR result on a different dialog or process."""
    a, b = before.front_dialog(), current.front_dialog()
    if not (a and b and before.nonce and current.nonce and before.nonce != current.nonce
            and before.foreground_process and before.foreground_process.named(INSTALLER)
            and current.foreground_process and current.foreground_process.named(INSTALLER)
            and before.foreground_process.psn == current.foreground_process.psn
            and a._d.get("ptr") and a._d["ptr"] == b._d.get("ptr") and a.title == b.title):
        raise RuntimeError("AppleWorks installer dialog changed during capture")
    def stable_button(*labels):
        previous = _button(before, labels)
        action = _button(current, labels)
        if previous and action and previous.text == action.text and previous.rect.center == action.rect.center:
            return action
        return None

    if started:
        if "installation was successful" in text or "successfully installed" in text:
            return stable_button("Restart")
        return None
    if b.title == INSTALLER:
        action = stable_button("Install")
        if action and not _destination(text, target):
            raise ocr.OcrUnmeasured(
                f"refusing Install: guest UI did not identify {target!r} as destination")
        return action
    if b.title == "License":
        return stable_button("Accept", "Agree")
    if not b.title and "appleworks" in text:
        return stable_button("Continue")
    return None


def _restart(runner, vnc, button):
    offset = len(runner.log_text())
    vnc.held_click(*button.rect.center)
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        suffix = runner.log_text()[offset:]
        before, rebound, generation = suffix.partition(session.RESTART_REBIND_MARKER)
        if rebound and session.reset_ack_count(before) == 1 and observe.saw_desktop_ready(generation):
            return
        time.sleep(0.5)
    raise RuntimeError("Installer restart lacked fresh reset and desktop receipts")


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
        snap = uidump.retry_unavailable(dump_dir, timeout=15.0)
        front = snap.front_window()
        if uidump.qualified_finder_owner(snap) and front and front.title == "Desktop":
            probe.unlink(missing_ok=True)
            return
        vnc.capture(str(probe))
        if "rebuilding the desktop file" in _ocr(probe).casefold():
            time.sleep(2.0)
            continue
        if closes >= 16:
            break
        snap = uidump.retry_unavailable(dump_dir, timeout=15.0)
        front = snap.front_window()
        if not (uidump.qualified_finder_owner(snap) and front and front.title != "Desktop" and front.active
                and front.visible and not front.suspect and not front.is_dialog):
            time.sleep(0.5)
            continue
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
    args = ("--mousebus", "adb", "--noclipboard", "true")
    source = os.environ.get("NS_E2E_APPLEWORKS_INSTALLER_DIR")
    if source:
        args += ("--extfs", "false")
        if shared_source and not verify_only and os.environ.get("NS_E2E_APPLEWORKS_PREPARE") != "1":
            args += ("--extfs_root", f"ro:AppleWorks 6 Installer={Path(source).resolve(strict=True)}")
    runner = SlotRunner(media, dump_dir, int(os.environ.get("NS_E2E_SLOT", "3")),
                        profile=PROFILE, extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"}, timeout=600,
                        emulator_args=args)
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
    scopes = ExitStack()
    vnc = None
    try:
        runner.start()
        scopes.enter_context(uidump.lease_bound_snapshots(runner.verify))
        vnc = runner.attach_console(guarded=False)
        if not drive._await_ready(runner, 240.0, vnc=vnc, artifacts=artifacts):
            raise RuntimeError("emulator did not reach settled Finder")
        time.sleep(4.0)
        # The foreground provider only exists after READY. Startup
        # repair checks must still use the pre-READY protocol.
        scopes.enter_context(uidump.foreground_snapshots())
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
            since = _launch(runner, vnc, "AppleWorks 6.app", "AppleWorks 6")
            if scenario._await_since(
                    runner, since,
                    lambda event: event.app == "AppleWorks 6" and not event.modal,
                    60.0, "AppleWorks first launch") is None:
                raise RuntimeError("installed AppleWorks did not launch")
            time.sleep(5.0)
            _capture(vnc, dump_dir, artifacts, "01-appleworks-live")
            current = uidump.retry_unavailable(dump_dir, timeout=15.0)
            front = current.front_window()
            if not (current.foreground_process and current.foreground_process.named("AppleWorks 6")
                    and current.modal_active is False and current.front_window_is_dialog_record is False
                    and front and front.visible and front.active and not front.is_dialog and not front.suspect):
                raise RuntimeError("installed AppleWorks lost focus before Quit")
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
                          ("Unix", "AppleWorks 6 Installer") if source else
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
        since = _launch(runner, vnc, "Appleworks 6.2 Installer", "AppleWorks 6 Installer")
        if scenario._await_since(
                runner, since,
                lambda event: event.app == INSTALLER,
                60.0, "AppleWorks installer launch") is None:
            raise RuntimeError("AppleWorks installer did not become the front application")

        started = False
        for step in range(180):
            stem = f"02-installer-{step:02d}"
            before = _capture(vnc, dump_dir, artifacts, stem)
            ocr_text = _ocr(artifacts / f"{stem}.png")
            (artifacts / f"{stem}.ocr.txt").write_text(ocr_text)
            folded = ocr_text.casefold()
            if started and "installing" in folded and "items remaining" in folded:
                time.sleep(5.0)
                continue
            if started and not before.front_dialog():
                # The progress panel can retire between the snapshot and
                # framebuffer capture. Never authorize Restart from that pair.
                continue
            current = uidump.retry_unavailable(dump_dir, timeout=15.0)
            action = _installer_action(before, current, folded, install_target, started)
            if action is None:
                raise RuntimeError(f"unrecognized AppleWorks installer state at step {step}")
            print(f"  [drive] click {action.text!r} at {action.rect.center}", flush=True)
            if started:
                _restart(runner, vnc, action)
                break
            started = action.text.rstrip("…").casefold() == "install"
            vnc.held_click(*action.rect.center)
            time.sleep(3.0)
        else:
            raise RuntimeError("AppleWorks installer exceeded its bounded state sequence")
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
        scopes.close()
        if vnc is not None:
            vnc.close()
        runner.terminate()
        _refresh_failure(runner, artifacts, result, log_name="boot.log")


if __name__ == "__main__":
    raise SystemExit(main())
