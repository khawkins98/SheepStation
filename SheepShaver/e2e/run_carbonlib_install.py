#!/usr/bin/env python3
"""[ONE-OFF EXAMPLE — not a standing gate; a worked example of installer-driving.]

One-time CarbonLib 1.6 install, driven through the console by guest-UI introspection.

Boots the DEDICATED WRITABLE workload master (e2e-macos9-workload-boot.dsk — a copy of macos9_fresh, NOT
any of my masters; the install must persist so this is booted writable, not a per-run copy), with the
apps disk attached (it holds 'CarbonLib 1.6.smi'). Launches the self-mounting installer via Finder
type-select, then runs an ADAPTIVE loop: snapshot the screen, find an installer button by name
(Agree/Continue/Install/OK/Restart/Quit), click its rect center. Screenshots every step. Then clean
shutdown to persist, and the caller verifies host-side that CarbonLib landed in System Folder/Extensions.

Run:  cd SheepShaver/e2e && NS_INPUT_LOCKOUT=1 .venv/bin/python run_carbonlib_install.py
"""
import os
import tempfile
import time
from pathlib import Path

from sse2e import disk, fast_path, finder, harness, observe, runner, scenario, uidump
from sse2e.driver import UiDriver

HERE = Path(__file__).parent
EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5950)
BOOT = "/Users/Shared/macemu/e2e-macos9-workload-boot.dsk"   # writable, dedicated, persisted
APPS = "/Users/Shared/macemu/e2e-apps.dsk"
# Terminal buttons end a panel; ordered by preference (avoid Restart if a Quit/Continue exists).
BUTTONS = ["Continue", "Agree", "Accept", "Install", "OK", "Done", "Quit", "Restart", "Yes"]
TERMINAL = ("quit", "restart", "done")


def _snap(dump_dir, timeout=8.0):
    try:
        return uidump.snapshot(str(dump_dir), timeout=timeout)
    except Exception:
        return None


def _owned_panel(snap, log, cursor, owners):
    """Match the current window to the latest APP record since this Open."""
    front = snap.front_window() if snap else None
    if not front or not front.active or not front.visible or front.suspect or front.collapsed:
        return None
    event = next((e for line in reversed(log.splitlines()[cursor:])
                  if (e := observe.parse_app(line)) is not None), None)
    if not event or event.app not in owners or not event.win:
        return None
    if int(event.win, 16) != int(front._d.get("ptr") or "0", 16) or not int(event.win, 16):
        return None
    return front


def _find_button(front, labels):
    for label in labels:
        matches = [it for it in front.items if it.type == "button" and it.enabled
                   and it.actionable is True and it.text.casefold() == label.casefold()]
        if len(matches) == 1:
            return matches[0]
    return None


