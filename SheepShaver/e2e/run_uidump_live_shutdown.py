#!/usr/bin/env python3
"""#1156 live gate: source-labelled live dialog-item state on the guest's REAL Shut Down alert.

This is the RESCOPED #1156 carrier. The original plan chased a Setup Assistant quit alert reached
only via a full 9.2.2 native-ATAPI install (7+ attempts, see
`docs/planning/newsheep/2026-08-27-1046-live-dialog-items-status.md` #3b) -- expensive and never
actually exercising the feature under test. #1046 itself already MET its live-acceptance criterion
cheaply via Speedometer's choose-disk modal (`run_uidump_live_speedometer.py`); this runner reuses
that same mechanism against a DIFFERENT, independently interesting real alert: the guest's own
"Shut Down" confirmation dialog -- the mechanism #1156's own history already tried and shelved on
9.2.1 (`NS_E2E_SHUTDOWN_PAUSE_AT_MODAL=1`, see status doc #3a), where `OP_IDLE_TIME` never fired.
That gap is tracked separately as #1185 and is out of scope here.

`emul_op.cpp`'s own comment states this Power-key/dialog mechanism is "verified on Mac OS 8.6 and
9.0.4" (not 9.2.1) -- so this runner targets the standard **8.6** smoke ISO (`make e2e`'s own
medium), which is the project's fastest, most reliable boot (~10s).

MECHANISM: boot the standard read-only 8.6 smoke ISO (same asset/config as `run_smoke.py`) -> wait
for the settled desktop -> request a clean shutdown via the host->guest hook
(`runner.request_shutdown()`, SIGUSR1 -> ADB Power key) with `NS_E2E_SHUTDOWN_PAUSE_AT_MODAL=1` set
-> the emulator's own `emul_op.cpp` state machine raises the real guest "Shut Down" dialog, waits
for it to stay modal for 30 idle cycles (DITL/controls fully live), then PAUSES instead of pressing
Return -- leaving the authentic dialog for us to drive. We then read its default button live via
#1046 (`uidump.default_button`) and dismiss it through the live-aware path
(`uidump.click_item(default=True)`), rather than a blind key, and confirm the emulator completes
its own real shutdown and exits cleanly afterward.

WHAT IT CAPTURES: the raw Backend-A snapshot JSON of the live "Shut Down" modal (liveState/
actionable/rectSource populated), a PNG, pixel/ring evidence at the live default-button rect, and
provenance -- committed alongside the existing `uidump-live-choose-disk-dialog.json` fixture and
the legacy (unmeasured) `uidump-assistant-quit-alert.json` research fixture.

Run from SheepShaver/e2e/:  .venv/bin/python run_uidump_live_shutdown.py
Requires a logged-in macOS GUI session + the standard 8.6 ROM/ISO assets (see assets/README.md).
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import tempfile
import time
from pathlib import Path

from sse2e import disk, drive, fast_path, harness, observe, runner as runner_mod, scenario, uidump
from sse2e.vnc import Vnc

from run_uidump_live_items import nonbackground_fraction, dark_ring_fraction

HERE = Path(__file__).resolve().parent
EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
FIXTURES_DIR = HERE / "tests" / "fixtures"
FIXTURE_JSON = FIXTURES_DIR / "uidump-live-shutdown-dialog.json"
FIXTURE_PNG = FIXTURES_DIR / "uidump-live-shutdown-dialog.png"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5954)

DIALOG_WAIT_TIMEOUT = 60.0   # generous vs. the observed ~10s 8.6 boot + a few idle cycles
SHUTDOWN_TIMEOUT = 30.0


def log(msg: str) -> None:
    print(msg, flush=True)


def _finish(verdict: dict, rc: int) -> int:
    print(json.dumps(verdict, indent=2), flush=True)
    return rc


def main(argv=None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--work", type=Path, default=None)
    args = ap.parse_args(argv)

    assets = harness.check_preconditions(need_iso=True)
    if assets is None:
        return 1

    work = args.work or Path(tempfile.mkdtemp(prefix="ss-uidump-live-shutdown-"))
    work.mkdir(parents=True, exist_ok=True)
    dump_dir = work / "uidump"
    dump_dir.mkdir(exist_ok=True)
    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.iso.template", work / "test.prefs",
        rom=assets.rom, cdrom=assets.iso, vncport=VNCPORT,
    )
    problem = runner_mod.preflight(assets.iso, read_only=True)
    if problem:
        log(f"FAIL: preflight -- {problem}")
        return 1

    os.environ["NS_UI_DUMP_DIR"] = str(dump_dir)
    # Scope this env mutation to the emulator launch below: save whatever was there before (None if
    # unset) and restore it in the `finally`, so this script can never leak the value into a later
    # call in the same process (the anti-pattern run_uidump_live_items.py's own docstring warns
    # against -- "silently poisoned every other test in the same pytest process").
    #
    # NS_E2E_SHUTDOWN_PAUSE_AT_MODAL's OP_IDLE_TIME idle hook is NOT OldWorld-only -- an
    # admitted NewWorld ROM's sealed cutover installs the same hook via its own site
    # (rom_compat_plan.hpp), directly verified live (#1193, correcting an earlier false
    # premise). This SCRIPT is still OldWorld-only by its own choice, not the hook's: it only
    # ever renders `test.prefs.iso.template` (the 8.6 smoke ISO) above, and its dialog-
    # detection/fixture assumptions have never been built or tested against a NewWorld boot.
    # Check that invariant explicitly rather than leaving it implicit, so a future edit that
    # repoints `prefs` at a NewWorld template fails fast here instead of hanging to
    # DIALOG_WAIT_TIMEOUT with no clue why. A NewWorld variant of this script is welcome, but
    # would need its own separate design/testing pass (#1187), not just deleting this check.
    # Check for the positive discriminator ss-slot-boot.sh itself uses ("machine
    # paravirtual" present), not just the absence of "machine newworld" -- the
    # latter only rules out one literal string and would silently pass a future
    # third machine-profile type that is neither. A bare `assert` is also
    # stripped under `python -O`, which would make this guard vanish silently;
    # raise explicitly instead so it survives that mode.
    if "machine paravirtual" not in prefs.read_text().lower():
        raise RuntimeError(
            "NS_E2E_SHUTDOWN_PAUSE_AT_MODAL requires an OldWorld/paravirtual prefs template "
            "(#1187); refusing to set it against a non-paravirtual one"
        )
    _prior_pause_at_modal = os.environ.get("NS_E2E_SHUTDOWN_PAUSE_AT_MODAL")
    os.environ["NS_E2E_SHUTDOWN_PAUSE_AT_MODAL"] = "1"
    emu = runner_mod.Runner(argv=[str(EMULATOR), "--config", str(prefs)])
    emu.start()
    verdict: dict = {"schema_version": 1, "fixture_captured": False, "verdict": "FAIL"}
    vnc = None
    try:
        boot_start = time.monotonic()
        ev = scenario._await_boot_ready(emu, 90.0)
        if ev is None:
            log("FAIL: boot timed out (no [BOOT] idle)")
            verdict["error"] = "boot timed out"
            log(emu.log_text()[-1500:])
            return _finish(verdict, 1)
        if not observe.is_desktop_ready(ev):
            log(f"FAIL: boot blocked on dialog (frontApp={ev.front_app!r} modal={ev.modal})")
            verdict["error"] = f"boot blocked on dialog (frontApp={ev.front_app!r} modal={ev.modal})"
            log(emu.log_text()[-1500:])
            return _finish(verdict, 1)
        boot_elapsed = time.monotonic() - boot_start
        log(f"[timing] boot ready in {boot_elapsed:.1f}s")
        scenario._await_ready(emu, 45.0)  # settle; proceed even if [READY] doesn't arrive

        vnc = Vnc(port=VNCPORT)

        log("[shutdown] requesting clean shutdown via host->guest hook (SIGUSR1)")
        emu.request_shutdown()

        # Wait for the paused, guest-authentic Shut Down dialog (emul_op.cpp's own PH_PAUSED state,
        # gated behind NS_E2E_SHUTDOWN_PAUSE_AT_MODAL=1 above).
        dlg = None
        deadline = time.monotonic() + DIALOG_WAIT_TIMEOUT
        while time.monotonic() < deadline:
            if emu.wait(0.0) is not None:
                log("FAIL: emulator exited before the paused Shut Down dialog was observed")
                verdict["error"] = "emulator exited early"
                log(emu.log_text()[-2000:])
                return _finish(verdict, 1)
            try:
                snap = uidump.snapshot(str(dump_dir), timeout=3.0)
            except TimeoutError:
                time.sleep(0.25)
                continue
            # Gate on front_dialog() alone (isDialog on the front window), NOT snap.modal_active:
            # the two are documented (sse2e/uidump.py, Snapshot.modal_active) to disagree -- this
            # Shut Down dialog is a real, front, actionable dialog with modalActive=false (its
            # wdefVariant reports "modeless" to modalitySource, yet frontWindowIsDialogRecord=true
            # and every item reads liveState="live"/actionable=true). Requiring modal_active here
            # made the dialog invisible to this gate on the first attempt.
            d = snap.front_dialog()
            if d is not None:
                dlg = d
                break
            time.sleep(0.25)
        dialog_elapsed = time.monotonic() - boot_start
        if dlg is None:
            log(f"FAIL: Shut Down dialog never appeared within {DIALOG_WAIT_TIMEOUT}s of the "
                "shutdown request")
            verdict["error"] = "shut down dialog did not appear"
            verdict["timing_seconds"] = {"boot_ready": boot_elapsed}
            log(emu.log_text()[-2000:])
            return _finish(verdict, 1)
        log(f"[timing] paused Shut Down dialog observed at {dialog_elapsed:.1f}s total "
            f"(title={dlg.title!r} default_item={dlg.default_item})")
        log(f"[modal] Shut Down dialog: title={dlg.title!r} "
            f"items={[(i.type, i.text) for i in dlg.items]}")

        # The introspection snapshot reflects live Toolbox state (ControlRecords) the instant it's
        # requested, but the SDL/VNC screen buffer can still be mid-repaint at that exact moment
        # (observed: a screenshot taken immediately after this gate caught the dialog only
        # partially drawn, e.g. missing button borders/static text, despite every item already
        # reading liveState="live"). Give the guest a couple of frames to finish painting before
        # capturing the PNG evidence, then re-snapshot so the fixture and the picture agree.
        #
        # `snap` and `dlg` MUST come from the same snapshot instant before being passed to
        # click_item -- mixing a fresh `snap` (whose modal_active reflects the new instant) with a
        # stale `dlg` (whose active/visible/collapsed/items reflect the OLD instant) risks clicking
        # a stale coordinate or passing a stale clickability check. If `front_dialog()` transiently
        # returns None right after the settle sleep, that is itself a real signal (the dialog
        # disappeared, or the repaint race is worse than expected) -- retry the settle-and-resnapshot
        # a bounded number of times, and fail loudly rather than silently falling back to the old
        # (mismatched) `dlg`.
        time.sleep(1.0)
        RESETTLE_RETRIES = 5
        RESETTLE_RETRY_SLEEP = 0.5
        resettled_snap = resettled_dlg = None
        for _attempt in range(RESETTLE_RETRIES):
            try:
                candidate_snap = uidump.snapshot(str(dump_dir), timeout=5.0)
            except TimeoutError:
                time.sleep(RESETTLE_RETRY_SLEEP)
                continue
            candidate_dlg = candidate_snap.front_dialog()
            if candidate_dlg is not None:
                resettled_snap, resettled_dlg = candidate_snap, candidate_dlg
                break
            time.sleep(RESETTLE_RETRY_SLEEP)
        if resettled_dlg is None:
            log(f"FAIL: front_dialog() returned None on every re-snapshot after the settle sleep "
                f"({RESETTLE_RETRIES} attempts, {RESETTLE_RETRY_SLEEP}s apart) -- the dialog "
                "disappeared or a repaint race is worse than expected; refusing to proceed with "
                "mismatched old+new snapshot state")
            verdict["error"] = "dialog vanished (or never reappeared) on re-snapshot after settle sleep"
            verdict["timing_seconds"] = {"boot_ready": boot_elapsed, "dialog_observed": dialog_elapsed}
            log(emu.log_text()[-2000:])
            return _finish(verdict, 1)
        snap, dlg = resettled_snap, resettled_dlg

        shot = work / "shutdown-dialog.png"
        try:
            vnc.capture(str(shot))
        except Exception as exc:                  # noqa: BLE001
            log(f"[warn] PNG capture failed: {exc}")
            shot = None

        # --- the #1156/#1046 proof: the dialog's default button must read LIVE + actionable ---
        default = uidump.default_button(dlg)
        if default is None:
            log("FAIL: #1046 did not prove any default button live/actionable on the "
                "Shut Down dialog")
            verdict["error"] = "default_button() returned None (not live/actionable)"
            verdict["items"] = [
                {"type": i.type, "text": i.text, "default": i.is_default,
                 "live_state": i.live_state, "actionable": i.actionable, "hidden": i.hidden}
                for i in dlg.items
            ]
            return _finish(verdict, 1)

        content_fraction = ring_fraction = None
        if shot is not None:
            try:
                content_fraction = nonbackground_fraction(shot, default.rect)
                ring_fraction = dark_ring_fraction(shot, default.rect)
            except Exception as exc:              # noqa: BLE001
                log(f"[warn] pixel evidence failed: {exc}")

        log(f"[fixture] default {default.text!r} liveState={default.live_state} "
            f"actionable={default.actionable} rectSource={default.rect_source} "
            f"textSource={default.text_source} content={content_fraction} ring={ring_fraction}")

        fixture = dict(snap.raw)
        fixture["_provenance"] = {
            "source": "run_uidump_live_shutdown.py",
            "guest": f"Mac OS {snap.raw.get('sysVersion', '?')} (Mac OS 8.6 smoke ISO, read-only)",
            "alert": "guest-authored 'Shut Down' confirmation dialog "
                     "(host->guest SIGUSR1 -> ADB Power key -> real Shutdown Manager dialog; "
                     "NS_E2E_SHUTDOWN_PAUSE_AT_MODAL=1 paused before the harness's own Return)",
            "default_button": default.text,
            "default_button_live_state": default.live_state,
            "default_button_actionable": default.actionable,
            "default_button_rect_source": default.rect_source,
            "default_button_text_source": default.text_source,
            "content_fraction": content_fraction,
            "ring_fraction": ring_fraction,
            "rescoping_note": "#1156 was originally scoped against a 9.2.1 Setup Assistant quit "
                    "alert reached via a full native-ATAPI install (7+ attempts, never actually "
                    "exercising the feature under test -- see "
                    "docs/planning/newsheep/2026-08-27-1046-live-dialog-items-status.md #3b). "
                    "Rescoped to the guest's own Shut Down dialog on 8.6, the same mechanism "
                    "#1156 tried and shelved on 9.2.1 (#3a) where OP_IDLE_TIME never fired -- "
                    "that gap is tracked separately as #1185 and is out of scope here. "
                    "emul_op.cpp's own comment says this Power-key/dialog mechanism is verified "
                    "on Mac OS 8.6 and 9.0.4 (not 9.2.1).",
            "note": "MEASURED live #1046 fixture -- liveState/actionable populated from a real "
                    "guest ControlRecord read, unlike the authored-only pre-#1046 fixtures.",
        }
        FIXTURES_DIR.mkdir(parents=True, exist_ok=True)
        FIXTURE_JSON.write_text(json.dumps(fixture, indent=2) + "\n")
        if shot is not None and shot.exists():
            shutil.copyfile(shot, FIXTURE_PNG)
        log(f"[fixture] wrote {FIXTURE_JSON.name} + {FIXTURE_PNG.name}")
        verdict.update({
            "fixture_captured": True,
            "default_button_text": default.text,
            "default_button_live_state": default.live_state,
            "default_button_actionable": default.actionable,
        })

        # --- the click: dismiss via the NEW live-aware path (by the introspected live rect) ---
        log(f"[click] click_item(default=True) -> {default.text!r} via the live-aware path")
        pt = uidump.click_item(vnc, snap, dlg, default=True)
        log(f"[click] clicked at {pt}; the guest's real Shutdown Manager should now run")

        # Verify the emulator completes its own REAL shutdown and exits cleanly -- not merely that
        # the dialog visually disappears (a half-cleared dialog could look dismissed but leave the
        # process hung, which would silently mask a regression in click_item's live-aware path).
        code = emu.wait(timeout=SHUTDOWN_TIMEOUT)
        total_elapsed = time.monotonic() - boot_start
        log(f"[timing] total wall time boot->clean-exit: {total_elapsed:.1f}s")
        if code is None:
            log("FAIL: shutdown timed out -- process did not exit after the click")
            verdict["error"] = "shutdown timed out after click"
            verdict["timing_seconds"] = {"boot_ready": boot_elapsed, "dialog_observed": dialog_elapsed}
            log(emu.log_text()[-2000:])
            return _finish(verdict, 1)
        text = emu.log_text()
        verdict["bootLogReceipts"] = fast_path.receipts(
            text, runner="uidump-live-shutdown")
        if drive.clean_shutdown(code, text):
            verdict["verdict"] = "PASS"
            verdict["timing_seconds"] = {
                "boot_ready": round(boot_elapsed, 1),
                "dialog_observed": round(dialog_elapsed, 1),
                "total": round(total_elapsed, 1),
            }
            log("PASS: live actionable default button read + clicked by the #1046 path -> "
                "guest Shut Down dialog dismissed -> real clean shutdown")
            return _finish(verdict, 0)
        log(f"FAIL: unclean exit after click (code={code}, "
            f"clean_signatures={observe.saw_clean_shutdown(text)})")
        verdict["error"] = f"unclean exit (code={code})"
        return _finish(verdict, 1)
    finally:
        if vnc is not None:
            try:
                vnc.close(shutdown_reactor=True)
            except Exception:                     # noqa: BLE001
                pass
        emu.terminate()
        if "bootLogReceipts" not in verdict:
            fast_path.receipts(emu.log_text(), runner="uidump-live-shutdown")
        if _prior_pause_at_modal is None:
            os.environ.pop("NS_E2E_SHUTDOWN_PAUSE_AT_MODAL", None)
        else:
            os.environ["NS_E2E_SHUTDOWN_PAUSE_AT_MODAL"] = _prior_pause_at_modal


if __name__ == "__main__":
    harness.hard_exit(main())
