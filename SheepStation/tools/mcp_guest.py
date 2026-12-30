#!/usr/bin/env python3
"""Drive a throwaway Mac OS 9.2.2 through MCP from the shell, for exploring and reproducing bugs.

    mcp_guest.py start [--system DISK]     boots a private copy and stays until stopped
    mcp_guest.py call held_menu_select menu_title=Apple item_title="Control Panels"
    mcp_guest.py call capture_frame        saves the picture and prints its path
    mcp_guest.py stop

Run ``start`` in the background; it says when the Finder is up. ``call`` without a tool name lists
the tools. Nothing here is a test result: a check worth repeating belongs in an e2e runner.
Build first: make -C SheepShaver mcp-guest
"""
from __future__ import annotations

import argparse
import base64
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SHEEP = REPO / "SheepShaver/tools/sheep"
BINARIES = REPO / "SheepStation/src-tauri/target/debug"
SERVER, BRIDGE = BINARIES / "mcp-headless", BINARIES / "mcp-stdio-bridge"
PROFILE = "newworld-native-product-v0228"
PREFIX = "mcp-guest-"
# The server owns the console and passes its identity to its child, so the shell adds those here.
LAUNCH = """"$SS_SHEEP" boot --profile "$SS_PROFILE" --label "$SS_LABEL" --timeout "$SS_TIMEOUT" \
  --env NS_M18_ATA_IMAGE="$SS_RUN/system.dsk" --env NS_UI_DUMP_DIR="$SS_RUN/ui" \
  --env NS_UI_AUTH=1 --env NS_UI_FOREGROUND_SNAPSHOT=1 --env NS_UI_PROCESS_CENSUS=1 \
  --env NS_UI_PROCESS_CENSUS_GUEST_FULL=1 --env NS_SDL_HIDE_WINDOW=1 --env NS_SHEEPSSL=0 \
  --env NS_NVRAM_NATIVE_WIRE=0 --env NS_CONSOLE_MANAGED=1 \
  --env NS_RPC_DISCOVERY_FILE="$NS_RPC_DISCOVERY_FILE" --env NS_CONSOLE_OWNER_PID="$NS_CONSOLE_OWNER_PID" \
  -- --test-boot -- --fastappletalk false --noclipboard true >"$SS_RUN/launch.log" 2>&1
echo $? >"$SS_RUN/ended\""""


def start_server(work: Path, label: str, timeout: int, *extra: str) -> subprocess.Popen:
    """Start the MCP server, which boots ``work/system.dsk``. Closing its stdin ends both."""
    (work / "ui").mkdir(exist_ok=True)
    env = {**os.environ, "SS_SHEEP": str(SHEEP), "SS_PROFILE": PROFILE, "SS_RUN": str(work),
           "SS_LABEL": label, "SS_TIMEOUT": str(timeout)}
    with open(work / "mcp.err", "w") as errors:
        # Its own session: Ctrl-C must not kill the server before it has stopped the emulator.
        return subprocess.Popen(
            [str(SERVER), "--vm-dir", str(work), "--vm-id", "mac", "--mcp-dir", str(work / "mcp"),
             "--allow-all", "--launch", "/bin/bash", "--launch-arg", "-c", "--launch-arg", LAUNCH,
             *extra],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=errors, text=True, env=env,
            start_new_session=True)


