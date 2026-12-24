#!/usr/bin/env python3
"""Prove non-US positions, dead keys, and guest KCHR ownership end to end (#789).

The QEMU Extended Key Event wire test proves which ADB position SheepShaver emits,
but that trace cannot prove what Mac OS does with it. This scenario crosses the
consumer boundary: Mac OS names four Finder folders, the guest shuts down cleanly,
and the host reads the names from the stopped per-run HFS clone.

The two layout arms send the *identical* German-style event (keysym ``z`` at the
physical US-``y``/KeyY position). U.S. KCHR must write ``y``; after the Keyboard
control panel enables Swiss German and its real keyboard menu selects it, the same
position must write ``z``. That difference can only be owned by the guest layout.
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

import run_modifier_fidelity as modifier_gate  # noqa: E402
from sse2e import (config, disk, drive, fast_path, harness, layout_fidelity,  # noqa: E402
                   runner, uidump)
from sse2e.vnc import Vnc
from sse2e.qemu_key_client import QemuKeyClient, XT  # noqa: E402
from sse2e.runner import Runner  # noqa: E402

EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5955)

KEYSYM_Z = ord("z")
KEYSYM_X = ord("x")
KEYSYM_E = ord("e")
KEYSYM_ALT_L = 0xFFE9

# The Mac OS 8.6 Keyboard control panel uses a custom list, so UI introspection
# cannot enumerate its rows. These offsets are relative to the measured dialog
# content bounds, not the screen: Swiss German is the third visible row in this
# fixture, while U.S. is the checked fourth-row control. Keeping the selected
# fixture explicit below prevents this bounded coordinate from silently becoming
# a claim about another release or a differently scrolled list.
SWISS_GERMAN_CHECKBOX = (35, 132)


def _new_folder(vnc: Vnc, prefix: str, send_suffix) -> None:
    """Create one Finder folder whose final character is sent by the arm under test."""
    modifier_gate._hold_command(vnc, "n")
    time.sleep(1.5)
    vnc.type_text(prefix, delay=0.12)
    send_suffix()
    vnc.key("enter")
    time.sleep(1.0)


def _enable_swiss_german(vnc: Vnc, dump_dir: str, emulator: Runner) -> dict[str, int]:
    """Use the real Finder and Keyboard control panel to add Swiss German."""
    for name, parent in (
        ("emu  mac", None),
        ("System Folder", "emu  mac"),
        ("Control Panels", "System Folder"),
    ):
        uidump.finder_open_and_wait(
            vnc, dump_dir, name, window_title=name, parent_title=parent,
            alive=emulator.is_running,
        )
    snap = uidump.finder_open_and_wait(
        vnc, dump_dir, "Keyboard", title_contains="Keyboard",
        parent_title="Control Panels", alive=emulator.is_running, timeout=25.0,
    )
    panel = snap.front_window()
    if panel is None or panel.title != "Keyboard":
        raise RuntimeError("Keyboard control panel did not become the front window")
    x = panel.content_bounds.left + SWISS_GERMAN_CHECKBOX[0]
    y = panel.content_bounds.top + SWISS_GERMAN_CHECKBOX[1]
    vnc.click(x, y, settle=1.2)
    vnc.key("super-w")
    time.sleep(0.8)

    # Return to the desktop before using the global layout menu. Leaving Control
    # Panels frontmost would make Command-N target that window, reproducing the
    # false-consumer failure the modifier gate originally caught.
    modifier_gate._close_finder_windows(vnc)

    # Selecting the menu is more deterministic than historical shortcuts:
    # Command-Space switches scripts, while Command-Option-Space varies by System.
    # With exactly U.S. + Swiss German enabled, the first menu item is Swiss German.
    screen_width = int((snap.raw.get("screen") or {}).get("width", 0))
    if screen_width != 800:
        raise RuntimeError(
            f"layout-menu coordinate is qualified only at 800px; got {screen_width}")
    menu_x = screen_width - 105
    vnc.open_menu_and_capture(
        menu_x, str(HERE / "artifacts" / "guest-layout-menu.png"), settle=1.0)
    # This system's extra keyboard menu uses sticky click selection; unlike the
    # application pull-downs, a held drag returns to U.S. without changing KCHR.
    # Open and choose with two complete clicks, matching the measured user action.
    vnc.click(menu_x, 10, settle=0.8)
    time.sleep(0.8)
    vnc.click(menu_x - 35, 29, settle=0.8)
    time.sleep(1.0)
    vnc.capture(str(HERE / "artifacts" / "guest-layout-selected.png"))
    return {"checkbox_x": x, "checkbox_y": y, "layout_menu_x": menu_x}


def main() -> int:
    assets = config.resolve_assets()
    if not assets.finderdisk or not Path(assets.finderdisk).exists():
        print("UNMEASURED: no boots-to-Finder disk configured. Set NS_E2E_FINDER_DISK to "
              "the Mac OS 8.6 acceptance fixture; this gate refuses the Speedometer "
              "startup disk because typing into the wrong app proves nothing.")
        return 4
    fixture = Path(assets.finderdisk)
    try:
        fixture_evidence = layout_fidelity.inspect_fixture(fixture)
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

    work = Path(tempfile.mkdtemp(prefix="ss-guest-layout-"))
    # A fresh numeric nonce makes each consumer result unique while typing the
    # same under U.S. and Swiss German. Proving the names absent on the pristine
    # source closes the otherwise-valid false pass where an old run left them.
    source_names = modifier_gate.hfs_names(fixture, work / "source-hfs-state")
    for _attempt in range(10):
        nonce = str(secrets.randbelow(900000) + 100000)
        expected = layout_fidelity.expected_names(nonce)
        if source_names.isdisjoint(expected.values()):
            break
    else:
        print("FAIL: could not choose uncontaminated guest-layout result names")
        return 1
    run_disk = disk.copy_pristine(fixture, work)
    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.template", work / "test.prefs",
        rom=assets.rom, disk=str(run_disk), appsdisk_line="", vncport=VNCPORT,
    )
    problem = runner.preflight(str(run_disk))
    if problem:
        print(f"FAIL: preflight — {problem}")
        return 1

    artifacts = HERE / "artifacts"
    artifacts.mkdir(exist_ok=True)
    dump_dir = tempfile.mkdtemp(prefix="ss-ui-layout-")
    os.environ["NS_UI_DUMP_DIR"] = dump_dir
    os.environ["NS_VNC_INPUT_TRACE"] = "1"

    emulator = Runner(argv=[str(EMULATOR), "--config", str(prefs)])
    report: dict[str, object] = {
        "schema_version": 1,
        "fixture": fixture.name,
        "source_disk_size": fixture.stat().st_size,
        "fixture_evidence": {
            "image_type": fixture_evidence.image_type,
            "volume_name": fixture_evidence.volume_name,
            "system_version": fixture_evidence.system_version,
            "kchr_ids": fixture_evidence.kchr_ids,
        },
        "run_nonce": nonce,
        "source_overlap": False,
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
        ready_marker = drive._await_ready(emulator, drive.READY_TIMEOUT)
        report["ready_marker"] = ready_marker
        if not ready_marker:
            # Some known-good 8.6 boots miss the optional post-boot marker. Finder
            # activation below remains the authoritative readiness/ownership gate.
            time.sleep(2.0)

        vnc = runner.attach_runner_console(emulator, legacy_port=VNCPORT, vnc_factory=Vnc)
        try:
            qemu = QemuKeyClient(port=VNCPORT)
            try:
                if not modifier_gate._activate_finder(vnc, dump_dir):
                    report["failure_reason"] = "Finder never owned the menu bar; no guest typing is valid"
                    print(f"INCONCLUSIVE: {report['failure_reason']}")
                    return 1
                modifier_gate._close_finder_windows(vnc)
                qemu.request_qemu_extension()

                # German-host event under initial U.S. KCHR: physical position wins -> y.
                _new_folder(vnc, f"{nonce}1", lambda: qemu.tap_position("KeyY", KEYSYM_Z))

                # A client that never negotiates the extension remains a working control.
                _new_folder(vnc, f"{nonce}2", lambda: qemu.tap_keysym(KEYSYM_X))

                # U.S. Option-e is a dead key. The accent must remain pending until
                # the following e and then commit as one MacRoman character.
                def compose_e_acute() -> None:
                    qemu.send_qemu_key(KEYSYM_ALT_L, XT["AltLeft"], True)
                    qemu.tap_position("KeyE", KEYSYM_E)
                    qemu.send_qemu_key(KEYSYM_ALT_L, XT["AltLeft"], False)
                    qemu.tap_position("KeyE", KEYSYM_E)

                _new_folder(vnc, f"{nonce}3", compose_e_acute)
                report["layout_ui"] = _enable_swiss_german(vnc, dump_dir, emulator)

                # Byte-for-byte the same semantic event as arm 1. Only guest KCHR changed.
                _new_folder(vnc, f"{nonce}4", lambda: qemu.tap_position("KeyY", KEYSYM_Z))
                vnc.capture(str(artifacts / "guest-layout-named-folders.png"))
            finally:
                try:
                    qemu.close()
                except Exception as exc:
                    cleanup_failed("QEMU client teardown", exc)
        finally:
            try:
                vnc.close(shutdown_reactor=True)
            except Exception as exc:
                cleanup_failed("VNC teardown", exc)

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

        names = modifier_gate.hfs_names(run_disk, work / "hfs-state")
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
    print("PASS: guest KCHR owns the character — identical KeyY/z events wrote "
          "U.S. 'y' and Swiss-German 'z'; dead-key 'é' and legacy input also passed")
    return 0


if __name__ == "__main__":
    harness.hard_exit(main())
