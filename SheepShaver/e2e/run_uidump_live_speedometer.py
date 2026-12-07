#!/usr/bin/env python3
"""#1046 live gate (cheap path): source-labelled live dialog-item state on a REAL, already-booted guest.

Captures the #1046 live-acceptance fixture from a GUARANTEED, CI-green modal -- Speedometer's
"choose a disk" dialog -- without any ISO install and without touching the guest shutdown/idle
machinery (the reason the earlier install and Shut-Down-dialog carriers both failed, for causes
outside #1046's scope).

MECHANISM, ALL REUSED FROM `scenario.run_benchmark` (the `make e2e-bench` path, proven in CI):
boot `bench.dsk` (Speedometer auto-launches from the guest Startup Items) -> dismiss the splash ->
Cmd+A ("run all") -> the modal "choose a disk" dialog appears deterministically. The ONE thing this
runner changes vs. the benchmark: instead of dismissing that dialog with a blind `vnc.key("enter")`,
it reads the dialog's default button LIVE via #1046 and clicks it BY the introspected live rect
(`uidump.click_item(default=True)`) -- which is exactly the acceptance criterion:

    "a real guest alert's default button is read as live/actionable, clicked via the new
     live-aware path, and dismisses the alert -- captured as a committed fixture
     (raw snapshot + PNG + pixel evidence)."

WHAT IT CAPTURES: the raw Backend-A snapshot JSON of the live modal (with #1046's liveState/
actionable/rectSource populated -- the MEASURED proof the pre-#1046 authored-only fixtures lack),
a PNG, pixel/ring evidence at the live default-button rect, and provenance. The click both proves
the live-aware path and dismisses the alert (the benchmark then starts; the runner stops there).

Disk safety: boots a per-run pristine COW clone of `bench.dsk` (`disk.copy_pristine`), never the
shared image.

Run from SheepShaver/e2e/:  .venv/bin/python run_uidump_live_speedometer.py
Requires a logged-in macOS GUI session + the `bench.dsk` asset (Mac OS 9 + Speedometer). ~2-4 min.
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import tempfile
import time
from pathlib import Path

from sse2e import disk, fast_path, harness, runner as runner_mod, scenario, uidump
from sse2e.vnc import Vnc

# Pixel-evidence helpers shared with the install-path runner (pure functions; import is side-effect
# free -- its env overrides are gated behind `if __name__ == "__main__"`).
from run_uidump_live_items import nonbackground_fraction, dark_ring_fraction

HERE = Path(__file__).resolve().parent
EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
FIXTURES_DIR = HERE / "tests" / "fixtures"
FIXTURE_JSON = FIXTURES_DIR / "uidump-live-choose-disk-dialog.json"
FIXTURE_PNG = FIXTURES_DIR / "uidump-live-choose-disk-dialog.png"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5952)


def log(msg: str) -> None:
    print(msg, flush=True)


def _finish(verdict: dict, rc: int) -> int:
    print(json.dumps(verdict, indent=2), flush=True)
    return rc


def main(argv=None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--work", type=Path, default=None)
    # #2309: the committed fixture is test_uidump.py's baseline. A routine run used to
    # overwrite it, dirtying the tree (dirty-tree gates then refused) and inviting an
    # accidental re-baseline. Re-capture only on request; otherwise keep it in --work.
    ap.add_argument("--update-fixture", action="store_true",
                    help="overwrite the committed tests/fixtures/ capture (deliberate re-capture)")
    args = ap.parse_args(argv)

    assets = harness.check_preconditions(need_disk=True)
    if assets is None:
        return 1

    work = args.work or Path(tempfile.mkdtemp(prefix="ss-uidump-live-speedo-"))
    work.mkdir(parents=True, exist_ok=True)
    dump_dir = work / "uidump"
    dump_dir.mkdir(exist_ok=True)
    run_disk = disk.copy_pristine(Path(assets.disk), work)   # per-run pristine COW copy (safe)
    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.template", work / "bench.prefs",
        rom=assets.rom, disk=str(run_disk), vncport=VNCPORT,
    )
    problem = runner_mod.preflight(assets.disk)
    if problem:
        log(f"FAIL: preflight -- {problem}")
        return 1

    os.environ["NS_UI_DUMP_DIR"] = str(dump_dir)
    emu = runner_mod.Runner(argv=[str(EMULATOR), "--config", str(prefs)])
    emu.start()
    verdict: dict = {"schema_version": 1, "fixture_captured": False, "verdict": "FAIL"}
    vnc = None
    try:
        if scenario._await_boot_ready(emu, 120.0) is None:
            log("FAIL: boot timed out (no [BOOT] idle)")
            verdict["error"] = "boot timed out"
            log(emu.log_text()[-1500:])
            return _finish(verdict, 1)
        if not scenario._await_app(emu, "Speedometer", scenario.SPEEDO_LAUNCH_TIMEOUT):
            log("FAIL: Speedometer did not auto-launch")
            verdict["error"] = "speedometer did not launch"
            log(emu.log_text()[-1500:])
            return _finish(verdict, 1)
        vnc = Vnc(port=VNCPORT)

        # splash -> main window (resend Enter until the first non-modal Speedometer state)
        if scenario._drive_until(emu, vnc, "enter",
                                 lambda e: "Speedometer" in e.app and not e.modal,
                                 "splash->main", timeout=40.0, resend=3.0) is None:
            log("FAIL: splash did not dismiss to Speedometer's main window")
            verdict["error"] = "splash did not dismiss"
            return _finish(verdict, 1)
        vnc.key("esc")
        time.sleep(0.5)  # dismiss the optional registration prompt (absent on this build)

        # Cmd+A ("run all") -> the modal "choose a disk" dialog
        if scenario._drive_until(emu, vnc, "super-a", lambda e: e.modal,
                                 "choose-disk dialog", timeout=20.0, resend=4.0) is None:
            log("FAIL: choose-disk dialog did not appear after Cmd+A")
            verdict["error"] = "choose-disk dialog did not appear"
            return _finish(verdict, 1)

        snap = uidump.snapshot(str(dump_dir), timeout=8.0)
        dlg = snap.front_dialog()
        if dlg is None:
            fw = snap.front_window()
            log(f"FAIL: front is not a dialog after Cmd+A (front={fw.title if fw else None!r})")
            verdict["error"] = "front is not a dialog"
            return _finish(verdict, 1)
        log(f"[modal] choose-disk: title={dlg.title!r} default_item={dlg.default_item} "
            f"items={[(i.type, i.text) for i in dlg.items]}")

        shot = work / "choose-disk.png"
        try:
            vnc.capture(str(shot))
        except Exception as exc:                 # noqa: BLE001
            log(f"[warn] PNG capture failed: {exc}")
            shot = None

        # --- the #1046 proof: the dialog's default button must read LIVE + actionable ---
        default = uidump.default_button(dlg)
        if default is None:
            log("FAIL: #1046 did not prove any default button live/actionable on the choose-disk dialog")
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
            except Exception as exc:             # noqa: BLE001
                log(f"[warn] pixel evidence failed: {exc}")

        log(f"[fixture] default {default.text!r} liveState={default.live_state} "
            f"actionable={default.actionable} rectSource={default.rect_source} "
            f"textSource={default.text_source} content={content_fraction} ring={ring_fraction}")

        fixture = dict(snap.raw)
        fixture["_provenance"] = {
            "source": "run_uidump_live_speedometer.py",
            "guest": f"Mac OS {snap.raw.get('sysVersion', '?')} (bench.dsk, Speedometer; isolated COW copy)",
            "alert": "Speedometer 'choose a disk' modal dialog (raised by Cmd+A 'run all')",
            "default_button": default.text,
            "default_button_live_state": default.live_state,
            "default_button_actionable": default.actionable,
            "default_button_rect_source": default.rect_source,
            "default_button_text_source": default.text_source,
            "content_fraction": content_fraction,
            "ring_fraction": ring_fraction,
            "note": "MEASURED live #1046 fixture -- liveState/actionable populated from a real guest "
                    "ControlRecord read, unlike the authored-only pre-#1046 fixtures.",
        }
        out_json, out_png = ((FIXTURE_JSON, FIXTURE_PNG) if args.update_fixture
                             else (work / FIXTURE_JSON.name, work / FIXTURE_PNG.name))
        out_json.parent.mkdir(parents=True, exist_ok=True)
        out_json.write_text(json.dumps(fixture, indent=2) + "\n")
        if shot is not None and shot.exists():
            shutil.copyfile(shot, out_png)
        log(f"[fixture] wrote {out_json} + {out_png.name}"
            + ("" if args.update_fixture else " (committed fixture untouched; --update-fixture to replace it)"))
        verdict.update({
            "fixture_captured": True,
            "default_button_text": default.text,
            "default_button_live_state": default.live_state,
            "default_button_actionable": default.actionable,
        })

        # --- the click: dismiss via the NEW live-aware path (by the introspected live rect) ---
        log(f"[click] click_item(default=True) -> {default.text!r} via the live-aware path")
        pt = uidump.click_item(vnc, snap, dlg, default=True)
        log(f"[click] clicked at {pt}; the choose-disk alert should now retire")

        # Verify the alert is dismissed (the modal goes away as the benchmark starts).
        dismissed = False
        deadline = time.monotonic() + 30.0
        while time.monotonic() < deadline:
            try:
                s2 = uidump.snapshot(str(dump_dir), timeout=3.0)
            except TimeoutError:
                continue
            if not s2.modal_active or s2.front_dialog() is None:
                dismissed = True
                break
            time.sleep(0.5)
        verdict["alert_dismissed"] = dismissed
        if dismissed:
            verdict["verdict"] = "PASS"
            log("PASS: live actionable default button read + clicked by the #1046 path -> "
                "choose-disk alert dismissed")
            return _finish(verdict, 0)
        log("FAIL: the choose-disk alert was still modal after the click")
        verdict["error"] = "alert not dismissed after click"
        return _finish(verdict, 1)
    finally:
        if vnc is not None:
            try:
                vnc.close(shutdown_reactor=True)
            except Exception:                    # noqa: BLE001
                pass
        emu.terminate()
        fast_path.receipts(emu.log_text(), runner="uidump-live-speedometer")


if __name__ == "__main__":
    harness.hard_exit(main())
