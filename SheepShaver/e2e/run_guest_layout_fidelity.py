#!/usr/bin/env python3
"""Check physical Y and dead-key behavior on the 8.6 Finder fixture (#789).

Native RPC sends the identical ADB position 0x10 before and after a Keyboard
control panel and menu action intended to select Swiss German. The stopped
HFS clone proves the characters Finder committed, without identifying the
active KCHR or exercising any RFB wire encoding.
"""
from __future__ import annotations

import json
import os
import secrets
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from sse2e import (config, disk, drive, fast_path, harness, layout_fidelity,  # noqa: E402
                   finder, runner, session, uidump, waits)
from sse2e.console_frame import RpcConsole  # noqa: E402
from sse2e.runner import Runner  # noqa: E402

EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"

# The Mac OS 8.6 Keyboard control panel uses a custom list, so UI introspection
# cannot enumerate its rows. These offsets are relative to the measured dialog
# content bounds, not the screen: Swiss German is the third visible row in this
# fixture, while U.S. is the checked fourth-row control. Keeping the selected
# fixture explicit below prevents this bounded coordinate from silently becoming
# a claim about another release or a differently scrolled list.
SWISS_GERMAN_CHECKBOX = (35, 132)


def _prepare_desktop(console: RpcConsole, dump_dir: str, emulator: Runner) -> None:
    # Plain 8.6 snapshots lack Process Manager ownership. Keep the three-sample
    # Finder menu witness from the modifier test before sending any shortcuts.
    stable = 0

    def owns_menu(snap):
        nonlocal stable
        titles = {m.title for m in snap.menu_bar.menus} if snap.menu_bar else set()
        stable = stable + 1 if finder.is_finder_owner(snap) and {"File", "Special"} <= titles else 0
        return stable >= 3

    waits.wait_for_snapshot(
        lambda timeout: uidump.snapshot(dump_dir, timeout=timeout), owns_menu,
        timeout=40, poll=0.5, alive=emulator.is_running, step="guest_layout_finder",
    )
    finder.close_to_desktop(None, vnc=console, dump_dir=dump_dir, alive=emulator.is_running)


def _tap(console: RpcConsole, position: str) -> None:
    # Preserve the measured key dwell and separation across the native ADB edges.
    console.key_down(position)
    try:
        time.sleep(0.35)
    finally:
        console.key_up(position)
    time.sleep(0.35)


def _compose_e_acute(console: RpcConsole) -> None:
    console.key_down("loption")
    try:
        _tap(console, "e")
    finally:
        console.key_up("loption")
    _tap(console, "e")


def _new_folder(console: RpcConsole, prefix: str, send_suffix) -> None:
    """Create one Finder folder whose final character is sent by the arm under test."""
    # Retain the Command hold across the N tap used by this 8.6 fixture.
    console.key_down("lmeta")
    try:
        time.sleep(0.15)
        console.key("n")
        time.sleep(0.15)
    finally:
        console.key_up("lmeta")
    time.sleep(2.0)
    console.type_text(prefix, delay=0.12)
    send_suffix()
    console.key("enter")
    time.sleep(1.0)


def _request_swiss_german(console: RpcConsole, dump_dir: str, emulator: Runner) -> dict[str, int]:
    """Request the measured Swiss German row and keyboard menu item."""
    for name, parent in (
        ("emu  mac", None),
        ("System Folder", "emu  mac"),
        ("Control Panels", "System Folder"),
    ):
        uidump.finder_open_and_wait(
            console, dump_dir, name, window_title=name, parent_title=parent,
            alive=emulator.is_running,
        )
    snap = uidump.finder_open_and_wait(
        console, dump_dir, "Keyboard", title_contains="Keyboard",
        parent_title="Control Panels", alive=emulator.is_running, timeout=25.0,
    )
    panel = snap.front_window()
    if panel is None or panel.title != "Keyboard":
        raise RuntimeError("Keyboard control panel did not become the front window")
    x = panel.content_bounds.left + SWISS_GERMAN_CHECKBOX[0]
    y = panel.content_bounds.top + SWISS_GERMAN_CHECKBOX[1]
    console.click(x, y, settle=1.2)
    console.key("super-w")

    # Return to the desktop before using the global layout menu. Leaving Control
    # Panels frontmost would make Command-N target that window, reproducing the
    # false-consumer failure the modifier gate originally caught.
    _prepare_desktop(console, dump_dir, emulator)

    # Selecting the menu is more deterministic than historical shortcuts:
    # Command-Space switches scripts, while Command-Option-Space varies by System.
    # With exactly U.S. + Swiss German enabled, the first menu item is Swiss German.
    screen_width = int((snap.raw.get("screen") or {}).get("width", 0))
    if screen_width != 800:
        raise RuntimeError(
            f"layout-menu coordinate is qualified only at 800px; got {screen_width}")
    menu_x = screen_width - 105
    console.open_menu_and_capture(
        menu_x, str(HERE / "artifacts" / "guest-layout-menu.png"), settle=1.0)
    # This system's extra keyboard menu uses sticky click selection; unlike the
    # application pull-downs, a held drag returns to U.S. without changing KCHR.
    # Open and choose with two complete clicks, matching the measured user action.
    console.click(menu_x, 10, settle=0.8)
    time.sleep(0.8)
    console.click(menu_x - 35, 29, settle=0.8)
    time.sleep(1.0)
    console.capture(str(HERE / "artifacts" / "guest-layout-selected.png"))
    return {"checkbox_x": x, "checkbox_y": y, "layout_menu_x": menu_x}


