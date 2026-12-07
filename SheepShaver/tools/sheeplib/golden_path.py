"""Readiness selection for the proprietary SheepStation golden journey."""
from __future__ import annotations

import argparse
import os
import plistlib
import subprocess
from pathlib import Path
import re
import shlex

from . import preflight

PREREQUISITES = frozenset({
    "configured", "binary", "frontend-toolchain", "gui-session", "media-rom", "iso-922",
    "golden-storage",
})


def _native_capacity_bytes(source: Path) -> tuple[int, int]:
    """Read the wizard's exact constants; refuse an unrecognized expression.

    Duplicating the 4 GiB number here previously let the webview spec disagree with
    the backend (#1763). The wizard owns both values. A changed expression needs a
    deliberate parser update rather than a silently stale readiness result.
    """
    text = source.read_text(encoding="utf-8")
    values = []
    for name in ("NATIVE_SYSTEM_DISK_BYTES", "NATIVE_SYSTEM_DISK_HEADROOM_BYTES"):
        matches = re.findall(rf"\bconst {name}: u64 = ([0-9 *]+);", text)
        if len(matches) != 1:
            raise ValueError(f"cannot read wizard capacity constant {name} from {source}")
        factors = [int(part.strip()) for part in matches[0].split("*")]
        value = 1
        for factor in factors:
            value *= factor
        values.append(value)
    return values[0], values[1]


def _create_library(golden_args: str, e2e_dir: Path) -> Path | None:
    """Mirror run_golden_path's library selection for a create-containing run."""
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--stage", action="append", default=[])
    parser.add_argument("--work")
    parser.add_argument("--library")
    args, _ = parser.parse_known_args(shlex.split(golden_args or "--all"))
    if args.list or (not args.all and args.stage and "create" not in args.stage):
        return None
    work = Path(args.work) if args.work else Path(f"/tmp/golden-path-{os.getpid()}")
    library = Path(args.library) if args.library else work / "VMs"
    return (e2e_dir / library).resolve()


def check_storage(*, golden_args: str, e2e_dir: Path, vm_source: Path) -> preflight.Check:
    """Measure the filesystem that will hold the wizard's new system.dsk.

    The directory may not exist yet. statvfs on its nearest existing ancestor
    measures the same filesystem unless an uncreated mount/symlink appears later;
    the wizard will recheck at creation. This is an admission check, not a space
    reservation, so another process can still consume the available bytes.
    """
    try:
        library = _create_library(golden_args, e2e_dir)
        if library is None:
            return preflight.Check("golden-storage", preflight.OK,
                                   "no create stage selected; wizard capacity check does not apply",
                                   scope="golden")
        disk, headroom = _native_capacity_bytes(vm_source)
        destination = library
        while not destination.exists():
            if destination == destination.parent:
                raise OSError(f"no existing ancestor for {library}")
            destination = destination.parent
        stats = os.statvfs(destination)
        available = stats.f_bavail * stats.f_frsize
    except (OSError, ValueError, SystemExit) as exc:
        return preflight.Check("golden-storage", preflight.FAIL,
                               f"cannot measure golden destination: {exc}",
                               "check NS_GOLDEN_ARGS --work/--library and the wizard capacity "
                               "constants, then rerun `sheep doctor --require golden`",
                               scope="golden")
    required = disk + headroom
    detail = (f"destination {library} (measured at {destination}); "
              f"required {required} bytes ({disk} system + {headroom} headroom), "
              f"available {available} bytes")
    if available < required:
        return preflight.Check("golden-storage", preflight.FAIL, detail,
                               f"free at least {required - available} more bytes on the "
                               f"filesystem containing {destination}, or choose an NS_GOLDEN_ARGS "
                               "--work/--library destination with enough space; then rerun "
                               "`sheep doctor --require golden`",
                               scope="golden")
    return preflight.Check("golden-storage", preflight.OK, detail, scope="golden")


# Lock-state vocabulary shared by `sheep doctor`, the golden-path driver and the WebView
# spec (through `python3 -m sheeplib.golden_path desktop-lock`). One parser, three readers:
# a TypeScript copy of the ioreg rules could drift and start calling an unpublished flag
# "unlocked", which is exactly the reading #2501 forbids.
DESKTOP_LOCKED = "locked"
DESKTOP_UNLOCKED = "unlocked"
DESKTOP_UNKNOWN = "unknown"


