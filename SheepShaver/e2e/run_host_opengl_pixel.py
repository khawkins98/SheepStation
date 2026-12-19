#!/usr/bin/env python3
"""Check hosted OpenGL pixels on Standard Display using a private system clone.

From SheepShaver, use tools/ns-boot-lock.sh shared -- e2e/.venv/bin/python
e2e/run_host_opengl_pixel.py --system PATH --probe PATH --guest-vm on
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import tempfile
import time

from run_ati_pixel_witness import build_testout_disk, read_testout_journal
from run_ati_video import wait_for_desktop
from run_quake3_demo import HOST_SUMMARY, STANDARD_DISPLAY_ENV, STANDARD_DISPLAY_PROFILE, STANDARD_SCANOUT
from sse2e import failure_bundle, fast_path, finder, guards, native_nvram, observe, vm_policy, waits
from sse2e.driver import UiDriver
from sse2e.session import GuestSession, file_sha256

APP = "OpenGLTexturedProbe"
FRONT_APP = "OpenGLFrontProbe"
DEFAULT_PROBE = Path(__file__).resolve().parents[1] / "build" / "guest-testbench" / f"{APP}.bin"


def check_journal(journal: str, front_buffer: bool = False) -> None:
    # Each TestOut starts empty. Require the complete app lifecycle as well as
    # individual pixel checks so a partial run cannot pass on an early sample.
    required = {"triangle-metadata=pass", "lights=8", "triangle=pass", "closeconnection=0"}
    if front_buffer:
        required.add("front-finish=pass")
    else:
        required.update({"glu-table=pass", "indexed-lighting=pass", "sequential-lighting=pass",
                         "texture-inputs=cross-page", "gl-error=0", "buffer-rect=pass"})
    missing = required.difference(journal.split())
    if missing:
        raise RuntimeError(f"missing guest receipts: {sorted(missing)}")
    for mode in (() if front_buffer else ("1700", "1701", "1702")):
        if f"matrix-roundtrip mode={mode} result=pass" not in journal.splitlines():
            raise RuntimeError(f"missing matrix round-trip receipt for mode {mode}")
    if (not journal.startswith("app-entry\n") or not journal.rstrip().endswith("\napp-exit")
            or "fail" in journal.lower()):
        raise RuntimeError("failed or incomplete OpenGL probe journal")


def run(system: Path, probe: Path, guest_vm: str, work: Path, front_buffer: bool = False) -> None:
    app = FRONT_APP if front_buffer else APP
    exchange = build_testout_disk(work, probe, app_name=app)
    env = {
        **STANDARD_DISPLAY_ENV,
        "NS_OPENGL_SPIKE": "1", "NS_OPENGL_SPIKE_TIMINGS": "1", "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "1" if guest_vm == "off" else "0",
        "NS_M18_DISK_CLASSIC": "1", "NS_M18_DISK_CLASSIC_DELAY": "2",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
    }
    with GuestSession(
        system, work / "ui", profile=STANDARD_DISPLAY_PROFILE, clone_dest=work / "system.dsk",
        extra_env=env, native=native_nvram.launch_inputs("off"), admission_mode="shared",
        foreground_qualified=True, console_transport="vnc", timeout=300,
        emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
    ) as guest:
        try:
            binary_sha256 = file_sha256(Path(guest.lease_identity.binary))
            print(f"binary_sha256={binary_sha256}", flush=True)
            if not wait_for_desktop(guest.guard, 100):
                raise RuntimeError("Finder desktop readiness was not observed")
            driver = UiDriver(
                session=guest, vnc=guest.attach_vnc(), snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir, artifacts_dir=work,
                guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
            )
            finder.open_path(driver, ("TestOut",), focus_desktop=True, timeout=30,
                             settle_restore=waits.DEFAULT_RESTORE_SETTLE_S)
            driver.key("esc")
            driver.type_text(app, delay=0.07)
            time.sleep(0.7)
            offset = len(guest.log_text())
            driver.key("super-o")
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline and "[OPENGL-SPIKE] selector=408 " not in guest.log_text()[offset:]:
                time.sleep(0.4)
            snapshot = driver.wait_for(finder.is_finder_owner, timeout=25, step="probe exited to Finder")
            outcome = guest.shutdown(timeout=60)
        finally:
            guest.runner.copy_artifacts(work)

    log = (work / "boot.log").read_text()
    dserr = failure_bundle.analyze_dserr(log, snapshot=snapshot)
    if (not observe.saw_clean_shutdown(log) or not outcome["powerdown"] or outcome["exit_code"] != 0
            or observe.saw_guest_crash(log) or dserr.status != "clean"):
        raise RuntimeError(f"guest health or shutdown was not confirmed: {outcome}")
    if not STANDARD_SCANOUT.search(log):
        raise RuntimeError("Standard Display scanout was not confirmed")
    vm = vm_policy.read(log)
    print(vm.to_dict())
    if (guest_vm == "on" and not vm.vm_started) or (
        guest_vm == "off" and (vm.vm_started or vm.state != vm_policy.HYBRID)
    ):
        raise RuntimeError(f"guest VM {guest_vm} was not confirmed")
    summaries = HOST_SUMMARY.findall(log, offset)
    swaps = 0 if front_buffer else 6
    actual = [summary[:2] for summary in summaries]
    expected = [(str(swaps), "0")] if swaps else []
    if actual != expected:
        raise RuntimeError(f"expected {swaps} swaps and zero rejects, got {summaries}")
    journal = read_testout_journal(exchange, work, journal_name="opengl_abi_probe.txt")
    print(journal)
    check_journal(journal, front_buffer)
    result = {
        "verdict": "PASS",
        "binary_sha256": binary_sha256,
        "system": str(system),
        "probe_sha256": file_sha256(probe),
        "display": "standard",
        "guest_vm": guest_vm,
        "guest_vm_witness": vm.to_dict(),
        "dserr": dserr.to_dict(),
        "host_opengl": {"swaps": swaps, "rejected": 0, "front_buffer": front_buffer},
        "shutdown": outcome,
        **fast_path.receipts(log, runner="host-opengl-pixel"),
    }
    (work / "result.json").write_text(json.dumps(result, indent=2) + "\n")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, required=True, help="Prepared Mac OS 9.2.2 disk")
    parser.add_argument("--probe", type=Path, help="Probe MacBinary built with SHEEPRAZOR_OPENGL_MACBINARY")
    parser.add_argument("--front-buffer", action="store_true", help="Test single-buffer glFinish and glFlush without swaps")
    parser.add_argument("--guest-vm", choices=("on", "off"), required=True,
                        help="on requires VM enabled in the guest Memory control panel")
    args = parser.parse_args()
    if args.probe is None:
        args.probe = DEFAULT_PROBE.with_name(f"{FRONT_APP}.bin") if args.front_buffer else DEFAULT_PROBE
    for path in (args.system, args.probe):
        if not path.is_file():
            parser.error(f"missing file: {path}")
    work = Path(tempfile.mkdtemp(prefix="sheep-opengl-pixel-")).resolve()
    print(f"artifacts={work} system={args.system.resolve()} probe_sha256={file_sha256(args.probe)}",
          flush=True)
    run(args.system.resolve(), args.probe.resolve(), args.guest_vm, work, args.front_buffer)
    witness = "front-buffer finish and flush" if args.front_buffer else "six swaps, zero rejects"
    print(f"PASS Standard Display guest VM {args.guest_vm}, {witness}")


if __name__ == "__main__":
    main()