def main() -> int:
    assets = harness.check_preconditions()      # ROM check; disk/apps are explicit paths below
    if assets is None:
        return 1
    work = Path(tempfile.mkdtemp(prefix="ss-clinst-"))
    dump_dir = work / "ui"; dump_dir.mkdir()
    os.environ["NS_UI_DUMP_DIR"] = str(dump_dir)
    art = HERE / "artifacts"; art.mkdir(exist_ok=True)

    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.template", work / "test.prefs",
        rom=assets.rom, disk=BOOT, appsdisk_line=disk.appsdisk_line(APPS), vncport=VNCPORT,
    )
    print(f"  [install] booting WRITABLE {Path(BOOT).name} (persisted) + {Path(APPS).name} attached", flush=True)
    problem = runner.preflight(BOOT, APPS)
    if problem:
        print(f"FAIL: preflight — {problem}")
        return 1

    emu = runner.Runner(argv=[str(EMULATOR), "--config", str(prefs)])
    emu.start()
    try:
        if scenario._await_boot_ready(emu, 120.0) is None:
            print("FAIL: boot timed out")
            print(emu.log_text()[-1500:])
            return 1
        scenario._await_ready(emu, 60.0)
        time.sleep(3.0)

        vnc = emu.attach_console(legacy_port=VNCPORT)
        snap = _snap(dump_dir)
        scr = (snap.raw.get("screen") if snap else None) or {"width": 800, "height": 600}
        ex, ey = scr["width"] // 2, scr["height"] - 30

        driver = UiDriver(vnc=vnc, dump_dir=dump_dir, artifacts_dir=art,
                          log_fn=emu.log_text, alive=emu.is_running)

        def panel(cursor, owners, timeout, *, labels=None):
            deadline = time.monotonic() + timeout
            while (remaining := deadline - time.monotonic()) > 0:
                current = _snap(dump_dir, timeout=min(remaining, 4.0))
                front = _owned_panel(current, emu.log_text(), cursor, owners)
                if front is not None and (labels is None or _find_button(front, labels)):
                    return current, front
                time.sleep(0.25)
            raise RuntimeError(f"No matching active installer panel for {owners}")

        print(">>> open E2E Apps; launch 'CarbonLib 1.6.smi'", flush=True)
        vnc.click(ex, ey)
        finder.open_volume(driver, "E2E Apps", selection_name="E2E", select_settle=1.2)
        cursor = finder.dispatch_open(driver, "CarbonLib", parent_title="E2E Apps",
                                      select_settle=1.2, cursor=lambda: scenario._nlines(emu))
        current, front = panel(cursor, {"CarbonLib 1.6", "CarbonLib 1.6.smi"}, 50.0,
                               labels=("Agree", "Accept"))
        vnc.capture(str(art / "cl_license.png"))
        current, front = panel(cursor, {"CarbonLib 1.6", "CarbonLib 1.6.smi"}, 4.0,
                               labels=("Agree", "Accept"))
        agree = _find_button(front, ("Agree", "Accept"))
        if agree is None:
            raise RuntimeError("Missing actionable SMI license button")
        uidump.click_item(vnc, current, front, text=agree.text, type="button", actionable=True)
        # Mounted volumes can be present without any Finder window. Retain the
        # mount allowance, then require a fresh window before launching Apple.
        time.sleep(6.0)
        vnc.click(ex, ey)
        volume = finder.open_volume(driver, "CarbonLib", title_contains="CarbonLib", select_settle=1.2)
        vnc.capture(str(art / "cl_volume.png"))
        cursor = finder.dispatch_open(driver, "Apple", parent_title=finder.effective_front_window(volume).title,
                                      select_settle=1.2, cursor=lambda: scenario._nlines(emu))
        for step in range(18):
            vnc.capture(str(art / f"cl_inst{step:02d}.png"))
            current, front = panel(cursor, {"Apple SW Install"}, 45.0)
            button = _find_button(front, BUTTONS)
            if button:
                uidump.click_item(vnc, current, front, text=button.text, type="button", actionable=True)
                if button.text.casefold() in TERMINAL:
                    break
            elif (not front.is_dialog and current.front_window_is_dialog_record is False
                  and not current.modal_active and not front.items):
                # The Installer draws its document panel itself. Restrict its
                # default action to an observed installer-owned non-dialog.
                vnc.key("enter")
            else:
                raise RuntimeError(f"Unrecognized installer panel {front.title!r}")
            time.sleep(3.5)  # custom panels can repaint without an APP transition
        else:
            raise RuntimeError("Installer did not reach a terminal button")
        try:
            vnc.capture(str(art / "cl_final.png"))
        except Exception:
            pass
        vnc.close()

        # Let the machine settle (a forced Restart reboots; a Quit returns to Finder), then shut down
        # cleanly to flush the install to the writable master.
        time.sleep(20.0)
        emu.request_shutdown()
        code = emu.wait(45.0)
        print(f"  [install] shutdown exit code: {code}", flush=True)
        return 0
    finally:
        emu.terminate()
        fast_path.receipts(emu.log_text(), runner="carbonlib-install")


if __name__ == "__main__":
    harness.hard_exit(main())
