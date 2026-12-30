#!/usr/bin/env python3
"""Drive Mac OS 9.2.2 through the MCP server, and judge the result without it (#343).

MCP presses the menus, buttons and keys. Whether that worked is decided only from the engine's own
UI snapshots, the boot log, and the stopped disk. ``Mcp.do`` returns nothing, so no MCP reply can
reach a verdict; a refusal ends the run as FAIL, or UNMEASURED when the host caused it.

``--drop STEP`` skips one action and pretends it was accepted. The run must then FAIL at that step;
if it stops anywhere else it is UNMEASURED.

    make -C SheepShaver e2e-mcp-live SYSTEM=<installed 9.2.2 disk> [E2E_MCP_ARGS="--drop click"]
"""
from __future__ import annotations

import argparse
import json
import re
import secrets
import select
import signal
import sys
import tempfile
import threading
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "SheepStation/tools"))

import mcp_guest
from sse2e import bootvol, fast_path, hfs_extract, process_census, session, uidump

STEPS = ("menu", "interrupt", "submenu", "popup", "click", "save", "shutdown")
# Refusals caused by the host or a lost guest, not by what was asked.
HOST_REASONS = {"paused-by-user": "someone used the mouse or keyboard in the guest window",
                "stale-session": "MCP lost its session with the guest",
                "control-busy": "something else is controlling the guest",
                "input-observer-unavailable": "MCP could not watch for user input"}
CHECKBOX = "Show Launcher at system startup"


class Failed(Exception):
    """The guest did not do what MCP was asked, or MCP refused."""


class Unmeasured(Exception):
    """The harness or the host got in the way."""


