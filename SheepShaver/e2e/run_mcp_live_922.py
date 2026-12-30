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
import os
import re
import secrets
import select
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from sse2e import bootvol, fast_path, hfs_extract, process_census, session, uidump

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
SERVER = REPO / "SheepStation/src-tauri/target/debug/mcp-headless"
PROFILE = "newworld-native-product-v0228"
STEPS = ("menu", "submenu", "popup", "click", "save", "shutdown")
# Refusals caused by the host or a lost guest, not by what was asked.
HOST_REASONS = {"paused-by-user": "someone used the mouse or keyboard in the guest window",
                "stale-session": "MCP lost its session with the guest",
                "control-busy": "something else is controlling the guest",
                "input-observer-unavailable": "MCP could not watch for user input"}
CHECKBOX = "Show Launcher at system startup"
# The server owns the console and passes its identity to its child, so the shell adds those here.
LAUNCH = """exec "$SS_SHEEP" boot --profile "$SS_PROFILE" --label mcp-live --timeout 600 \
  --env NS_M18_ATA_IMAGE="$SS_RUN/system.dsk" --env NS_UI_DUMP_DIR="$SS_RUN/ui" \
  --env NS_UI_AUTH=1 --env NS_UI_FOREGROUND_SNAPSHOT=1 --env NS_UI_PROCESS_CENSUS=1 \
  --env NS_UI_PROCESS_CENSUS_GUEST_FULL=1 --env NS_SDL_HIDE_WINDOW=1 --env NS_SHEEPSSL=0 \
  --env NS_NVRAM_NATIVE_WIRE=0 --env NS_CONSOLE_MANAGED=1 \
  --env NS_RPC_DISCOVERY_FILE="$NS_RPC_DISCOVERY_FILE" --env NS_CONSOLE_OWNER_PID="$NS_CONSOLE_OWNER_PID" \
  -- --test-boot -- --fastappletalk false --noclipboard true >"$SS_RUN/launch.log" 2>&1"""


class Failed(Exception):
    """The guest did not do what MCP was asked, or MCP refused."""


class Unmeasured(Exception):
    """The harness or the host got in the way."""


class Mcp:
    def __init__(self, work: Path, drop: str | None):
        self.drop, self.serial, self.dropped = drop, 0, False
        env = {**os.environ, "SS_SHEEP": str(HERE.parent / "tools/sheep"), "SS_PROFILE": PROFILE,
               "SS_RUN": str(work)}
        self.stderr = open(work / "mcp.err", "w")
        # Its own session: Ctrl-C must not kill the server before it has stopped the emulator.
        self.server = subprocess.Popen(
            [str(SERVER), "--vm-dir", str(work), "--vm-id", "mac", "--mcp-dir", str(work / "mcp"),
             "--allow-all", "--launch", "/bin/bash", "--launch-arg", "-c", "--launch-arg", LAUNCH],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.stderr, text=True, env=env,
            start_new_session=True)

    def do(self, tool: str, *, step: str | None = None, **arguments) -> None:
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
            if reason in HOST_REASONS:
                raise Unmeasured(f"{tool}: {HOST_REASONS[reason]}")
            raise Failed(f"{tool} {arguments} refused: {reason}: {reply['error']['message']}")
        print(f"  mcp {tool} {arguments}", flush=True)

    def close(self) -> None:
        try:
            self.server.stdin.close()
            self.server.wait(30)
        except (OSError, subprocess.TimeoutExpired):
            # A killed server cannot stop the emulator, which leads its own process group.
            children = subprocess.run(["pgrep", "-P", str(self.server.pid)], capture_output=True, text=True)
            self.server.kill()
            self.server.wait()
            for pid in map(int, children.stdout.split()):
                try:
                    os.killpg(pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
        self.stderr.close()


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
        if not SERVER.is_file():
            raise Unmeasured(f"{SERVER} is missing; use the make target, which builds it")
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
