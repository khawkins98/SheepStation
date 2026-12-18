#!/usr/bin/env python3
"""Run the classic Mac Quake III Arena demo on a private ATI games disk clone."""

import argparse
import json
import os
from pathlib import Path
import re
import secrets
import statistics
import sys
import tempfile
import time

from PIL import Image, ImageOps

from run_ati_video import PROFILE, wait_for_desktop
from sse2e import failure_bundle, fast_path, finder, guards, native_nvram, observe, ocr
from sse2e.driver import UiDriver
from sse2e.session import GuestSession, file_sha256

TIMING = re.compile(r"\b(\d+)\s+frames[, ]+?(\d+\.\d+)\s+seconds[: ]+?(\d+\.\d+)\s+fps\b", re.I)
REJECTED = re.compile(r"^\[ATI-PRIM-REJECT\] reason=([\w-]+) count=([1-9]\d*)", re.M)
PRIMITIVES = re.compile(r"^\[ATI-PRIM-SINK\].*?\baccepted=(\d+)\b", re.M)


def timing_result(text: str, marker: str) -> dict | None:
    # The marker follows the launch command and precedes its result. A previous
    # score must never satisfy a subsequent replay if the guest stopped reading input.
    _, present, current = text.lower().rpartition(marker)
    match = TIMING.search(current) if present else None
    if match is None:
        return None
    frames, seconds, fps = int(match[1]), float(match[2]), float(match[3])
    if frames <= 0 or seconds <= 0 or fps <= 0:
        return None
    # Quake prints one decimal place for seconds and FPS. Allow its rounding.
    if not frames / (seconds + 0.051) - 0.051 <= fps <= frames / max(seconds - 0.051, 0.001) + 0.051:
        return None
    return {"frames": frames, "seconds": seconds, "fps": fps}


def primitive_rejections(log: str) -> dict[str, int]:
    """Keep the last emitted lower bound for each GPU rejection reason."""
    counts = {}
    for reason, count in REJECTED.findall(log):
        counts[reason] = max(counts.get(reason, 0), int(count))
    return counts


def console_command(vnc, text: str) -> None:
    vnc.type_text(text, delay=0.045)
    vnc.key("return")


