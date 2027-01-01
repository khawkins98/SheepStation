#!/usr/bin/env python3
"""Drive a throwaway Mac OS 9.2.2 through MCP from the shell, for exploring and reproducing bugs.

    mcp_guest.py start [--system DISK] [--with-agent] [--share FOLDER | --share-ro FOLDER] [--forward PORT]
                                           boots a private copy and stays until stopped
    mcp_guest.py call held_menu_select menu_title=Apple item_title="Control Panels"
    mcp_guest.py call agent_run_script script=@probe.applescript
    mcp_guest.py call capture_frame        saves the picture and prints its path
    mcp_guest.py stop

Run ``start`` in the background; it says when the Finder (and, with ``--with-agent``, SheepStation
Agent) is up. ``call`` without a tool name lists the tools and their arguments. Use ``name=@path``
to pass a file's raw UTF-8 text (or ``@@text`` for a literal leading ``@``). Nothing here is a test
result: a check worth repeating belongs in an e2e runner.
Build first: make -C SheepShaver mcp-guest
"""
from __future__ import annotations

import argparse
import base64
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SHEEP = REPO / "SheepShaver/tools/sheep"
BINARIES = REPO / "SheepStation/src-tauri/target/debug"
SERVER, BRIDGE = BINARIES / "mcp-headless", BINARIES / "mcp-stdio-bridge"
GUEST_TOOLS_IMG = REPO / "SheepShaver/build/sheepstation-disc/sheepstation-disc.img"
CORE_SRC = REPO / "SheepStation/core/src"
CORE_MANIFEST = REPO / "SheepStation/core/Cargo.toml"
PROFILE = "newworld-native-product-v0228"
PREFIX = "mcp-guest-"
GUEST_ADDRESS = "10.0.2.15"  # what the emulator's own DHCP server gives the only guest
KC_COMMAND = 0x37
KC_RETURN = 0x24
KC_O = 0x1F
# The server owns the console and passes its identity to its child, so the shell adds those here.
# "$@" is what --nvram-bundle adds.
LAUNCH = """if [ -n "$SS_OPTICAL" ]; then
  SS_DISK_ARGS=(--system "$SS_RUN/system.dsk" --optical "$SS_OPTICAL")
else
  SS_DISK_ARGS=(--env NS_M18_ATA_IMAGE="$SS_RUN/system.dsk")
fi
"$SS_SHEEP" boot --profile "$SS_PROFILE" --label "$SS_LABEL" --timeout "$SS_TIMEOUT" \
  "${SS_DISK_ARGS[@]}" \
  --env NS_UI_DUMP_DIR="$SS_RUN/ui" \
  --env NS_UI_AUTH=1 --env NS_UI_FOREGROUND_SNAPSHOT=1 --env NS_UI_PROCESS_CENSUS=1 \
  --env NS_UI_PROCESS_CENSUS_GUEST_FULL=1 --env NS_SDL_HIDE_WINDOW=1 --env NS_SHEEPSSL=0 \
  ${NS_GUEST_AGENT_ARM:+--env} ${NS_GUEST_AGENT_ARM:+NS_GUEST_AGENT_ARM="$NS_GUEST_AGENT_ARM"} \
  ${NS_GUEST_AGENT_NONCE:+--env} ${NS_GUEST_AGENT_NONCE:+NS_GUEST_AGENT_NONCE="$NS_GUEST_AGENT_NONCE"} \
  --env NS_NVRAM_NATIVE_WIRE="$SS_NVRAM" --env NS_CONSOLE_MANAGED=1 \
  --env NS_RPC_DISCOVERY_FILE="$NS_RPC_DISCOVERY_FILE" --env NS_CONSOLE_OWNER_PID="$NS_CONSOLE_OWNER_PID" \
  -- --test-boot -- --fastappletalk false --noclipboard true \
  ${SS_SHARE:+--extfs} ${SS_SHARE:+"$SS_SHARE"} \
  ${SS_SHARE_RO:+--extfs_root} ${SS_SHARE_RO:+"ro:$SS_SHARE_RO"} \
  ${SS_FORWARD:+--redir} ${SS_FORWARD:+"$SS_FORWARD"} "$@" >"$SS_RUN/launch.log" 2>&1
echo $? >"$SS_RUN/ended\""""


