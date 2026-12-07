#!/usr/bin/env python3
"""#1012: SheepStation's OWN Rust RPC client, driven against a live guest.

WHY THIS EXISTS AS ITS OWN GATE
-------------------------------
Every other writable-volume phase talks to the emulator through `sse2e/volumes.py`.
Those phases measure the emulator's CONTRACT; they say nothing about the client the
packaged app actually uses. That is precisely the structure by which #1003 shipped a
feature that was dead in the built `.app` behind 689 green tests: its gates invoked
`sheep` from the worktree, never the artifact a user runs.

A framing mistake in `SheepStation/src-tauri/src/rpc_client.rs` -- a byte length that
counts a NUL, a type tag in the wrong order -- does not fail one call cleanly. It
DESYNCHRONISES the connection, and SheepStation's supervisor keeps that one socket for
the life of the VM, shared with the Console's live-stats channel. So this walks four
verbs in sequence through the real client and checks the LAST one still makes sense:
attach (string + int32), list (no argument), window open and close (plain string),
detach (plain string).

WHY IT CANNOT SHARE THE OTHER GATE'S BOOT
-----------------------------------------
The emulator accepts exactly ONE client for the life of the process:
`ns_rpc_client_connected` (main_unix.cpp) is set on the first accept and never cleared,
so `ns_rpc_try_accept()` returns early forever afterwards. A second connection completes
at the socket layer, sits unaccepted in the listen backlog, and every read on it returns
EAGAIN after its full timeout.

Measured the hard way: this probe was first written as a phase inside
`run_writable_volumes.py` and failed there twice with `Resource temporarily unavailable`
-- which looks exactly like a framing fault and is nothing of the kind. Hence a boot
where the Rust client is the ONLY client. (It is also why SheepStation's supervisor lends
its one client between callers rather than opening a second -- `RunningVm::rpc_borrowed`.)

The driver is armed from the launch environment and its volume mounts without any RPC at
all, so readiness is read from the BOOT LOG. Nothing here connects before the client
under test does.
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

import machfs

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import disk, fast_path, hle_disk, rpc

import run_newworld
# stop_run asks the guest to shut down cleanly before falling back to a signal, and
# lives with the #1010 gate; reused rather than reimplemented so both lanes retire a
# boot the same way.
from run_hle_disk import stop_run

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SHEEP = HERE.parent / "tools" / "sheep"
PROFILE = "heavy-finder"
PREFS_TEMPLATE = REPO / "SheepShaver/tools/prefs-templates/newworld-hle-disk.prefs"
SILICON_SHEEP_BINARY = REPO / "SheepStation/src-tauri/target/release/silicon-sheep"
# Stable parent for per-run artifact dirs; each run gets a UNIQUE dir under it so
# concurrent boot slots never share a path. The root is only created and swept by
# the age reaper, never rmtree'd wholesale. See sse2e/disk.py + run_isolation tests.
ARTIFACT_ROOT = Path("/tmp/e2e-volume-rust-client")
ARTIFACT_MAX_AGE_HOURS = 6.0
VOLUME_NAME = "NS1012RS"

# Every verb the client under test frames differently. Order matters: a desynchronised
# connection shows up as a LATER verb failing, not the one that framed badly.
REQUIRED_STEPS = ("attach", "window-open", "window-close", "detach")


class GateFailure(RuntimeError):
    """A measured product failure."""


class Inconclusive(RuntimeError):
    """The gate could not measure. NOT a product verdict."""


def log(message: str) -> None:
    print(message, flush=True)


def build_fixture(path: Path, name: str, size_mb: int = 16) -> None:
    volume = machfs.Volume()
    volume.name = name
    readme = machfs.File()
    readme.data = b"NewSheep #1012 Rust-client fixture\r"
    readme.type = b"TEXT"
    readme.creator = b"ttxt"
    volume["README.txt"] = readme
    path.write_bytes(volume.write(size_mb * 1024 * 1024, align=512,
                                  desktopdb=False, bootable=False))


def drive_rust_client(app_binary: Path, artifact_dir: Path, socket_path: str,
                      fixture: Path, result: dict) -> None:
    """Four verbs through SheepStation's own client, in order."""
    # `connect_from_vm` reads exactly one file. The acceptance CLI refuses the user's
    # real VM library, so this is an isolated one holding only that discovery file.
    library = artifact_dir / "acceptance-library"
    vm_dir = library / "rust.sheepvm"
    vm_dir.mkdir(parents=True, exist_ok=True)
    (vm_dir / "rpc_socket").write_text(str(socket_path) + "\n")

    log("== driving SheepStation's own Rust RPC client ==")
    completed = subprocess.run(
        [str(app_binary), "--acceptance", "volume-probe",
         "--library", str(library), "--id", "rust.sheepvm", "--path", str(fixture)],
        capture_output=True, text=True, check=False)
    events = []
    for line in completed.stdout.splitlines():
        line = line.strip()
        if line.startswith("{"):
            try:
                events.append(json.loads(line))
            except ValueError:
                pass
    for event in events:
        log(f"  {event}")
    result["events"] = events
    if completed.returncode != 0:
        raise GateFailure(
            f"SheepStation's own RPC client failed against a live guest "
            f"(exit {completed.returncode}): "
            f"{(completed.stderr or completed.stdout).strip()[:600]}")

    steps = {e.get("step"): e for e in events if e.get("event") == "volumeStep"}
    listing = next((e for e in events if e.get("event") == "volumeList"), None)
    for required in REQUIRED_STEPS:
        if required not in steps:
            raise GateFailure(
                f"the Rust client never completed '{required}': {events}. A step missing "
                "after an earlier one succeeded is what a desynchronised frame looks like")
        # A busy refusal is an ORDINARY answer, not a framing fault: the Finder writes to
        # these volumes whenever it likes. Report it, do not fail on it.
        if not steps[required].get("ok") and not steps[required].get("busy"):
            raise GateFailure(f"the Rust client's '{required}' failed: {steps[required]}")
    if listing is None:
        raise GateFailure(f"the Rust client never parsed a volume listing: {events}")
    if not listing.get("driverOpen"):
        raise GateFailure(f"the Rust client read driver_open=false: {listing}")
    if not listing.get("found"):
        raise GateFailure(
            f"the Rust client's listing does not contain the volume it just attached: "
            f"{listing}. A listing that parses but is missing its own path is what a "
            "half-read reply looks like")

    result["steps"] = steps
    result["listing"] = listing
    log(f"\nPASS: attach -> list -> window open/close -> detach, all through "
        f"SheepStation's own client (refnum={listing.get('refnum')}, "
        f"mountState={listing.get('mountState')!r})")


