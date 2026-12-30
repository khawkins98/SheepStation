#!/usr/bin/env python3
"""Live G93-2 SheepCount signed SheepPkg v2 install/launch/remove verification (9.2.2 v02.28).

Exercises the end-to-end #330 contract without mounting any guest disk image on the host:
  1. Stages a read-only SheepCount SheepPkg v2 test fixture signed with an ephemeral test
     ECDSA P-256 keypair, and verifies negative/positive admission & occupied-drive controls.
  2. Installs SheepCount onto a private stopped macos922-import-source.dsk clone using
     write-ahead journaling + offline HFS+ fork/Finder-metadata validation.
  3. Boots Mac OS 9.2.2 v02.28 WITHOUT the install media attached (newworld-native-product-v0228,
     ns-boot-lock.sh shared), launches installed SheepCount, increments the counter, quits, and
     performs authentic guest POWERDOWN shutdown.
  4. Inspects both forks & Finder metadata offline without mounting, removes SheepCount cleanly
     on the stopped clone, and verifies user files & retained original disk are preserved.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from dataclasses import asdict
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import sys
import time
from typing import Any

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
for _p in (HERE, TOOLS, TOOLS / "core", TOOLS / "diagnostics"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

from sse2e import (  # noqa: E402
    drive,
    failure_bundle,
    fast_path,
    finder as finder_ui,
    hilite,
    journey,
    native_nvram,
    session,
    shutdown_wait,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH_PIN = "3879103029"  # Thu 2026-12-03 00:37:09 (avoids Sat 18:07 SU stall)
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/macos922-import-source.dsk")
POWERDOWN = "[CUDA] authentic guest POWERDOWN acknowledged"


def _discover_sheepcount_bin(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve(strict=True)
    env_bin = os.environ.get("NS_SHEEPCOUNT_BIN")
    if env_bin:
        return Path(env_bin).expanduser().resolve(strict=True)
    candidates: list[Path] = []
    bundle_env = os.environ.get("NS_GUEST_APPS_BUNDLE")
    if bundle_env:
        candidates.append(Path(bundle_env).expanduser() / "SheepCount.bin")
    cache_root = Path.home() / "Library" / "Caches" / "SheepStation" / "guest-apps"
    if cache_root.is_dir():
        candidates.extend(sorted(cache_root.glob("**/SheepCount.bin"), reverse=True))
    candidates.append(REPO.parent / "SheepStation-Apps" / "rez-build" / "build" / "SheepCount.bin")
    candidates.append(REPO.parents[1] / "SheepStation-Apps" / "rez-build" / "build" / "SheepCount.bin")
    candidates.append(Path("/Users/Shared/macemu/SheepCount.bin"))
    for cand in candidates:
        if cand.is_file():
            return cand.resolve(strict=True)
    raise FileNotFoundError(
        "SheepCount.bin not found; pass --sheepcount-bin PATH or set NS_SHEEPCOUNT_BIN"
    )


def _run_trial_tool(*args: str) -> dict[str, Any]:
    cmd = [
        "cargo",
        "run",
        "--quiet",
        "-p",
        "sheepstation-core",
        "--features",
        "test-support",
        "--example",
        "sheeppkg_v2_trial",
        "--",
        *args,
    ]
    proc = subprocess.run(
        cmd,
        cwd=REPO / "SheepStation" / "src-tauri",
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"sheeppkg_v2_trial {' '.join(args)} failed (rc={proc.returncode}):\n"
            f"stdout={proc.stdout}\nstderr={proc.stderr}"
        )
    return json.loads(proc.stdout)


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fp:
        while chunk := fp.read(256 * 1024):
            h.update(chunk)
    return h.hexdigest()


def _launch_and_increment_sheepcount(
    guest: session.GuestSession,
    console: Any,
    artifacts: Path,
) -> dict[str, Any]:
    driver = UiDriver(
        session=guest,
        console=console,
        artifacts_dir=artifacts,
        clock=time.monotonic,
        sleep=time.sleep,
    )
    root_vol = "untitled"

    # Navigate Finder -> untitled -> Applications (Mac OS 9) -> SheepCount.
    snap_app = finder_ui.open_app(
        driver,
        "SheepCount",
        folder_path=(root_vol, "Applications (Mac OS 9)"),
        title_contains="SheepCount",
        timeout=60.0,
    )

    front = snap_app.front_window()
    if front is None or "sheepcount" not in (front.title or "").lower():
        raise RuntimeError(f"Expected SheepCount front window, got {front!r}")

    # Capture frame before increment.
    before_png = artifacts / "sheepcount_before.png"
    console.capture(before_png)
    before_sha = _sha256_file(before_png)

    # Increment counter twice via SheepCount's Count menu shortcut (Cmd+K).
    console.key("super-k")
    time.sleep(0.5)
    console.key("super-k")
    time.sleep(0.6)

    after_png = artifacts / "sheepcount_after.png"
    console.capture(after_png)
    after_sha = _sha256_file(after_png)

    if before_sha == after_sha:
        raise RuntimeError("SheepCount display did not visually change after Count action")

    # Quit SheepCount cleanly with Cmd+Q and wait for Finder.
    snap_finder = finder_ui.quit_to_finder(
        driver, app_name="SheepCount", timeout=45.0, qualified=True
    )
    finder_frames: list[dict[str, str]] = []
    for idx in range(3):
        fpath = artifacts / f"finder_settled_{idx}.png"
        console.capture(fpath)
        finder_frames.append({"file": fpath.name, "sha256": _sha256_file(fpath)})
        if idx < 2:
            time.sleep(0.35)
    manifest_frames = [
        {"file": before_png.name, "sha256": before_sha},
        {"file": after_png.name, "sha256": after_sha},
        *finder_frames,
    ]
    manifest_path = artifacts / "screen_manifest.json"
    manifest_path.write_text(
        json.dumps({"frames": manifest_frames}, indent=2) + "\n",
        encoding="utf-8",
    )

    fg = snap_finder.foreground_process
    fg_name = ""
    if fg is not None and getattr(fg, "name_hex", None):
        try:
            fg_name = bytes.fromhex(fg.name_hex).decode("mac_roman", errors="replace")
        except ValueError:
            fg_name = ""
    return {
        "startup_volume": root_vol,
        "window_title": front.title,
        "before_png": str(before_png),
        "before_png_sha256": before_sha,
        "after_png": str(after_png),
        "after_png_sha256": after_sha,
        "screen_manifest": str(manifest_path),
        "pixels_changed": before_sha != after_sha,
        "finder_front_after_quit": fg_name,
    }


def _shutdown_from_finder(
    guest: session.GuestSession, console: Any
) -> tuple[str, dict[str, Any]]:
    runner = guest.runner
    snap = waits.wait_for_snapshot(
        guest.snapshot,
        hilite.finder_authenticated,
        step="authenticated Finder before Shut Down",
        timeout=60,
        snapshot_timeout=15.0,
        lease=runner,
        alive=runner.is_running,
        capture_bundle_on_failure=False,
    )
    y = hilite.special_item_y(snap, ("Shut Down", "Shut Down "))
    tail = shutdown_wait.LogTail(guest.boot_log)
    try:
        console.menu_select(230, 270, y)
    except session.LifecycleLeaseExited:
        pass
    progress = shutdown_wait.wait_for_shutdown(
        poll=shutdown_wait.popen_poll(runner.proc),
        read_log=tail.read,
        policy=shutdown_wait.WaitPolicy.for_base(60),
    )
    exit_code = runner.wait(60)
    if exit_code != 0:
        raise RuntimeError(f"guest Shut Down exited {exit_code}")
    final = runner.read_scored_boot_log()
    return final, {
        "exit_code": exit_code,
        "wait": progress.to_dict(),
        "slot_outcome": runner.slot_outcome(),
        "powerdown": POWERDOWN in final,
    }


def run_trial(args: argparse.Namespace) -> int:
    artifacts = args.artifacts.resolve()
    artifacts.mkdir(parents=True, exist_ok=True)
    source = args.system.resolve(strict=True)
    sheepcount_bin = _discover_sheepcount_bin(args.sheepcount_bin)

    run_id = f"g93-2-{secrets.token_hex(4)}"
    work = artifacts / f"run-{run_id}"
    work.mkdir(mode=0o700, parents=True, exist_ok=True)
    pkg_dir = work / "pkg-fixture"
    lib_root = work / "library"
    orig_copy = work / "original.dsk"
    clone_copy = work / "clone.dsk"

    summary: dict[str, Any] = {
        "verdict": "UNMEASURED",
        "profile": PROFILE,
        "rtc_epoch": RTC_EPOCH_PIN,
        "source_system": str(source),
        "sheepcount_bin": str(sheepcount_bin),
        "sheepcount_bin_sha256": _sha256_file(sheepcount_bin),
        "artifacts": str(artifacts),
    }

    try:
        # 1. Stage signed SheepCount fixture & run admission controls.
        admission_report = _run_trial_tool(
            "prepare-fixture", str(sheepcount_bin), str(pkg_dir)
        )
        summary["admission_controls"] = admission_report
        if not all(admission_report["controls"].values()):
            raise RuntimeError(f"Admission controls failed: {admission_report['controls']}")

        # 2. Retain unmodified original copy and clone private writable copy (APFS clonefile).
        session.clone_disk(source, orig_copy)
        orig_sha_before = _sha256_file(orig_copy)
        session.clone_disk(orig_copy, clone_copy)
        summary["original_sha256_before"] = orig_sha_before

        # 3. Install SheepCount onto stopped clone & inspect offline without mounting.
        install_receipt = _run_trial_tool(
            "install",
            str(lib_root),
            "g93-2-vm",
            str(clone_copy),
            str(orig_copy),
            str(pkg_dir),
        )
        summary["install_receipt"] = install_receipt

        installed_disk = lib_root / "g93-2-vm" / "system.dsk"
        offline_installed = _run_trial_tool(
            "inspect", str(installed_disk), "/Applications (Mac OS 9)/SheepCount"
        )
        offline_user_pre = _run_trial_tool(
            "inspect", str(installed_disk), "/Applications (Mac OS 9)/UserKeep.txt"
        )
        summary["offline_pre_boot_inspect"] = {
            "sheepcount": offline_installed,
            "user_keep": offline_user_pre,
        }
        if not offline_installed.get("present") or not offline_user_pre.get("present"):
            raise RuntimeError("Offline pre-boot inspection failed")

        # 4. Boot Mac OS 9.2.2 v02.28 WITHOUT install media attached.
        with ExitStack() as stack:
            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"g93-2-{secrets.token_hex(4)}"
                return runner

            guest = session.GuestSession(
                installed_disk,
                work / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_MACHINE_CAPABILITY": "enhanced",
                    "NS_UI_AUTH": "1",
                    "NS_NVRAM_NATIVE_WIRE": "0",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                },
                foreground_qualified=True,
                finder_shadow=False,
                native=native_nvram.launch_inputs("off"),
                timeout=360,
                emulator_args=("--fastappletalk", "false", "--noclipboard", "true"),
            )
            stack.callback(guest.close)
            guest.start()
            summary["lease"] = guest.lease_identity.to_dict()
            _, provenance, _launch = journey.validate_provenance(guest)
            summary["provenance"] = provenance

            if not drive._await_ready(guest.runner, 300):
                raise RuntimeError("Finder READY missing")
            console = guest.attach_console()
            summary["sheepcount_live"] = _launch_and_increment_sheepcount(
                guest, console, artifacts
            )

            final_log, shutdown_info = _shutdown_from_finder(guest, console)
            dserr_v = failure_bundle.analyze_dserr(final_log)
            guest.runner.copy_artifacts(artifacts)
            summary["bootLogReceipts"] = fast_path.receipts(
                final_log, runner="g93-2-sheepcount", best_effort_warning=True
            )
            summary["dserr"] = asdict(dserr_v)
            summary["shutdown"] = shutdown_info

            # Record [VM-STATE] line from boot.log
            vm_state_lines = [
                ln.strip() for ln in final_log.splitlines() if "[VM-STATE]" in ln
            ]
            summary["vm_state_lines"] = vm_state_lines

        # 5. Post-boot offline inspection without mounting.
        offline_post_boot = _run_trial_tool(
            "inspect", str(installed_disk), "/Applications (Mac OS 9)/SheepCount"
        )
        summary["offline_post_boot_inspect"] = offline_post_boot

        # 6. Clean removal on stopped clone while preserving user file & retained original.
        remove_report = _run_trial_tool(
            "remove", str(lib_root), "g93-2-vm", str(orig_copy)
        )
        summary["remove_report"] = remove_report
        orig_sha_after = _sha256_file(orig_copy)
        summary["original_sha256_after"] = orig_sha_after

        # Run ss-screen-verdict.py against the captured visual manifest + retained boot.log.
        boot_log_path = artifacts / "boot.log"
        manifest_path = Path(summary["sheepcount_live"]["screen_manifest"])
        sv = subprocess.run(
            [
                sys.executable,
                str(TOOLS / "core" / "ss-screen-verdict.py"),
                str(manifest_path),
                "--log",
                str(boot_log_path),
                "--profile",
                PROFILE,
                "--expect",
                "FINDER",
                "--json",
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        sv_stdout = sv.stdout.strip()
        sv_stderr = sv.stderr.strip()
        summary["screen_verdict_rc"] = sv.returncode
        summary["screen_verdict_stdout"] = sv_stdout
        summary["screen_verdict_stderr"] = sv_stderr
        sv_ok = (
            sv.returncode == 0
            and "SCREEN-VERDICT: FINDER" in sv_stdout
            and "SCREEN-VERDICT: UNMEASURED" not in sv_stdout
            and "SCREEN-VERDICT-DSERR: status=clean" in sv_stderr
        )

        all_ok = (
            sv_ok
            and dserr_v.status == "clean"
            and shutdown_info["powerdown"]
            and summary["sheepcount_live"]["pixels_changed"]
            and offline_post_boot.get("present") is True
            and offline_post_boot.get("data_fork_sha256")
            == admission_report["data_fork_sha256"]
            and offline_post_boot.get("resource_fork_sha256")
            == admission_report["resource_fork_sha256"]
            and offline_post_boot.get("file_type") == "APPL"
            and offline_post_boot.get("creator") == "Sct1"
            and offline_post_boot.get("fd_flags") in ("0x0000", "0x0100")
            and remove_report.get("removed") is True
            and remove_report.get("app_gone") is True
            and remove_report.get("user_file_preserved") is True
            and remove_report.get("original_byte_identical") is True
            and orig_sha_before == orig_sha_after
        )
        summary["verdict"] = "PASS" if all_ok else "FAIL"
    except Exception as exc:
        summary["verdict"] = "FAIL"
        summary["error"] = str(exc)

    out_json = artifacts / "g93_2_verdict.json"
    out_json.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary, indent=2))
    # Clean up large temporary disk clones while retaining receipts, logs, and screenshots.
    shutil.rmtree(work, ignore_errors=True)
    return 0 if summary["verdict"] == "PASS" else 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    parser.add_argument("--sheepcount-bin", type=Path, default=None)
    parser.add_argument("--artifacts", type=Path, default=None)
    args = parser.parse_args()
    if args.artifacts is None:
        from sheeplib.dumps import dumps_root

        args.artifacts = dumps_root() / "os332-wave1-20261230" / "ss-330"
    return run_trial(args)


if __name__ == "__main__":
    raise SystemExit(main())