def start_server(work: Path, label: str, timeout: int, *extra: str, nvram: bool = False,
                 share: Path | None = None, forward: int | None = None,
                 optical: Path | None = None, arm_agent: bool = False,
                 share_ro: Path | None = None) -> subprocess.Popen:
    """Start the MCP server, which boots ``work/system.dsk``. Closing its stdin ends both."""
    (work / "ui").mkdir(exist_ok=True)
    if nvram:
        (work / "nvram").mkdir(mode=0o700)
        extra = ("--nvram-bundle", str(work / "nvram"), *extra)
    if arm_agent:
        extra = ("--arm-agent", *extra)
    env = {**os.environ, "SS_SHEEP": str(SHEEP), "SS_PROFILE": PROFILE, "SS_RUN": str(work),
           "SS_LABEL": label, "SS_TIMEOUT": str(timeout), "SS_NVRAM": str(int(nvram)),
           "SS_SHARE": str(share or ""),
           "SS_SHARE_RO": str(share_ro or ""),
           "SS_OPTICAL": str(optical or ""),
           # The emulator listens on 127.0.0.1 only.
           "SS_FORWARD": f"tcp:{forward}:{GUEST_ADDRESS}:{forward}" if forward else ""}
    with open(work / "mcp.err", "w") as errors:
        # Its own session: Ctrl-C must not kill the server before it has stopped the emulator.
        return subprocess.Popen(
            [str(SERVER), "--vm-dir", str(work), "--vm-id", "mac", "--mcp-dir", str(work / "mcp"),
             "--allow-all", "--launch", "/bin/bash", "--launch-arg", "-c", "--launch-arg", LAUNCH,
             "--launch-arg", "mcp-guest", *extra],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=errors, text=True, env=env,
            start_new_session=True)


def warn_if_stale(binaries: tuple[Path, ...] = (SERVER, BRIDGE),
                  src_dir: Path = CORE_SRC, manifest: Path = CORE_MANIFEST) -> bool:
    """Warn if mcp-headless or mcp-stdio-bridge is older than core sources. Returns True if stale."""
    try:
        oldest_bin = min(p.stat().st_mtime for p in binaries)
    except OSError:
        return False
    newest_src = 0.0
    if manifest.is_file():
        newest_src = max(newest_src, manifest.stat().st_mtime)
    if src_dir.is_dir():
        for path in src_dir.rglob("*"):
            if path.is_file():
                try:
                    newest_src = max(newest_src, path.stat().st_mtime)
                except OSError:
                    pass
    if newest_src > oldest_bin:
        print(
            "mcp-guest: warning: mcp-headless/mcp-stdio-bridge are older than "
            "SheepStation/core/src; run make -C SheepShaver mcp-guest",
            file=sys.stderr,
            flush=True,
        )
        return True
    return False


def _guest_call(work: Path, name: str, args: dict | None = None) -> dict:
    return request(work, "tools/call", {"name": name, "arguments": {"vm_id": "mac", **(args or {})}})


def _guest_sc(reply: dict) -> dict:
    return reply.get("result", {}).get("structuredContent", {})


def _agent_ready(work: Path) -> bool:
    ga = _guest_sc(_guest_call(work, "get_vm_status", {"include": ["guest_agent"]})).get("guest_agent") or {}
    return ga.get("state") == "current" or "run_script" in (ga.get("verbs") or ())


def _tap_key(work: Path, mac_keycode: int, delay: float = 0.4) -> None:
    _guest_call(work, "input_key", {"mac_keycode": mac_keycode, "down": True})
    time.sleep(0.08)
    _guest_call(work, "input_key", {"mac_keycode": mac_keycode, "down": False})
    time.sleep(delay)


def _cmd_key(work: Path, mac_keycode: int, delay: float = 1.5) -> None:
    _guest_call(work, "input_key", {"mac_keycode": KC_COMMAND, "down": True})
    time.sleep(0.08)
    _guest_call(work, "input_key", {"mac_keycode": mac_keycode, "down": True})
    time.sleep(0.08)
    _guest_call(work, "input_key", {"mac_keycode": mac_keycode, "down": False})
    time.sleep(0.08)
    _guest_call(work, "input_key", {"mac_keycode": KC_COMMAND, "down": False})
    time.sleep(delay)


def _open_selected(work: Path, label: str, delay: float = 2.0) -> dict:
    _guest_call(work, "type_text", {"text": label})
    time.sleep(0.6)
    _guest_call(work, "held_menu_select", {"menu_title": "File", "item_title": "Open"})
    time.sleep(delay)
    return _guest_sc(_guest_call(work, "ui_snapshot", {"mode": "foreground"})).get("snapshot", {})


