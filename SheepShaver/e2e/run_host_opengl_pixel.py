#!/usr/bin/env python3
"""Check hosted OpenGL pixels on Standard or SheepStation Display using a private system clone.

From SheepShaver, use tools/ns-boot-lock.sh shared -- e2e/.venv/bin/python
e2e/run_host_opengl_pixel.py --system PATH --probe PATH --display sheepstation --guest-vm on

Use --grid for the offscreen texture test or --window-pair for window
rebinding. Without --probe these use the corresponding guest-testbench build.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time

from host_opengl_journal import check_journal
from run_ati_pixel_witness import build_testout_disk, read_testout_journal
from run_ati_video import wait_for_desktop
from run_quake3_demo import (
    HOST_SUMMARY,
    SHEEPSTATION_DISPLAY_ENV,
    SHEEPSTATION_OF_WITNESS,
    STANDARD_DISPLAY_ENV,
    STANDARD_DISPLAY_PROFILE,
    STANDARD_SCANOUT,
    wait_for_desktop_or_aaud,
)
from sse2e import failure_bundle, fast_path, finder, guards, native_nvram, newworld, observe, vm_policy, waits
from sse2e.driver import UiDriver
from sse2e.session import GuestSession, file_sha256

APP = "OpenGLTexturedProbe"
FRONT_APP = "OpenGLFrontProbe"
GRID_APP = "OpenGLGridProbe"
PAIR_APP = "OpenGLPairProbe"
TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
DEFAULT_PROBE = Path(__file__).resolve().parents[1] / "build" / "guest-testbench" / f"{APP}.bin"


def _load_exact_lease_identity():
    script = TOOLS_DIR / "guest-file-mapping-probe" / "run_acceptance.py"
    spec = importlib.util.spec_from_file_location("_gfm_acceptance_gl_pixel", script)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load exact_lease_identity from {script}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod.exact_lease_identity


EXACT_LEASE_IDENTITY = _load_exact_lease_identity()


def _verify_live_exact_lease(run_dir: Path, start_floor: int) -> dict:
    emu_pid, start_token = EXACT_LEASE_IDENTITY(run_dir)
    start_ts = int(start_token.split(":", 1)[0])
    if start_ts < start_floor:
        raise RuntimeError(f"FATAL-HARNESS: stale lease start={start_ts} < floor={start_floor}")
    os.kill(emu_pid, 0)
    return {"emu_pid": emu_pid, "start_token": start_token, "rundir": str(run_dir)}


def _terminate_bound_lease_if_unclean(
    guest: object,
    exact_lease: dict | None,
    outcome: dict | None,
    start_floor: int,
) -> None:
    """Terminate only our own bound-lease wrapper/emulator pair on timeout or exception."""
    if outcome is not None and outcome.get("powerdown"):
        return
    lease_obj = getattr(guest, "lease_identity", None)
    run_dir_text = (
        exact_lease.get("rundir")
        if exact_lease and exact_lease.get("rundir")
        else getattr(lease_obj, "rundir_text", None)
        or (str(lease_obj.run_dir) if getattr(lease_obj, "run_dir", None) else None)
    )
    if not run_dir_text:
        return
    lease_file = Path(run_dir_text).parents[1] / "lease"
    if not lease_file.is_file():
        return
    lkv = newworld.key_value_file(lease_file)
    if lkv.get("rundir") != run_dir_text:
        return
    start_raw = lkv.get("start", "")
    if not start_raw.isdigit() or int(start_raw) < start_floor:
        return
    for key in ("emu_pid", "wrapper_pid"):
        raw_pid = lkv.get(key, "")
        if raw_pid.isdigit() and int(raw_pid) > 1:
            try:
                os.kill(int(raw_pid), signal.SIGTERM)
            except OSError:
                pass
    time.sleep(0.8)
    subprocess.run([str(TOOLS_DIR / "ss-reap.sh")], capture_output=True)


def _binary_build_id(binary_path: Path, launch_path: Path) -> str:
    if launch_path.is_file():
        kv = newworld.key_value_file(launch_path)
        bid = kv.get("binary_build_id", "")
        if bid.startswith("macho-loaded-v1:"):
            return bid
    proc = subprocess.run(
        [str(TOOLS_DIR / "core" / "build-identity"), str(binary_path)],
        capture_output=True, text=True, check=True,
    )
    return proc.stdout.strip().split()[0]


def _probe_name(front_buffer: bool, grid: bool, window_pair: bool) -> str:
    if sum((front_buffer, grid, window_pair)) > 1:
        raise ValueError("choose a single Hosted OpenGL probe")
    if window_pair:
        return PAIR_APP
    if grid:
        return GRID_APP
    return FRONT_APP if front_buffer else APP


# gl_context.h F_TERM follows the 407 functions and F_INIT. The bridge
# logs termination even for front-buffer probes, which emit no swap summary.
_TERM = re.compile(r"^\[OPENGL-SPIKE\] selector=408 msr=[0-9a-f]{8} query-write=0$", re.M)


def await_bridge_exit(guest: GuestSession, offset: int) -> None:
    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline:
        if _TERM.search(guest.log_text(), offset):
            return
        time.sleep(0.4)
    raise RuntimeError("no OpenGL bridge termination after Open (selector=408)")


def check_bridge(log: str, offset: int, swaps: int):
    # A prior run or a malformed/timing-disabled summary must not masquerade
    # as a successful no-swap probe. The stopped journal is required separately.
    terms = list(_TERM.finditer(log, offset))
    summaries = HOST_SUMMARY.findall(log, offset)
    expected = [(str(swaps), "0")] if swaps else []
    if (len(terms) != 1 or [s[:2] for s in summaries] != expected
            or log.count("[OPENGL-SPIKE] summary", offset) != len(expected)
            or HOST_SUMMARY.search(log, terms[0].end())):
        raise RuntimeError(f"expected bridge exit, {swaps} swaps and zero rejects, got {summaries}")
    return summaries


def run(
    system: Path,
    probe: Path,
    guest_vm: str,
    work: Path,
    front_buffer: bool = False,
    display: str = "standard",
    console_transport: str | None = None,
    grid: bool = False,
    window_pair: bool = False,
) -> None:
    app = _probe_name(front_buffer, grid, window_pair)
    exchange = build_testout_disk(work, probe, app_name=app)
    display_env = SHEEPSTATION_DISPLAY_ENV if display == "sheepstation" else STANDARD_DISPLAY_ENV
    env = {
        **display_env,
        "NS_OPENGL_SPIKE": "1", "NS_OPENGL_SPIKE_TIMINGS": "1", "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "1" if guest_vm == "off" else "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2" if guest_vm == "on" else "12",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
    }
    start_floor = int(time.time()) - 2
    exact_lease: dict | None = None
    outcome: dict | None = None
    with GuestSession(
        system, work / "ui", profile=STANDARD_DISPLAY_PROFILE, clone_dest=work / "system.dsk",
        extra_env=env, native=native_nvram.launch_inputs("off"), admission_mode="shared",
        foreground_qualified=True, console_transport=console_transport, timeout=300,
        emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
    ) as guest:
        try:
            exact_lease = _verify_live_exact_lease(Path(guest.lease_identity.rundir_text), start_floor)
            binary_path = Path(guest.lease_identity.binary)
            binary_sha256 = file_sha256(binary_path)
            print(f"binary_sha256={binary_sha256} lease={exact_lease}", flush=True)
            if not wait_for_desktop_or_aaud(guest.guard, 110):
                raise RuntimeError("Finder desktop readiness was not observed")
            driver = UiDriver(
                session=guest, console=guest.attach_console(), snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir, artifacts_dir=work,
                guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
            )
            finder.open_path(driver, ("TestOut",), focus_desktop=True, timeout=30,
                             settle_restore=waits.DEFAULT_RESTORE_SETTLE_S)
            offset = finder.dispatch_open(
                driver, app, parent_title="TestOut",
                key_delay=0.07, cursor=lambda: len(guest.log_text()),
            )
            await_bridge_exit(guest, offset)
            snapshot = driver.wait_for(finder.is_finder_owner, timeout=25, step="probe exited to Finder")
            outcome = guest.shutdown(timeout=60)
        finally:
            guest.runner.copy_artifacts(work)
            _terminate_bound_lease_if_unclean(guest, exact_lease, outcome, start_floor)

    log = (work / "boot.log").read_text()
    dserr = failure_bundle.analyze_dserr(log, snapshot=snapshot)
    if (not observe.saw_clean_shutdown(log) or not outcome["powerdown"] or outcome["exit_code"] != 0
            or observe.saw_guest_crash(log) or dserr.status != "clean"):
        raise RuntimeError(f"guest health or shutdown was not confirmed: {outcome}")
    if not STANDARD_SCANOUT.search(log):
        raise RuntimeError("native display scanout was not confirmed")
    of_identity = SHEEPSTATION_OF_WITNESS.search(log)
    if display == "sheepstation" and not of_identity:
        raise RuntimeError("SheepStation Display OF identity was not confirmed")
    if display == "standard" and of_identity:
        raise RuntimeError("unexpected SheepStation Display OF identity on Standard Display")
    binary_build_id = _binary_build_id(binary_path, work / "launch")
    vm = vm_policy.read(log)
    print(vm.to_dict())
    if (guest_vm == "on" and not vm.vm_started) or (
        guest_vm == "off" and (vm.vm_started or vm.state != vm_policy.HYBRID)
    ) or (
        guest_vm == "disk" and vm.vm_started
    ):
        raise RuntimeError(f"guest VM {guest_vm} was not confirmed")
    swaps = {PAIR_APP: 4, GRID_APP: 2, FRONT_APP: 0, APP: 6}[app]
    check_bridge(log, offset, swaps)
    journal = read_testout_journal(exchange, work, journal_name="opengl_abi_probe.txt")
    print(journal)
    check_journal(journal, front_buffer, grid, window_pair)
    result = {
        "verdict": "PASS",
        "console_transport": guest.console_transport,
        "binary_sha256": binary_sha256,
        "binary_build_id": binary_build_id,
        "exact_lease_identity": exact_lease,
        "system": str(system),
        "probe_sha256": file_sha256(probe),
        "display": display,
        "of_identity_witness": of_identity[0] if of_identity else None,
        "guest_vm": guest_vm,
        "guest_vm_witness": vm.to_dict(),
        "dserr": dserr.to_dict(),
        "host_opengl": {"swaps": swaps, "rejected": 0, "front_buffer": front_buffer, "probe": app},
        "shutdown": outcome,
        **fast_path.receipts(log, runner="host-opengl-pixel"),
    }
    (work / "result.json").write_text(json.dumps(result, indent=2) + "\n")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, required=True, help="Prepared Mac OS 9.2.2 disk")
    parser.add_argument("--probe", type=Path, help="Probe MacBinary built with SHEEPRAZOR_OPENGL_MACBINARY")
    parser.add_argument("--display", choices=("standard", "sheepstation"), default="standard",
                        help="Select Standard Display or SheepStation Display")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--window-pair", action="store_true", help="Check alternating window drawables across four swaps")
    mode.add_argument("--grid", action="store_true", help="Check two offscreen frames of 1,100 texture binds")
    mode.add_argument("--front-buffer", action="store_true", help="Test single-buffer glFinish and glFlush without swaps")
    parser.add_argument("--guest-vm", choices=("on", "off", "disk"), required=True,
                        help="on requires VM enabled; off forces hybrid VM off; disk expects saved VM off in Memory")
    parser.add_argument("--artifacts-dir", type=Path,
                        help="Optional output directory for retained artifacts")
    parser.add_argument("--cleanup-clone", action="store_true",
                        help="Remove temporary system.dsk clone after recording result.json")
    parser.add_argument("--console-transport", choices=("shm", "rpc", "vnc"), default=None,
                        help="Override console transport (defaults to resolve_console_transport())")
    args = parser.parse_args()
    if args.probe is None:
        app = _probe_name(args.front_buffer, args.grid, args.window_pair)
        args.probe = DEFAULT_PROBE.with_name(f"{app}.bin")
    for path in (args.system, args.probe):
        if not path.is_file():
            parser.error(f"missing file: {path}")
    if args.artifacts_dir is not None:
        work = args.artifacts_dir.resolve()
        work.mkdir(parents=True, exist_ok=True)
    else:
        work = Path(tempfile.mkdtemp(prefix="sheep-opengl-pixel-")).resolve()
    print(f"artifacts={work} system={args.system.resolve()} display={args.display} "
          f"probe_sha256={file_sha256(args.probe)}",
          flush=True)
    run(args.system.resolve(), args.probe.resolve(), args.guest_vm, work, args.front_buffer, args.display,
        console_transport=args.console_transport, grid=args.grid, window_pair=args.window_pair)
    if args.cleanup_clone and (work / "system.dsk").is_file():
        (work / "system.dsk").unlink()
    witness = "front-buffer finish and flush" if args.front_buffer else "six swaps, zero rejects"
    if args.window_pair:
        witness = "two windows, four swaps, zero rejects"
    elif args.grid:
        witness = "two texture grid frames, zero rejects"
    label = "SheepStation Display" if args.display == "sheepstation" else "Standard Display"
    print(f"PASS {label} guest VM {args.guest_vm}, {witness}")


if __name__ == "__main__":
    main()
