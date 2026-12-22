#!/usr/bin/env python3
"""[ONE-OFF EXAMPLE — not a standing gate; a worked example of the discovery pattern.]

DISCOVERY: boot OS 9 (to Finder) + attach the E2E Apps disk, launch AltiVec Fractal Carbon via
Finder keyboard type-select, and dump its UI (screen / windows / menus + cmd-keys) at each stage so we
can build the real workload drive-steps from facts. Throwaway/iterative; not the final scenario.

Run:  cd SheepShaver/e2e
      NS_E2E_DISK=/Users/Shared/macemu/macos9_fresh.dsk NS_INPUT_LOCKOUT=1 .venv/bin/python run_fc_discover.py
(appsdisk comes from assets/apps.dsk -> e2e-apps.dsk, or NS_E2E_APPSDISK.)
"""
import os
import tempfile
import time
from pathlib import Path

from sse2e import disk, drive, fast_path, harness, observe, runner, scenario, uidump
from sse2e.vnc import Vnc

HERE = Path(__file__).parent
EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5950)

# The current and pre-504 E2E Apps catalogs both publish this exact APPL/ddPF
# entry (docs/dev/HOST-SIDE-MAC-SOFTWARE-INSTALL.md). Power Fractal is a separate app.
FRACTAL_APP = "AltiVec Fractal Carbon"
FRACTAL_TYPE = b"APPL".hex()
FRACTAL_CREATOR = b"ddPF".hex()


def _dump(tag, dump_dir):
    try:
        snap = uidump.snapshot(str(dump_dir), timeout=10.0)
    except Exception as e:
        print(f"--- {tag}: snapshot unavailable: {e}", flush=True)
        return None
    print(f"\n===== {tag} =====", flush=True)
    print(snap.render(), flush=True)
    if snap.menu_bar:
        for m in snap.menu_bar.menus:
            items = ", ".join(f"{it.text!r}{'=⌘'+it.cmd_key if it.cmd_key else ''}"
                              for it in m.items) or "(none)"
            print(f"   menu {m.title!r}: {items}", flush=True)
    return snap


def main() -> int:
    assets = harness.check_preconditions(need_disk=True)
    if assets is None:
        return 1
    if not assets.appsdisk:
        print("FAIL: no apps disk (set NS_E2E_APPSDISK or assets/apps.dsk)")
        return 1

    work = Path(tempfile.mkdtemp(prefix="ss-fc-"))
    dump_dir = work / "ui"
    dump_dir.mkdir()

    boot_copy = disk.copy_pristine(Path(assets.disk), work)
    apps_copy = disk.copy_pristine(Path(assets.appsdisk), work)
    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.template", work / "test.prefs",
        rom=assets.rom, disk=str(boot_copy),
        appsdisk_line=disk.appsdisk_line(str(apps_copy)), vncport=VNCPORT,
    )
    problem = runner.preflight(str(boot_copy), str(apps_copy))
    if problem:
        print(f"FAIL: preflight — {problem}")
        return 1

    emu = runner.Runner(
        argv=[str(EMULATOR), "--config", str(prefs)],
        env={**os.environ, "NS_UI_DUMP_DIR": str(dump_dir), "NS_UI_FOREGROUND_SNAPSHOT": "1"},
    )
    cleanup_ok = True
    try:
        emu.start()
        ev = scenario._await_boot_ready(emu, 120.0)
        if ev is None:
            print("FAIL: boot timed out (no [BOOT] idle)")
            print(emu.log_text()[-1800:])
            return 1
        if not scenario._await_ready(emu, 60.0):
            print("FAIL: Finder did not reach [READY] desktop settled", flush=True)
            print(emu.log_text()[-1800:])
            return 1
        time.sleep(3.0)

        vnc = runner.attach_runner_console(emu, legacy_port=VNCPORT, vnc_factory=Vnc)
        vnc_closed = True
        try:
            snap = _dump("settled Finder (before launch)", dump_dir)
            # figure out a safe empty-desktop click point from the screen size
            scr = (snap.raw.get("screen") if snap else None) or {"width": 800, "height": 600}
            ex, ey = scr["width"] // 2, scr["height"] - 30  # bottom-center is empty desktop

            print(f"\n>>> click empty desktop ({ex},{ey}); type-select 'E2E' volume; Cmd-O", flush=True)
            vnc.click(ex, ey); time.sleep(1.0)
            vnc.type_text("E2E"); time.sleep(1.2)
            vnc.key("super-o"); time.sleep(4.0)
            _dump("after open E2E Apps volume", dump_dir)

            print("\n>>> type-select 'AltiVec' app; Cmd-O to launch", flush=True)
            vnc.type_text("AltiVec"); time.sleep(1.2)
            launch_cursor = len(emu.log_text().splitlines())
            vnc.key("super-o")
            launched = scenario._await_since(
                emu, launch_cursor, lambda event: event.app == FRACTAL_APP
                and not event.modal, 40.0, "Fractal Carbon launch")
            # Keep the screenshot even when the expected app did not launch.
            try:
                shot = HERE / "artifacts"; shot.mkdir(exist_ok=True)
                vnc.capture(str(shot / "fc_discover.png"))
                print(f"\nscreenshot -> {shot/'fc_discover.png'}", flush=True)
            except Exception as e:
                print(f"screenshot failed: {e}", flush=True)
            with uidump.foreground_snapshots():
                app_ui = _dump("after requesting AltiVec Fractal Carbon", dump_dir)
            if launched is None:
                print("FAIL: AltiVec Fractal Carbon did not become frontmost", flush=True)
                return 1
            if app_ui is None:
                print("FAIL: no UI dump after the Fractal Carbon launch", flush=True)
                return 1
        finally:
            try:
                vnc.close()
            except Exception as exc:
                vnc_closed = False
                print(f"WARNING: Fractal VNC teardown failed: {exc}", flush=True)

        if not vnc_closed:
            return 1
        # A log transition can outlive the app. Require the current, nonce-bound
        # foreground snapshot to agree with the latest post-launch app event.
        events = (observe.parse_app(line) for line in
                  reversed(emu.log_text().splitlines()[launch_cursor:]))
        front = next((event for event in events if event is not None), None)
        owner = app_ui.foreground_process
        if (front is None or front.modal or front.app != FRACTAL_APP
                or owner is None or not owner.named(FRACTAL_APP)
                or owner.type_hex != FRACTAL_TYPE or owner.signature_hex != FRACTAL_CREATOR
                or app_ui.modal_active):
            print("FAIL: Fractal Carbon did not own the inspected foreground UI", flush=True)
            return 1
        if not emu.is_running():
            print("FAIL: emulator exited before the shutdown request", flush=True)
            return 1
        shutdown_cursor = len(emu.log_text())
        emu.request_shutdown()
        code = emu.wait(15.0)
        if not drive.clean_shutdown(code, emu.log_text()[shutdown_cursor:]):
            print(f"FAIL: authentic guest shutdown was not observed (exit={code})", flush=True)
            return 1
    finally:
        try:
            emu.terminate()
        except Exception as exc:
            cleanup_ok = False
            print(f"WARNING: Fractal process teardown failed: {exc}", flush=True)
        try:
            fast_path.receipts(emu.log_text(), runner="fc-discover")
        except Exception as exc:
            cleanup_ok = False
            print(f"WARNING: Fractal boot log receipts unavailable: {exc}", flush=True)
    if not cleanup_ok:
        return 1
    print("\n[discover] done — UI dumped above. Review to build the workload drive-steps.", flush=True)
    return 0


if __name__ == "__main__":
    harness.hard_exit(main())