def start_guest_agent(work: Path, timeout_s: int = 60) -> bool:
    """Start SheepStation Agent from the mounted Guest Tools disc if not already running."""
    if _agent_ready(work):
        return True
    time.sleep(2.0)
    # Focus Desktop so type-selection targets the mounted Guest Tools disc icon.
    _guest_call(work, "converged_click", {"x": 300, "y": 300})
    time.sleep(0.4)
    snap = _open_selected(work, "SheepStation")
    if not any("SheepStation" in (w.get("title") or "") for w in (snap.get("windows") or ())):
        _cmd_key(work, KC_O, 2.0)
    _open_selected(work, "SheepStation A")
    _open_selected(work, "Setup A", delay=2.5)
    for _ in range(25):
        snap = _guest_sc(_guest_call(work, "ui_snapshot", {"mode": "foreground"})).get("snapshot") or {}
        if (snap.get("frontApp") or "").startswith("Setup Agent"):
            _tap_key(work, KC_RETURN, 2.0)
            snap2 = _guest_sc(_guest_call(work, "ui_snapshot", {"mode": "foreground"})).get("snapshot") or {}
            if (snap2.get("frontApp") or "").startswith("Setup Agent"):
                _tap_key(work, KC_RETURN, 1.5)
            break
        time.sleep(0.5)
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if _agent_ready(work):
            return True
        time.sleep(1.0)
    return False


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
    finally:
        if server.stdout is not None:
            try:
                server.stdout.close()
            except OSError:
                pass


def request(work: Path, method: str, params: dict) -> dict:
    message = {"jsonrpc": "2.0", "id": 1, "method": method, "params": params}
    with subprocess.Popen(
        [str(BRIDGE), "--mcp-dir", str(work / "mcp"), "--token-file", str(work / "token")],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
    ) as bridge:
        # Closing stdin early would cancel the call, so read the reply first.
        bridge.stdin.write(json.dumps(message) + "\n")
        bridge.stdin.flush()
        line = bridge.stdout.readline()
        bridge.stdin.close()
        bridge.wait(10)
    if not line:
        raise SystemExit("mcp-guest: no reply; the Mac may have been stopped")
    return json.loads(line)


def folder(text: str) -> Path:
    path = Path(text).resolve()
    if not path.is_dir():  # the emulator would only leave it out
        raise argparse.ArgumentTypeError(f"{text!r} is not a folder")
    return path


def free_port(text: str) -> int:
    """The emulator only logs a port that it cannot use, so look first."""
    if not text.isdecimal() or not 1 <= int(text) <= 65535:
        raise argparse.ArgumentTypeError(f"{text!r} is not a port number")
    with socket.socket() as probe:
        probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            probe.bind(("127.0.0.1", int(text)))
        except OSError as exc:
            raise argparse.ArgumentTypeError(f"cannot use port {text}: {exc.strerror}") from exc
    return int(text)


def print_log_ends(work: Path) -> None:
    """The files are about to go, and with them the only reason why the Finder never came up."""
    for name in ("mcp.err", "launch.log"):
        log = work / name
        lines = log.read_text(errors="replace").splitlines() if log.exists() else []
        if lines:
            print(f"--- end of {name}", *lines[-25:], sep="\n", flush=True)