def main() -> int:
    assets = config.resolve_assets()
    if not assets.finderdisk or not Path(assets.finderdisk).exists():
        print("UNMEASURED: no boots-to-Finder disk configured. Set NS_E2E_FINDER_DISK to "
              "the Mac OS 8.6 acceptance fixture; this gate refuses the Speedometer "
              "startup disk because typing into the wrong app proves nothing.")
        return 4
    fixture = Path(assets.finderdisk)
    transport = session.resolve_console_transport()
    if transport == "vnc":
        print("UNMEASURED: guest layout requires the native ADB console (shm or rpc)")
        return 4
    work = Path(tempfile.mkdtemp(prefix="ss-guest-layout-"))
    run_disk = disk.copy_pristine(fixture, work)
    if run_disk.samefile(fixture):
        print("FAIL: guest-layout clone aliases the source disk")
        return 1
    problem = runner.preflight(str(run_disk))
    if problem:
        print(f"FAIL: preflight — {problem}")
        return 1
    # Inspect the image that will actually boot. Source metadata and a source
    # nonce check cannot rule out a stale or different clone.
    try:
        fixture_evidence = layout_fidelity.inspect_fixture(run_disk)
    except (OSError, ValueError) as exc:
        print(f"FAIL: cannot inspect guest-layout fixture: {exc}")
        return 1
    if not fixture_evidence.qualified:
        print("UNMEASURED: guest layout acceptance is bounded to the measured 4 GiB bare-HFS "
              "'emu  mac' Mac OS 8.6 fixture with U.S. and Swiss German KCHR resources; "
              f"got {fixture_evidence!r}. The custom-list coordinate must not be "
              "generalized to another System release.")
        return 4
    config.require_asset(assets.rom, "rom")
    preboot_names = layout_fidelity.folder_names(run_disk)
    for _attempt in range(10):
        nonce = str(secrets.randbelow(900000) + 100000)
        expected = layout_fidelity.expected_names(nonce)
        if not any(name.startswith(nonce) for name in preboot_names):
            break
    else:
        print("FAIL: could not choose uncontaminated guest-layout result names")
        return 1
    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.template", work / "test.prefs",
        rom=assets.rom, disk=str(run_disk), appsdisk_line="", vncport=0,
    )

    artifacts = HERE / "artifacts"
    artifacts.mkdir(exist_ok=True)
    dump_dir = tempfile.mkdtemp(prefix="ss-ui-layout-")
    emulator = Runner(argv=[str(EMULATOR), "--config", str(prefs)],
                      env={**os.environ, "NS_UI_DUMP_DIR": dump_dir, "NS_ADB_KEY_TRACE": "1",
                           "NS_INPUT_LOCKOUT": "1"})
    report: dict[str, object] = {
        "schema_version": 2,
        "console_transport": transport,
        "input": "RPC INPUT_KEY (ADB)",
        "fixture": fixture.name,
        "preboot_clone_size": fixture_evidence.size,
        "intended_layout": "Swiss German",
        "active_kchr_verified": False,
        "fixture_evidence": {
            "image_type": fixture_evidence.image_type,
            "volume_name": fixture_evidence.volume_name,
            "system_version": fixture_evidence.system_version,
            "kchr_ids": fixture_evidence.kchr_ids,
        },
        "run_nonce": nonce,
        "preboot_nonce_overlap": False,
    }
    ok = False
    cleanup_errors: dict[str, str] = {}

    def cleanup_failed(phase: str, exc: Exception) -> None:
        cleanup_errors[phase] = str(exc)
        print(f"WARNING: guest-layout {phase} failed: {exc}", flush=True)

    try:
        emulator.start()
        if drive._await_boot_ready(emulator, 120.0) is None:
            report["failure_reason"] = "boot timed out (no [BOOT] idle)"
            print(f"FAIL: {report['failure_reason']}")
            return 1
        # Some 8.6 boots omit READY. The menu dwell and Desktop check still apply.
        report["ready_marker"] = drive._await_ready(emulator, drive.READY_TIMEOUT)

        console = emulator.attach_console(console_transport=transport)
        try:
            try:
                _prepare_desktop(console, dump_dir, emulator)
            except TimeoutError as exc:
                report["failure_reason"] = f"Finder desktop not confirmed: {exc}"
                print(f"INCONCLUSIVE: {report['failure_reason']}")
                return 1
            # RpcConsole resolves positions through its fixed US mapping. In
            # particular both y taps send 0x10 regardless of the current guest layout.
            _new_folder(console, f"{nonce}1", lambda: _tap(console, "y"))
            _new_folder(console, f"{nonce}2", lambda: _tap(console, "x"))
            _new_folder(console, f"{nonce}3", lambda: _compose_e_acute(console))
            report["layout_ui"] = _request_swiss_german(console, dump_dir, emulator)
            _prepare_desktop(console, dump_dir, emulator)
            _new_folder(console, f"{nonce}4", lambda: _tap(console, "y"))
            console.capture(str(artifacts / "guest-layout-named-folders.png"))
        finally:
            try:
                console.close()
            except Exception as exc:
                cleanup_failed("native console teardown", exc)

        # All four Finder actions must complete before asking the guest to flush the clone.
        # The HFS consumer witness is read only after the process has stopped.
        if cleanup_errors:
            return 1
        if not emulator.is_running():
            report["failure_reason"] = "emulator exited before the shutdown request"
            print(f"FAIL: {report['failure_reason']}")
            return 1
        emulator.request_shutdown()
        code = emulator.wait(timeout=90.0)
        clean = code is not None and drive.clean_shutdown(code, emulator.log_text())
        report["clean_shutdown"] = clean
        if code is None:
            report["failure_reason"] = "guest did not exit; refusing to read a live disk"
            print(f"FAIL: {report['failure_reason']}")
            return 1

        # Legacy input paths may lack a hardware ADB summary. This diagnostic
        # never substitutes for the four committed folder names.
        report["adb_summary"] = next((line for line in emulator.log_text().splitlines()
                                      if line.startswith("[ADB-KEY] summary ")), None)
        names = layout_fidelity.folder_names(run_disk)
        verdict = layout_fidelity.classify_names(names, expected)
        report["consumer"] = {
            "ok": verdict.ok,
            "reason": verdict.reason,
            "observed": verdict.observed,
            "expected": expected,
        }
        ok = verdict.ok and clean
        if not verdict.ok:
            report["failure_reason"] = verdict.reason
            print(f"FAIL: {verdict.reason}")
        elif not clean:
            report["failure_reason"] = f"names were correct but shutdown was not authentic (code={code})"
            print(f"FAIL: {report['failure_reason']}")
    except Exception as exc:
        report.setdefault("failure_reason", str(exc))
        raise
    finally:
        # Keep the first failure and collect the owned log even if the stop fails.
        try:
            emulator.terminate()
        except Exception as exc:
            cleanup_failed("process teardown", exc)
        try:
            report["bootLogReceipts"] = fast_path.receipts(
                emulator.log_text(), runner="guest-layout-fidelity")
        except Exception as exc:
            cleanup_failed("boot log evidence", exc)
        if cleanup_errors:
            report["cleanup_errors"] = cleanup_errors
            report.setdefault("failure_reason", next(iter(cleanup_errors.values())))
        report["ok"] = ok and not cleanup_errors
        try:
            (artifacts / "guest-layout-fidelity.json").write_text(
                json.dumps(report, indent=2, sort_keys=True, ensure_ascii=False) + "\n")
        except OSError as exc:
            cleanup_failed("report write", exc)

    if not ok or cleanup_errors:
        return 1
    print("PASS: Finder wrote 'y' then 'z' for ADB 0x10, 'é' for Option-E,E and 'x' for KeyX.")
    return 0


if __name__ == "__main__":
    harness.hard_exit(main())