def read_console(vnc, frame: Path) -> str:
    vnc.capture(str(frame))
    with Image.open(frame) as captured:
        # The console occupies the top half of the 640x480 demo display.
        console = captured.convert("L").crop((0, 0, captured.width, captured.height // 2))
        console = ImageOps.invert(console.point(lambda shade: 255 if shade >= 155 else 0))
        console.resize((console.width * 3, console.height * 3), Image.Resampling.NEAREST).save(
            frame.with_suffix(".ocr.png")
        )
    return ocr.read(frame.with_suffix(".ocr.png"), psm=6, timeout=10)


def run_timedemo(vnc, artifacts: Path, count: int, timeout: float) -> list[dict]:
    results = []
    vnc.key("`")
    time.sleep(0.6)
    console_command(vnc, "timedemo 1")
    for index in range(count):
        marker = "qbench" + "".join(secrets.choice("23456789") for _ in range(6))
        # Playback closes the console. Quake executes nextdemo after printing the score.
        console_command(vnc, "set nextdemo toggleconsole")
        console_command(vnc, f"echo {marker}")
        console_command(vnc, "demo demo001")
        frame = artifacts / f"timedemo-{index + 1}.png"
        deadline = time.monotonic() + timeout
        result = None
        while time.monotonic() < deadline:
            time.sleep(2)
            text = read_console(vnc, frame)
            frame.with_suffix(".txt").write_text(text)
            result = timing_result(text, marker)
            if result is not None:
                break
        if result is None:
            raise ocr.OcrUnmeasured(f"could not confirm timedemo {index + 1} from its console receipt")
        results.append(result)
    console_command(vnc, "quit")
    return results


def run(args, artifacts: Path, report: dict) -> int:
    private_disk = artifacts / "system.dsk"
    native = native_nvram.launch_inputs(args.native_nvram)
    extra_env = {
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_RAGE128PS_3D_BACKEND": "metal",
        "NS_M18_RAGE128PS_TOPOLOGY_EXPAND": "1",
    }
    with GuestSession(
        args.system, artifacts / "ui", profile=PROFILE, clone_dest=private_disk,
        extra_env=extra_env, foreground_qualified=True, console_transport="vnc",
        admission_mode="exclusive" if args.benchmark else "shared", native=native,
        timeout=int(420 + args.runs * args.demo_timeout), measured=args.benchmark,
    ) as guest:
        report["lease"] = guest.lease_identity.to_dict()
        report["binary_sha256"] = file_sha256(Path(guest.lease_identity.binary))
        try:
            if not wait_for_desktop(guest.guard, 240):
                raise ocr.OcrUnmeasured("Finder desktop readiness was not observed")
            vnc = guest.attach_vnc()
            driver = UiDriver(
                session=guest, vnc=vnc, snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir, artifacts_dir=artifacts,
                guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
            )
            report["workload_log_offset"] = len(guest.log_text())
            finder.open_app(driver, args.app, folder_path=(args.volume, *args.folder), timeout=70)
            time.sleep(3)
            report["samples"] = run_timedemo(vnc, artifacts, args.runs, args.demo_timeout)
            driver.wait_for(finder.is_finder_owner, step="quake3_return_to_finder", timeout=30)
            report["shutdown"] = guest.shutdown(timeout=60)
        finally:
            guest.runner.copy_artifacts(artifacts)
    log = (artifacts / "boot.log").read_text()
    if observe.saw_guest_crash(log) or failure_bundle.analyze_dserr(log).status == "error":
        raise RuntimeError("guest crash or system error recorded")
    if (not observe.saw_clean_shutdown(log) or not report["shutdown"]["powerdown"]
            or report["shutdown"]["exit_code"] != 0):
        raise RuntimeError("guest did not shut down cleanly")
    if failure_bundle.analyze_dserr(log).status != "clean":
        raise ocr.OcrUnmeasured("guest system-error state was unmeasured")
    nvram = native_nvram.witness(log, args.native_nvram)
    if not nvram["ok"]:
        raise ocr.OcrUnmeasured(nvram["reason"])
    receipt = PRIMITIVES.search(log)
    if receipt is None:
        raise ocr.OcrUnmeasured("ATI primitive sink receipt unavailable")
    report["ati_primitives_accepted"] = int(receipt[1])
    rejected = primitive_rejections(log[report["workload_log_offset"]:])
    if rejected:
        report["ati_primitive_rejection_lower_bounds"] = rejected
        raise RuntimeError("Rage 128 discarded 3D commands during the Quake III workload")
    if report["ati_primitives_accepted"] == 0:
        raise RuntimeError("no Rage 128 3D primitives accepted")
    frame_counts = {sample["frames"] for sample in report["samples"]}
    if len(frame_counts) != 1:
        raise ocr.OcrUnmeasured("timedemo frame counts disagree")
    report["median_fps"] = statistics.median(sample["fps"] for sample in report["samples"])
    report["verdict"] = "PASS"
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, required=True, help="Prepared Quake III demo system disk")
    parser.add_argument("--volume", default="untitled", help="Finder name of the system volume")
    parser.add_argument("--folder", action="append", help="Each folder under the volume, top-down (default: Quake 3 Demo)")
    parser.add_argument("--app", default="MacQuake3", help="Finder name of the installed demo")
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--benchmark", action="store_true", help="Require an exclusive performance boot")
    parser.add_argument("--demo-timeout", type=float, default=120)
    native_nvram.add_argument(parser, default="off")
    args = parser.parse_args()
    if not args.system.is_file() or args.runs < 1 or not 0 < args.demo_timeout <= 600:
        parser.error("--system must exist, --runs must be positive, and --demo-timeout must be in (0, 600]")
    args.system = args.system.resolve()
    if args.folder is None:
        args.folder = ["Quake 3 Demo"]
    artifacts = Path(tempfile.mkdtemp(prefix="sheep-quake3-")).resolve()
    if args.native_nvram == "on" and not native_nvram.wrapped():
        try:
            code = native_nvram.wrap(sys.argv[1:], Path(__file__).resolve(), artifacts)
            return 4 if native_nvram.refused(code) else code
        except native_nvram.Unavailable as exc:
            print(f"UNMEASURED: {exc}")
            return 4
    print(f"Quake III artifacts: {artifacts}", flush=True)
    report = {
        "system": str(args.system), "profile": PROFILE, "native_nvram": args.native_nvram,
        "disk_size": args.system.stat().st_size, "disk_mtime_ns": args.system.stat().st_mtime_ns,
        "app_path": [args.volume, *args.folder, args.app],
        "replay": "demo001", "load_before": os.getloadavg(), "verdict": "UNMEASURED",
    }
    code = 4
    try:
        code = run(args, artifacts, report)
    except ocr.OcrUnmeasured as exc:
        boot_log = artifacts / "boot.log"
        log = boot_log.read_text() if boot_log.is_file() else ""
        if observe.saw_guest_crash(log) or failure_bundle.analyze_dserr(log).status == "error":
            report.update(verdict="FAIL", reason="guest crash or system error recorded")
            code = 1
        elif rejected := primitive_rejections(log[report.get("workload_log_offset", len(log)):]):
            report.update(
                verdict="FAIL", reason="Rage 128 discarded 3D commands during the Quake III workload",
                ati_primitive_rejection_lower_bounds=rejected, timing_status=str(exc),
            )
            code = 1
        else:
            report.update(verdict="INCONCLUSIVE", reason=str(exc))
    except native_nvram.Unavailable as exc:
        report["reason"] = str(exc)
    except (OSError, RuntimeError) as exc:
        report.update(verdict="FAIL", reason=str(exc))
        code = 1
    finally:
        boot_log = artifacts / "boot.log"
        if boot_log.is_file():
            report.update(fast_path.receipts(boot_log.read_text(), runner="quake3-demo"))
        report["load_after"] = os.getloadavg()
        (artifacts / "result.json").write_text(json.dumps(report, indent=2) + "\n")
        print(json.dumps(report, indent=2))
    return code


if __name__ == "__main__":
    raise SystemExit(main())