def start(args: argparse.Namespace) -> int:
    for binary in (SERVER, BRIDGE):
        if not binary.is_file():
            raise SystemExit(f"mcp-guest: {binary} is missing; run make -C SheepShaver mcp-guest")
    warn_if_stale()
    if args.with_agent and args.share:
        raise SystemExit(
            "mcp-guest: --with-agent cannot be combined with writable --share "
            "(it blocks agent_run_script); use --share-ro instead"
        )
    optical: Path | None = None
    if args.with_agent:
        if not GUEST_TOOLS_IMG.is_file():
            raise SystemExit(
                f"mcp-guest: {GUEST_TOOLS_IMG} is missing; "
                "run make -C SheepShaver guest-tools-launcher && "
                "python3 SheepShaver/tools/core/make-guest-tools-disc.py --release-bundle"
            )
        optical = GUEST_TOOLS_IMG
    system = args.system or Path(subprocess.run(
        [str(SHEEP), "resolve", "disk-bench-clean"], check=True, capture_output=True, text=True
    ).stdout.strip())
    sys.path.insert(0, str(REPO / "SheepShaver/e2e"))
    from sse2e import session

    for number in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(number, signal.default_int_handler)
    work, server, up = Path(tempfile.mkdtemp(prefix=PREFIX)).resolve(), None, False
    try:
        session.clone_disk(system, work / "system.dsk")
        session.apply_su_schedule("off", system, work / "system.dsk", {})
        server = start_server(work, "mcp-guest", args.minutes * 60, "--socket", nvram=True,
                              share=args.share, share_ro=args.share_ro, forward=args.forward,
                              optical=optical, arm_agent=args.with_agent)
        ready = json.loads(server.stdout.readline() or "null")
        if ready is None:
            raise SystemExit("mcp-guest: the MCP server ended at once")
        with open(os.open(work / "token", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as f:
            f.write(ready["token"])
        # Only this checkout's calls may find the Mac: another agent's guest is not ours to drive.
        (work / "session.json").write_text(json.dumps({"repo": str(REPO), "pid": os.getpid()}))
        print(f"Booting a copy of {system}. It stops after {args.minutes} minutes. Files: {work}", flush=True)
        finder = {"vm_id": "mac", "condition": "menu_ready", "menu_title": "Special",
                  "item_title": "Shut Down"}
        while server.poll() is None and not (work / "ended").exists():
            if not up:
                reply = request(work, "tools/call", {"name": "wait_for", "arguments": finder})
                up = reply.get("result", {}).get("structuredContent", {}).get("met") is True
                if up:
                    print("The Finder is up. Try: mcp_guest.py call capture_frame", flush=True)
                    if args.with_agent:
                        if start_guest_agent(work):
                            print("Guest Agent is ready.", flush=True)
                        else:
                            print("mcp-guest: warning: Guest Agent did not become ready", file=sys.stderr, flush=True)
            time.sleep(1)
        print("The Mac has stopped.", flush=True)
    except KeyboardInterrupt:
        print("Stopping the Mac.", flush=True)
    finally:
        try:
            if server is not None:
                stop_server(server)
                if not up:
                    print_log_ends(work)  # fails if the terminal has gone
        finally:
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
    if value.startswith("@@"):
        return key, value[1:]
    if value.startswith("@") and len(value) > 1:
        try:
            return key, Path(value[1:]).expanduser().read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as exc:
            raise argparse.ArgumentTypeError(f"cannot read {value[1:]!r}: {exc}") from exc
    try:
        return key, json.loads(value)
    except ValueError:
        return key, value


def kind(schema: dict) -> str:
    """A JSON schema in a few characters."""
    if "enum" in schema:
        return "|".join(map(str, schema["enum"]))
    if schema.get("type") == "array":
        return f"[{kind(schema.get('items', {}))}]"
    if "properties" in schema:
        return f"{{{parameters(schema)}}}"
    low, high = schema.get("minimum"), schema.get("maximum")
    span = f" {'' if low is None else low}..{'' if high is None else high}" if (low, high) != (None, None) else ""
    return schema.get("type", "any") + span


def parameters(schema: dict) -> str:
    """Required ones first, the others in brackets."""
    required = schema.get("required", [])
    shown = {name: f"{name}: {kind(s)}" + (f" = {json.dumps(s['default'])}" if "default" in s else "")
             for name, s in schema.get("properties", {}).items() if name != "vm_id"}
    return ", ".join([shown[n] for n in shown if n in required]
                     + [f"[{shown[n]}]" for n in shown if n not in required])


def call(args: argparse.Namespace) -> int:
    work, _ = current()
    if not args.tool:
        for tool in request(work, "tools/list", {})["result"]["tools"]:
            print(f"{tool['name']}({parameters(tool['inputSchema'])})")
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
    sub.add_argument("--with-agent", action="store_true",
                     help="arm and launch SheepStation Agent from the built SheepStation disc")
    shares = sub.add_mutually_exclusive_group()
    shares.add_argument("--share", type=folder, metavar="FOLDER",
                        help="show this folder of your Mac in the guest, which can also change and delete its files")
    shares.add_argument("--share-ro", type=folder, metavar="FOLDER",
                        help="show this folder of your Mac read-only in the guest (allows agent_run_script)")
    sub.add_argument("--forward", type=free_port, metavar="PORT",
                     help="pass 127.0.0.1:PORT of your Mac on to the same TCP port in the guest")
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