def run_gate(args, artifact_dir: Path, result: dict) -> None:
    if not args.binary.exists():
        raise Inconclusive(f"no emulator binary at {args.binary}; run `make build-ss`")
    if not args.app_binary.is_file():
        raise Inconclusive(
            f"no packaged SheepStation binary at {args.app_binary}; build it with "
            "`cargo build --release` in SheepStation/src-tauri. This gate is about THAT "
            "binary, so there is nothing to measure without it")

    fixture = artifact_dir / "ns1012-rust.img"
    build_fixture(fixture, VOLUME_NAME)
    extfs_root = artifact_dir / "shared"
    extfs_root.mkdir()
    prefs = artifact_dir / "rust-client.prefs"
    prefs.write_text(PREFS_TEMPLATE.read_text().replace("{extfs_root}", str(extfs_root)))

    # `--` first: sheep's own parser would otherwise swallow the prefs path as a bare
    # positional and hand ss-slot-boot a dangling `--prefs`.
    cmd = [str(SHEEP), "boot", "--profile", PROFILE, "--timeout", str(args.timeout),
           "--env", "NS_M18_DISK_CLASSIC_IMAGE=" + str(fixture),
           "--env", f"NS_M18_DISK_CLASSIC_DELAY={args.settle}",
           "--", "--prefs", str(prefs), "--label", "i1012-rust-client"]
    cmd = mark_test_boot(cmd)
    env = {**os.environ, "NS_SLOT_BINARY": str(args.binary)}
    log("== booting (the Rust client will be the ONLY RPC client) ==")
    log(" ".join(cmd))
    proc = subprocess.Popen(cmd, cwd=REPO, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, bufsize=1, env=env)
    reader = run_newworld.OutputReader(proc)
    try:
        boot_log = run_newworld.wait_for_launch(reader, proc, timeout=60.0)
        if boot_log is None:
            raise Inconclusive("the slot wrapper never published a boot log")
        run_dir = boot_log.parent
        result["run_dir"] = str(run_dir)
        log(f"[boot] run dir {run_dir}")

        # Readiness from the LOG, never over RPC: connecting here would consume the
        # emulator's single accept and leave nothing for the client under test.
        # The wrapper announces the log's path before creating it, so `exists()` is
        # checked every pass rather than assumed after the announcement.
        deadline = time.time() + args.timeout
        mounted_drive = None
        while time.time() < deadline and proc.poll() is None:
            text = boot_log.read_text(errors="replace") if boot_log.exists() else ""
            if "EXC-NK] FATAL" in text:
                raise Inconclusive("this boot hit an EXC-NK FATAL; nothing in it is readable")
            report = hle_disk.parse(text)
            if report.mounted_drive:
                mounted_drive = report.mounted_drive
                break
            time.sleep(2.0)
        if mounted_drive is None:
            raise Inconclusive(
                "the install-time volume never mounted, so the guest was never ready for "
                "the client under test")
        result["mounted_drive"] = mounted_drive
        log(f"[boot] install-time volume mounted on drive {mounted_drive}")

        found = rpc.socket_path_from_log(boot_log.read_text(errors="replace")
                                         if boot_log.exists() else "")
        if found is None:
            raise Inconclusive("this run's boot log never announced an RPC endpoint")
        log(f"[boot] RPC endpoint {found}")

        drive_rust_client(args.app_binary, artifact_dir, str(found), fixture, result)
        result["verdict"] = "PASS"
    finally:
        # `stop_run` asks the guest to shut down cleanly first. That matters beyond
        # tidiness: a SIGTERM'd guest leaves its disk dirty and poisons the NEXT boot
        # with a Disk First Aid pass.
        run_dir_for_stop = result.get("run_dir")
        ended = stop_run(
            proc, Path(run_dir_for_stop) if run_dir_for_stop else None, clean=True)
        result["ended"] = ended
        if run_dir_for_stop:
            boot_log_file = Path(run_dir_for_stop) / "boot.log"
            if boot_log_file.is_file():
                result["bootLogReceipts"] = fast_path.receipts(
                    boot_log_file.read_text(errors="replace"),
                    runner="volume-rust-client")
        log(f"[boot] ended {ended}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    # Default: a UNIQUE per-run dir under --artifact-root, so two runs in two boot
    # slots never share a path (the old fixed dir was rm -rf'd at startup, forcing
    # gates to hand-serialize). Pass --artifact-dir to pin an EXACT dir (legacy:
    # wiped, no auto-clean) for a single stable location.
    parser.add_argument("--artifact-root", type=Path, default=ARTIFACT_ROOT,
                        help=f"stable parent for per-run artifact dirs (default "
                             f"{ARTIFACT_ROOT}); the age reaper sweeps orphans here")
    parser.add_argument("--artifact-dir", type=Path, default=None,
                        help="pin an EXACT artifact dir (legacy: wiped at start, no "
                             "auto-clean). Default: a unique per-run dir under "
                             "--artifact-root so gates run in parallel across slots")
    parser.add_argument("--binary", type=Path,
                        default=REPO / "SheepShaver/src/Unix/SheepShaver")
    parser.add_argument("--app-binary", type=Path, default=SILICON_SHEEP_BINARY)
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--settle", type=int, default=10)
    args = parser.parse_args()

    pinned_dir = args.artifact_dir is not None
    if pinned_dir:
        artifact_root = None
        artifact_dir = disk.reset_pinned_dir(args.artifact_dir)
    else:
        artifact_root = args.artifact_root.resolve()
        reaped = disk.prune_orphan_artifact_dirs(artifact_root, ARTIFACT_MAX_AGE_HOURS)
        if reaped:
            log(f"reaped {reaped} orphaned run dir(s) older than "
                f"{ARTIFACT_MAX_AGE_HOURS:g}h under {artifact_root}")
        artifact_dir = disk.allocate_artifact_dir(artifact_root, "rust")
    log(f"artifact dir: {artifact_dir}")
    result: dict[str, object] = {"verdict": "INCONCLUSIVE"}
    code = 4
    try:
        run_gate(args, artifact_dir, result)
        code = 0
    except GateFailure as exc:
        result["verdict"] = "FAIL"
        result["reason"] = str(exc)
        log(f"\nFAIL: {exc}")
        code = 1
    except Inconclusive as exc:
        result["verdict"] = "INCONCLUSIVE"
        result["reason"] = str(exc)
        log(f"\nINCONCLUSIVE: {exc}")
        code = 4
    finally:
        (artifact_dir / "result.json").write_text(
            json.dumps(result, indent=2, sort_keys=True, default=str) + "\n")
        log(f"artifacts: {artifact_dir}")
        # Reclaim the per-run dir on success; keep it on any non-PASS verdict or when
        # NS_E2E_KEEP_ARTIFACTS is set, so a failure's logs survive. A pinned
        # --artifact-dir is never auto-cleaned.
        if artifact_root is not None:
            keep = disk.keep_artifacts_requested() or result["verdict"] != "PASS"
            if keep:
                log(f"keeping artifacts (verdict={result['verdict']}, "
                    f"NS_E2E_KEEP_ARTIFACTS={os.environ.get('NS_E2E_KEEP_ARTIFACTS', '')!r})")
            elif disk.cleanup_artifact_dir(artifact_dir, artifact_root):
                log(f"cleaned up per-run artifact dir {artifact_dir}")
    return code


if __name__ == "__main__":
    sys.exit(main())
