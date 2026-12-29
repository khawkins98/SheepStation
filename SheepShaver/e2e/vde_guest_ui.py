#!/usr/bin/env python3
"""Drive the qualified Mac OS 8.6 AppleTalk producer for the VDE gate."""
from __future__ import annotations

import argparse
import time
from pathlib import Path

from sse2e import finder, session, uidump, waits


def wait_for_file(path: Path, timeout: float) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists():
            return
        time.sleep(0.1)
    raise TimeoutError(f"timed out waiting for {path}")


def _read_boot_info(path: Path) -> tuple[Path, int, int | None]:
    fields: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if "=" in raw:
            key, value = raw.split("=", 1)
            fields[key.strip()] = value.strip()
    boot_log = Path(fields["boot_log"])
    vnc_port = int(fields.get("vnc_port") or 0)
    emu_text = fields.get("emu_pid", "")
    emu_pid = int(emu_text) if emu_text.isdigit() else None
    return boot_log, vnc_port, emu_pid


def _wait_for_desktop(dump_dir: str) -> None:
    # First idle can fire while Finder is still drawing. Plain 8.6
    # snapshots lack process ownership, so require a stable Finder menu
    # and the measured desktop before typing or using fixed coordinates.
    stable = 0

    def ready(snap):
        nonlocal stable
        titles = {m.title for m in snap.menu_bar.menus} if snap.menu_bar else set()
        screen = snap.raw.get("screen") or {}
        match = (finder.is_desktop_front(snap) and {"File", "Special"} <= titles
                 and (screen.get("width"), screen.get("height")) == (800, 600))
        stable = stable + 1 if match else 0
        return stable >= 3

    def sample(timeout):
        nonlocal stable
        try:
            return uidump.snapshot(dump_dir, timeout=timeout)
        except (TimeoutError, uidump.SnapshotUnavailable):
            # The wait retries transport errors without polling the predicate.
            stable = 0
            raise

    waits.wait_for_snapshot(
        sample, ready,
        timeout=40, poll=0.5, step="vde_guest_desktop",
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dump-dir", required=True)
    parser.add_argument("--boot-log", type=Path, default=None)
    parser.add_argument("--boot-info", type=Path, default=None)
    parser.add_argument("--vnc-port", type=int, default=0)
    parser.add_argument("--ready-file", required=True, type=Path)
    parser.add_argument("--first-trigger", required=True, type=Path)
    parser.add_argument("--post-trigger", required=True, type=Path)
    args = parser.parse_args()

    if args.boot_info is not None:
        wait_for_file(args.boot_info, 180.0)
        boot_log, vnc_port, emu_pid = _read_boot_info(args.boot_info)
        if not emu_pid:
            raise RuntimeError("Missing VDE guest PID in boot info")
        vnc = session.open_console_for_log(
            boot_log,
            expected_peer_pid=emu_pid,
            legacy_port=vnc_port or None,
        )
    elif args.boot_log is not None:
        vnc = session.open_console_for_log(
            args.boot_log, legacy_port=args.vnc_port or None,
        )
    else:
        from sse2e.vnc import Vnc

        vnc = Vnc(port=args.vnc_port)
    try:
        _wait_for_desktop(args.dump_dir)
        for name, parent in (
            ("emu  mac", None),
            ("System Folder", "emu  mac"),
            ("Control Panels", "System Folder"),
        ):
            uidump.finder_open_and_wait(
                vnc, args.dump_dir, name, window_title=name,
                parent_title=parent, timeout=25.0,
            )

        # This fixture's Finder type-select is more reliable than a visual icon
        # coordinate, but opening is kept explicit: a delayed double-click can
        # leave AppleTalk merely selected and make later popup clicks hit Finder.
        finder.dispatch_open(
            None, "AppleTalk", parent_title="Control Panels", vnc=vnc,
            dump_dir=args.dump_dir, select_settle=1.0, clear=False,
        )
        snapshot = uidump.wait_for_window(
            args.dump_dir, title="AppleTalk", timeout=25.0)
        panel = snapshot.front_window()
        if panel is None or panel.title != "AppleTalk":
            raise RuntimeError("AppleTalk control panel did not become frontmost")

        screen = snapshot.raw.get("screen") or {}
        if (int(screen.get("width", 0)), int(screen.get("height", 0))) != (800, 600):
            raise RuntimeError("VDE guest UI coordinates are qualified only at 800x600")

        # Mac OS 8.6 uses a custom popup that Backend A cannot enumerate. These
        # measured coordinates are deliberately bounded to the named 8.6 fixture:
        # popup centre (175,72), Ethernet row (140,47). Generalizing them across
        # System releases could silently select Modem or Printer Port instead.
        vnc.menu_select(175, 140, 47, menu_y=72, settle=0.7)
        time.sleep(1.0)
        vnc.key("super-w")
        uidump.wait_for_window(args.dump_dir, title="", timeout=10.0)
        # Save is the default button. Enter avoids a window-stacking-dependent
        # absolute click and is the same guest action a keyboard user performs.
        vnc.key("enter")
        time.sleep(4.0)
        args.ready_file.touch()

        wait_for_file(args.first_trigger, 60.0)
        # Finder's Apple menu and Chooser item are likewise measured on the fixed
        # 800x600 Mac OS 8.6 fixture. AppleShare selection starts a real NBP lookup,
        # giving the gate a repeatable guest-authored producer without disk hacks.
        vnc.menu_select(20, 80, 141, settle=0.6)
        time.sleep(3.0)
        vnc.click(227, 140, settle=0.5)

        wait_for_file(args.post_trigger, 60.0)
        # Re-selecting AppleShare asks the same live guest stack to repeat the NBP
        # lookup after endpoint replacement; the harness never manufactures it.
        vnc.click(227, 140, settle=0.5)
        time.sleep(3.0)
    finally:
        try:
            vnc.close()
        except Exception:
            # A concurrent guest lifecycle request can close VNC before the
            # client performs its polite disconnect.
            pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