class Mcp:
    def __init__(self, work: Path, drop: str | None):
        self.drop, self.serial, self.dropped = drop, 0, False
        self.user_input = work / "user-input"
        self.server = mcp_guest.start_server(work, "mcp-live", 600, "--user-input-file", str(self.user_input))

    def do(self, tool: str, *, step: str | None = None, interrupted: bool = False, **arguments) -> None:
        """Ask for one action. Its reply is printed for the log and deliberately not returned."""
        if step is not None and step == self.drop:
            self.dropped = True
            print(f"  DROPPED {tool} {arguments}", flush=True)
            return
        self.serial += 1
        request = {"jsonrpc": "2.0", "id": self.serial, "method": "tools/call",
                   "params": {"name": tool, "arguments": {"vm_id": "mac", **arguments}}}
        try:
            self.server.stdin.write(json.dumps(request) + "\n")
            self.server.stdin.flush()
        except OSError as exc:
            raise Unmeasured(f"MCP server is gone: {exc}") from exc
        while True:
            if not select.select([self.server.stdout], [], [], 60)[0]:
                raise Failed(f"{tool}: no reply in 60 s")
            line = self.server.stdout.readline()
            if not line:
                raise Unmeasured("MCP server ended")
            reply = json.loads(line)
            if reply.get("id") == self.serial:
                break
        if "error" in reply:
            reason = (reply["error"].get("data") or {}).get("reason")
            if interrupted and self.drop != "interrupt" and reason == "paused-by-user":
                print(f"  mcp {tool}: interrupted", flush=True)
                return                      # only the guest can say whether it stopped
            if reason in HOST_REASONS:
                raise Unmeasured(f"{tool}: {HOST_REASONS[reason]}")
            raise Failed(f"{tool} {arguments} refused: {reason}: {reply['error']['message']}")
        print(f"  mcp {tool} {arguments}", flush=True)

    def drag_until_interrupted(self, x: int, y: int, down: int) -> None:
        """Drag straight down, pausing half way. The user "touches the mouse" during that pause."""
        touch = threading.Timer(2.5, self.user_input.touch)
        if self.drop == "interrupt":
            self.dropped = True
            print("  DROPPED the user's touch", flush=True)
        else:
            touch.start()
        try:
            self.do("input_gesture", interrupted=True, wall_timeout_ms=20000, stall_timeout_ms=8000, steps=[
                {"x": x, "y": y, "buttons": 1, "dwell_ticks": 20},
                {"x": x, "y": y + down // 2, "buttons": 1, "dwell_ticks": 300},
                {"x": x, "y": y + down, "buttons": 1, "dwell_ticks": 20},
                {"x": x, "y": y + down, "buttons": 0, "dwell_ticks": 0}])
        finally:
            touch.cancel()

    def close(self) -> None:
        mcp_guest.stop_server(self.server)


class Guest:
    """What happened, read without MCP."""

    def __init__(self, work: Path):
        self.work, self.ui = work, work / "ui"
        self.asked = self.answered = 0      # snapshots, so "not seen" differs from "could not look"

    def snapshot(self) -> uidump.Snapshot | None:
        self.asked += 1
        try:
            with uidump.foreground_snapshots():
                snap = uidump.snapshot(self.ui, timeout=5)
        except (TimeoutError, uidump.SnapshotUnavailable, process_census.CensusUnmeasured):
            return None
        self.answered += 1
        return snap

    def front(self) -> uidump.Window | None:
        snap = self.snapshot()
        return snap.front_window() if snap else None

    def front_is(self, title: str) -> bool:
        front = self.front()
        return front is not None and front.title == title

    def items(self) -> list[uidump.Item]:
        front = self.front()
        return list(front.items) if front else []

    def finder(self) -> bool:
        snap = self.snapshot()
        return bool(snap and snap.menu_bar and any(m.title == "Special" for m in snap.menu_bar.menus))

    def checkbox(self) -> int | None:
        return next((i.value for i in self.items() if i.text == CHECKBOX), None)

    def popup_shows(self, choice: str) -> bool:
        return any(i.popup and i.popup.available and i.popup.selected_label == choice for i in self.items())

    def button(self, text: str) -> bool:
        return any(i.text == text and i.actionable for i in self.items())

    def log(self) -> str:
        launch = self.work / "launch.log"
        found = re.search(r"→ (/\S+/boot\.log)", launch.read_text(errors="replace")) if launch.exists() else None
        path = Path(found.group(1)) if found else None
        return path.read_text(errors="replace") if path and path.exists() else ""


def journey(mcp: Mcp, guest: Guest, volume: str, name: str, text: str) -> None:
    def until(condition, seconds: float) -> bool:
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if condition():
                return True
            if mcp.server.poll() is not None:
                raise Unmeasured("MCP server ended")
            time.sleep(0.4)
        return False

    def expect(what: str, condition, seconds: float = 20) -> None:
        guest.asked = guest.answered = 0
        if not until(condition, seconds):
            if guest.asked and not guest.answered:
                raise Unmeasured(f"{what}: no UI snapshot could be read")
            front = guest.front()
            raise Failed(f"{what}: not seen (front window {front.title if front else None!r})")
        if mcp.dropped:
            raise Unmeasured(f"{what}: seen although its action was dropped, so this check proves nothing")
        print(f"CHECK {what}: seen", flush=True)

    def menu(menu_title: str, item: str, submenu_item: str | None = None, step: str | None = None):
        sub = {"submenu_item_title": submenu_item} if submenu_item else {}
        mcp.do("held_menu_select", menu_title=menu_title, item_title=item, step=step, **sub)

    def choose(item: str) -> None:
        mcp.do("type_text", text=item)
        time.sleep(1)                       # the Finder's own type-to-select delay

    if not until(guest.finder, 240):
        raise Unmeasured("the Finder never came up")
    time.sleep(6)                           # late windows restored by the Finder
    expect("no window is open at the start", lambda: guest.front_is("Desktop"))

    menu("Apple", "Control Panels", step="menu")
    expect("menu opened a folder", lambda: guest.front_is("Control Panels"))

    # The user takes over in the middle of a drag. The window must drop where the pointer was: at its
    # old place the button never came up, and at the far end MCP carried on.
    was = guest.front().content_bounds
    mcp.drag_until_interrupted((was.left + was.right) // 2, was.top - 10, 120)
    expect("drag stopped half way", lambda: (now := guest.front()) is not None
           and now.title == "Control Panels" and abs(now.content_bounds.top - was.top - 60) < 15)
    time.sleep(6)                           # MCP waits 5 s after the user's last input

    choose("General Controls")
    menu("File", "Get Info", "General Information", step="submenu")
    expect("submenu opened Get Info", lambda: guest.front_is("General Controls Info"))
    expect("pop-up starts at None", lambda: guest.popup_shows("None"))
    mcp.do("select_popup", choice="Hot", current_value="None", step="popup")
    expect("pop-up shows the choice", lambda: guest.popup_shows("Hot"))
    menu("File", "Close Window")
    expect("window closed", lambda: guest.front_is("Control Panels"))

    menu("File", "Open")
    expect("control panel opened", lambda: guest.front_is("General Controls") and guest.checkbox() is not None)
    was = guest.checkbox()
    mcp.do("click_control", title=CHECKBOX, step="click")
    expect("checkbox changed", lambda: guest.checkbox() not in (None, was))
    mcp.do("click_control", title=CHECKBOX)
    expect("checkbox changed back", lambda: guest.checkbox() == was)
    menu("File", "Quit")
    expect("back in the Finder", lambda: guest.finder() and guest.front_is("Control Panels"))
    menu("File", "Close Window")
    expect("only the Desktop is left", lambda: guest.front_is("Desktop"))

    for folder in (volume, "Applications (Mac OS 9)"):
        choose(folder)
        menu("File", "Open")
        expect(f"{folder} opened", lambda: guest.front_is(folder))
    choose("SimpleText")
    menu("File", "Open")
    expect("SimpleText opened", lambda: not guest.finder() and guest.front_is("untitled"), 40)
    mcp.do("type_text", text=text)
    menu("File", "Save As…")
    expect("Save dialog opened", lambda: guest.button("Save"))
    if guest.button("Desktop"):             # dimmed when the dialog is already there
        mcp.do("click_control", title="Desktop")
        time.sleep(1)
    mcp.do("type_text", text=name)
    expect("name typed", lambda: any(i.type == "editText" and i.text == name for i in guest.items()))
    mcp.do("click_control", title="Save", step="save")
    expect("document has its new name", lambda: guest.front_is(name))
    menu("File", "Quit")
    expect("SimpleText quit", guest.finder)

    menu("Special", "Shut Down", step="shutdown")
    expect("clean power-down", lambda: session.powerdown_ack_count(guest.log()) > 0, 90)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--system", type=Path, required=True, help="installed 9.2.2 disk; only a clone is booted")
    parser.add_argument("--drop", choices=STEPS, help="skip this action; the run must then FAIL")
    parser.add_argument("--keep", action="store_true", help="keep the private disk")
    args = parser.parse_args(argv)
    work = Path(tempfile.mkdtemp(prefix="mcp-live-")).resolve()
    (work / "ui").mkdir()
    for number in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(number, signal.default_int_handler)
    print(f"work: {work}", flush=True)
    name, text = f"mcp {secrets.token_hex(4)}", f"typed through MCP {secrets.token_hex(8)}"
    disk, mcp = work / "system.dsk", None
    try:
        if not mcp_guest.SERVER.is_file():
            raise Unmeasured(f"{mcp_guest.SERVER} is missing; use the make target, which builds it")
        session.clone_disk(args.system, disk)
        session.apply_su_schedule("off", args.system, disk, {})
        boot = bootvol.classify_boot_volume(str(disk))
        if not boot.is_hfs or boot.system_version != "9.2.2" or not boot.volume_name:
            raise Unmeasured(f"{args.system} is not an installed Mac OS 9.2.2 disk")
        mcp = Mcp(work, args.drop)
        guest = Guest(work)
        journey(mcp, guest, boot.volume_name, name, text)
        mcp.close()
        speed = fast_path.receipts(guest.log(), runner="mcp-live-922")
        print(f"JIT fast path: {speed['jitFastPathState'] or 'not recorded'}")
        try:
            path, _, data, _ = hfs_extract.extract_saved_file(disk, name)
        except RuntimeError as exc:
            raise (Unmeasured if "UNMEASURED" in str(exc) else Failed)(str(exc)) from exc
        if data != text.encode("ascii"):
            raise Failed(f"{path} on the stopped disk does not hold the typed text")
        print("CHECK saved file on the stopped disk holds the typed text: seen")
        verdict, reason = "PASS", "every action had its effect"
    except Failed as exc:
        verdict, reason = "FAIL", str(exc)
        if args.drop and not (mcp and mcp.dropped):
            verdict, reason = "UNMEASURED", f"stopped before the dropped step: {exc}"
    except (Exception, KeyboardInterrupt) as exc:
        verdict, reason = "UNMEASURED", f"{type(exc).__name__}: {exc}"
    finally:
        if mcp is not None and mcp.server.returncode is None:
            mcp.close()
        if not args.keep:
            disk.unlink(missing_ok=True)
    print(f"MCP-LIVE-922: {verdict} {reason}" + (f" [dropped {args.drop}]" if args.drop else ""))
    return {"PASS": 0, "FAIL": 1, "UNMEASURED": 3}[verdict]


if __name__ == "__main__":
    sys.exit(main())
