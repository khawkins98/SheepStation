#!/usr/bin/env python3
"""Drive the qualified Mac OS 8.6 AppleTalk producer for the VDE gate."""
from __future__ import annotations

import argparse
import time
from pathlib import Path

from sse2e import session, uidump


def wait_for_file(path: Path, timeout: float) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists():
            return
        time.sleep(0.1)
    raise TimeoutError(f"timed out waiting for {path}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dump-dir", required=True)
    parser.add_argument("--boot-log", type=Path, default=None)
    parser.add_argument("--vnc-port", type=int, default=0)
    parser.add_argument("--ready-file", required=True, type=Path)
    parser.add_argument("--first-trigger", required=True, type=Path)
    parser.add_argument("--post-trigger", required=True, type=Path)
    args = parser.parse_args()

    if args.boot_log is not None:
        vnc = session.open_console_for_log(
            args.boot_log, legacy_port=args.vnc_port or None,
        )
    else:
        from sse2e.vnc import Vnc

        vnc = Vnc(port=args.vnc_port)
    try:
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
        vnc.type_text("AppleTalk")
        time.sleep(1.0)
        vnc.key("super-o")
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