def desktop_lock_state() -> tuple[str, str]:
    """Return (state, detail) for the current user's console lock flag (#2456, #2501).

    IORegistry is a point-in-time advisory, not a focus or visibility witness. Only the
    current console user's explicit boolean counts; missing, ambiguous or mistyped metadata
    is DESKTOP_UNKNOWN and must never be read as unlocked by any caller.
    """
    try:
        proc = subprocess.run(["/usr/sbin/ioreg", "-a", "-l", "-d", "1"],
                              capture_output=True, timeout=5)
        if proc.returncode != 0:
            raise ValueError("IORegistry query failed")
        root = plistlib.loads(proc.stdout)
        sessions = root.get("IOConsoleUsers") if isinstance(root, dict) else None
        if not isinstance(sessions, list):
            raise ValueError("console session metadata unavailable")
        current = [entry for entry in sessions if isinstance(entry, dict) and
                   type(entry.get("kCGSSessionUserIDKey")) is int and
                   entry["kCGSSessionUserIDKey"] == os.getuid() and
                   entry.get("kCGSSessionOnConsoleKey") is True]
        if len(current) != 1:
            raise ValueError("current-user console session is missing or ambiguous")
        locked = current[0].get("CGSSessionScreenIsLocked")
        if type(locked) is not bool:
            raise ValueError("current console lock state is not published")
    except (OSError, subprocess.SubprocessError, ValueError,
            plistlib.InvalidFileException) as exc:
        return DESKTOP_UNKNOWN, f"desktop lock state UNMEASURED: {exc}"
    if locked:
        return DESKTOP_LOCKED, "current-user console is locked"
    return DESKTOP_UNLOCKED, "current-user console lock flag is false (point-in-time only)"


def check_desktop() -> preflight.Check:
    """Refuse a measured locked current-user console before a GUI journey (#2456).

    Aqua alone does not establish a usable desktop: loginwindow can own it while
    the WebView is hidden. Missing/ambiguous lock metadata stays WARN and does not
    block a legitimate run; only the current console user's explicit True does.
    """
    remedy = ("unlock the current macOS desktop, then rerun `sheep doctor --require golden`; "
              "the journey still checks actual Console visibility and its frame clock")
    state, detail = desktop_lock_state()
    if state == DESKTOP_UNKNOWN:
        return preflight.Check("golden-desktop", preflight.WARN, detail,
                               "ensure the desktop is available; actual Console visibility "
                               "is still checked by the journey", scope="golden")
    if state == DESKTOP_LOCKED:
        return preflight.Check("golden-desktop", preflight.FAIL,
                               f"{detail}; GUI journey unavailable", remedy, scope="golden")
    return preflight.Check("golden-desktop", preflight.OK, detail, scope="golden")


def blockers(checks: list[preflight.Check]) -> list[preflight.Check]:
    """Return only unavailable golden-path requirements.

    Other manifest assets are optional variations and must not make the default journey appear
    unavailable. WARN is blocking here when it means the GUI or frontend cannot be established.
    """
    return [check for check in checks
            if ((check.name in PREREQUISITES and
                 check.status in (preflight.FAIL, preflight.WARN)) or
                (check.name == "golden-desktop" and check.status == preflight.FAIL) or
                (check.scope == preflight.SCOPE_BUILD and check.status == preflight.FAIL))]


def verify_installer_identity(results: dict, resolve_asset) -> None:
    """Deep-check the one large asset whose identity defines the default journey.

    `doctor --deep` hashes every declared asset, including unrelated large variations. The
    golden arm depends on this pinned 9.2.2 installer, so verify that one manifest identity
    even in ordinary golden readiness checks; matching size alone cannot establish its OS.
    """
    results["iso-922"] = resolve_asset("iso-922", deep=True)


RECEIPT_RELPATH = Path("docs") / "dev" / "GOLDEN-PATH-LAST-PASS.json"


def receipt_summary(root: Path) -> tuple[str, bool] | None:
    """(one-line summary, artifact-is-local) for the tracked golden-path receipt, or None.

    Why (#2532): `sheep doctor` printed the receipt's full report, whose ARTIFACT line is an
    absolute path under the maintainer host's dumps root (sheeplib/dumps.py). On any other machine
    that line names nothing a reader can open. The artifact field is free text whose first
    token is the path, so "local" means that token exists here. None means there is no readable
    PASS receipt; the caller then runs the full report, which prints its own UNMEASURED line.
    This does not judge the receipt's freshness; tools/golden_path_receipt.py owns that."""
    import json
    try:
        data = json.loads((root / RECEIPT_RELPATH).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    if not isinstance(data, dict) or data.get("status") != "PASS" or not data.get("sha"):
        return None
    artifact = str(data.get("artifact") or "").split()
    local = bool(artifact) and Path(artifact[0]).expanduser().exists()
    summary = (f"GOLDEN PATH LAST PASS: {str(data['sha'])[:12]} "
               f"({data.get('date', 'date unrecorded')}) on the maintainer host; its artifacts "
               "are not on this machine. `tools/gates.sh golden` measures this one.")
    return summary, local


def main(argv: list[str] | None = None) -> int:
    """`python3 -m sheeplib.golden_path desktop-lock` prints one JSON lock verdict.

    The SheepStation WebView spec runs in Node on the host and shells out here when its
    Console stays hidden, so the error it raises names the same measured state the
    doctor and the driver use. Exit status is 0 for any measured-or-unknown answer;
    callers read `state`, never the exit status, so an unknown cannot pass as unlocked.
    """
    import json
    import sys
    parser = argparse.ArgumentParser(prog="python3 -m sheeplib.golden_path")
    parser.add_argument("command", choices=["desktop-lock"])
    parser.parse_args(argv)
    state, detail = desktop_lock_state()
    json.dump({"state": state, "detail": detail, "source": "ioreg IOConsoleUsers"}, sys.stdout)
    sys.stdout.write("\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