def stop_server(server: subprocess.Popen) -> None:
    try:
        server.stdin.close()
        server.wait(30)
    except (OSError, subprocess.TimeoutExpired):
        # A killed server cannot stop the emulator, which leads its own process group.
        children = subprocess.run(["pgrep", "-P", str(server.pid)], capture_output=True, text=True)
        server.kill()
        server.wait()
        for pid in map(int, children.stdout.split()):
            try:
                os.killpg(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass


def request(work: Path, method: str, params: dict) -> dict:
    message = {"jsonrpc": "2.0", "id": 1, "method": method, "params": params}
    bridge = subprocess.Popen(
        [str(BRIDGE), "--mcp-dir", str(work / "mcp"), "--token-file", str(work / "token")],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    # Closing stdin early would cancel the call, so read the reply first.
    bridge.stdin.write(json.dumps(message) + "\n")
    bridge.stdin.flush()
    line = bridge.stdout.readline()
    bridge.stdin.close()
    bridge.wait(10)
    if not line:
        raise SystemExit("mcp-guest: no reply; the Mac may have been stopped")
    return json.loads(line)


def start(args: argparse.Namespace) -> int:
    for binary in (SERVER, BRIDGE):
        if not binary.is_file():
            raise SystemExit(f"mcp-guest: {binary} is missing; run make -C SheepShaver mcp-guest")
    system = args.system or Path(subprocess.run(
        [str(SHEEP), "resolve", "disk-bench-clean"], check=True, capture_output=True, text=True
    ).stdout.strip())
    sys.path.insert(0, str(REPO / "SheepShaver/e2e"))
    from sse2e import session

    for number in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(number, signal.default_int_handler)
    work, server = Path(tempfile.mkdtemp(prefix=PREFIX)).resolve(), None
    try:
        session.clone_disk(system, work / "system.dsk")
        session.apply_su_schedule("off", system, work / "system.dsk", {})
        server = start_server(work, "mcp-guest", args.minutes * 60, "--socket")
        ready = json.loads(server.stdout.readline())
        with open(os.open(work / "token", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as f:
            f.write(ready["token"])
        # Only this checkout's calls may find the Mac: another agent's guest is not ours to drive.
        (work / "session.json").write_text(json.dumps({"repo": str(REPO), "pid": os.getpid()}))
        print(f"Booting a copy of {system}. It stops after {args.minutes} minutes. Files: {work}", flush=True)
        finder = {"vm_id": "mac", "condition": "menu_ready", "menu_title": "Special",
                  "item_title": "Shut Down"}
        up = False
        while server.poll() is None and not (work / "ended").exists():
            if not up:
                reply = request(work, "tools/call", {"name": "wait_for", "arguments": finder})
                up = reply.get("result", {}).get("structuredContent", {}).get("met") is True
                if up:
                    print("The Finder is up. Try: mcp_guest.py call capture_frame", flush=True)
            time.sleep(1)
        print("The Mac has stopped.", flush=True)
    except KeyboardInterrupt:
        print("Stopping the Mac.", flush=True)
    finally:
        if server is not None:
            stop_server(server)
        shutil.rmtree(work, ignore_errors=True)
    return 0


def alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    return True


def current() -> tuple[Path, dict]:
    found = []
    for path in Path(tempfile.gettempdir()).glob(f"{PREFIX}*/session.json"):
        info = json.loads(path.read_text())
        if info["repo"] == str(REPO) and alive(info["pid"]):
            found.append((path.parent.resolve(), info))
    if len(found) != 1:
        raise SystemExit(f"mcp-guest: {len(found) or 'no'} Mac(s) running from this checkout; expected one")
    return found[0]


def argument(text: str) -> tuple[str, object]:
    key, equals, value = text.partition("=")
    if not equals:
        raise argparse.ArgumentTypeError(f"{text!r} is not name=value")
    try:
        return key, json.loads(value)
    except ValueError:
        return key, value


def call(args: argparse.Namespace) -> int:
    work, _ = current()
    if not args.tool:
        for tool in request(work, "tools/list", {})["result"]["tools"]:
            print(f"{tool['name']}({', '.join(k for k in tool['inputSchema']['properties'] if k != 'vm_id')})")
        return 0
    reply = request(work, "tools/call",
                    {"name": args.tool, "arguments": {"vm_id": "mac", **dict(args.arguments)}})
    if "error" in reply:
        print(json.dumps(reply["error"]), file=sys.stderr)
        return 1
    result = reply["result"]
    for part in result.get("content", []):
        if part["type"] == "image":
            picture = work / f"frame-{time.time_ns()}.png"
            picture.write_bytes(base64.b64decode(part["data"]))
            print(picture)
    print(json.dumps(result.get("structuredContent", result.get("content")), indent=1, ensure_ascii=False))
    return 0


def stop(_: argparse.Namespace) -> int:
    work, info = current()
    os.kill(info["pid"], signal.SIGTERM)
    for _ in range(80):
        if not work.exists():
            return 0
        time.sleep(0.5)
    raise SystemExit("mcp-guest: still stopping after 40 seconds")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True)
    sub = commands.add_parser("start", help="boot a private copy and stay until stopped")
    sub.add_argument("--system", type=Path, help="installed 9.2.2 disk to copy (default: disk-bench-clean)")
    sub.add_argument("--minutes", type=int, default=30, help="stop on its own after this long (default: 30)")
    sub.set_defaults(run=start)
    sub = commands.add_parser("call", help="call one MCP tool, or list them")
    sub.add_argument("tool", nargs="?")
    sub.add_argument("arguments", nargs="*", type=argument, metavar="name=value")
    sub.set_defaults(run=call)
    commands.add_parser("stop", help="stop the Mac and delete its copy").set_defaults(run=stop)
    args = parser.parse_args(argv)
    return args.run(args)


if __name__ == "__main__":
    sys.exit(main())
