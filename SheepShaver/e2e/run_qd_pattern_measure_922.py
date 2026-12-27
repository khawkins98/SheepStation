#!/usr/bin/env python3
"""Issue #205 Section 4: live Mac OS 9.2.2 v02.28 QuickDraw patterned-fill measurement.

Measures patterned FillRect frequency, requested pixel volume, host rejection
overhead, and actual guest QuickDraw fallback drawing cost on universal Mac OS
9.2.2 (ROM v02.28, profile newworld-native-product-v0228, Coherent Memory,
NS_RTC_EPOCH=3879103029) without altering QuickDraw acceleration admission or
drawing semantics:

  1. `--suite drawing`: runs clean-room `QdPatternMeasure` (`Multiverse.h` +
     libc only) across matched `sheepstation_off`, `sheepstation_on`, and
     `sheepstation_fallback_hook` boots, bracketing strictly the post-Ready
     `'g' .. 'QD Pattern Done'` window with `RPC_METHOD_PROFILE_PHASE` +
     `proc_pid_rusage` so startup is excluded, verifying 100% bit-exact pixel
     parity, and separating host rejection overhead from guest fallback draw
     time.
  2. `--suite finder`: repeats a fixed Finder interaction cycle (open
     `untitled` -> `System Folder`, scroll sweeps + scrollbar trough clicks,
     window title-bar drag & return, open `Extensions`, close all windows to
     desktop) N times (default 3) after desktop settles on matched
     `sheepstation_on` and `sheepstation_off` boots, bracketing each repeat
     independently with `RPC_METHOD_PROFILE_PHASE` + `proc_pid_rusage` so
     boot/startup counters are cleanly subtracted.
  3. `--suite all`: runs both suites and writes a combined JSON report with
     medians, IQR/MAD spread, host-vs-guest cost separation, and a
     prototype-vs-defer recommendation.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
from typing import Any

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
for _p in (HERE, TOOLS):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import qd_pattern_measure as qpm  # noqa: E402
import run_display_baseline as base  # noqa: E402
import run_qd_accel_suite as qd  # noqa: E402
from run_ati_video import wait_for_desktop  # noqa: E402
from sse2e import (  # noqa: E402
    failure_bundle,
    fast_path,
    finder,
    guards,
    native_nvram,
    newworld as nw_mod,
    observe,
    phase_profile,
    rpc,
    vm_policy,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.session import GuestSession, file_sha256  # noqa: E402

PROFILE = base.PROFILE
RTC_EPOCH = "3879103029"
DEFAULT_SYSTEM = base.DEFAULT_SYSTEM
DEFAULT_PROBE_BIN = SHEEPSHAVER / "build" / "qd-pattern-measure" / "QdPatternMeasure.bin"

QD_PAT_READY_RE = re.compile(
    r"^\[APP\] frontApp='QdPatternMeasure' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='QD Pattern Ready' ticks=(\d+)$",
    re.M,
)
QD_PAT_RUNNING_RE = re.compile(
    r"^\[APP\] frontApp='QdPatternMeasure' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='QD Pattern Running' ticks=(\d+)$",
    re.M,
)
QD_PAT_DONE_RE = re.compile(
    r"^\[APP\] frontApp='QdPatternMeasure' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='(QD Pattern Done|QD Pattern Fail)' ticks=(\d+)$",
    re.M,
)


def _common_env(arm: str, exchange_disk: Path | None) -> dict[str, str]:
    env: dict[str, str] = {
        **qd.arm_display_env(arm),
        "NS_OPENGL_SPIKE": "0",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_READY_CPU": "1",
        "NS_TERM_DUMP": "1",
        "NS_JIT_PHASE_LEDGER": "1",
        "NS_RTC_EPOCH": RTC_EPOCH,
        "NS_M18_GUEST_VM_OFF": "0",
    }
    if exchange_disk is not None:
        env.update(
            {
                "NS_M18_DISK_CLASSIC": "1",
                "NS_M18_DISK_CLASSIC_DELAY": "2",
                "NS_M18_DISK_CLASSIC_IMAGE": str(exchange_disk),
            }
        )
    return env


def _verify_boot_health(
    *,
    arm: str,
    run_dir: Path,
    binary_build_id: str,
    shutdown: dict[str, Any],
) -> dict[str, Any]:
    boot_log_path = run_dir / "boot.log"
    boot_log = boot_log_path.read_text(errors="replace")
    launch_fields = nw_mod.key_value_file(run_dir / "launch")
    launch_bid = launch_fields.get("binary_build_id")
    if launch_bid != binary_build_id:
        raise RuntimeError(f"launch binary_build_id {launch_bid} != {binary_build_id}")

    if not base.ARCH_FINAL_RE.search(boot_log) or not base.SYSV_922_RE.search(boot_log):
        raise RuntimeError("missing v02.28 Coherent Memory or osVersion=0x0922 boot witness")

    vm_ev = vm_policy.read(boot_log)
    vm_fails = vm_policy.policy_failures(
        boot_log, expect=vm_policy.GUEST_CONTROLLED, disk_asks_for_vm=True
    )
    if vm_fails:
        raise RuntimeError(f"VM policy check failed: {vm_fails}")

    dserr = failure_bundle.analyze_dserr(boot_log)
    dserr_rec = {
        **dserr.to_dict(),
        "samples_count": len(dserr.samples),
        "transitions": base.dserr_transitions(dserr.samples),
    }
    if dserr.status != "clean" or observe.saw_guest_crash(boot_log):
        raise RuntimeError(f"guest error or crash detected: dserr={dserr_rec}")

    fp = fast_path.receipts(boot_log, runner="qd-pattern-measure")
    ss_fp_out = subprocess.check_output(
        [sys.executable, str(TOOLS / "diagnostics" / "ss-fastpath.py"), str(boot_log_path)],
        text=True,
    ).strip()
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path was not LIVE: {fp}")

    counters = base.parse_boot_counters(boot_log)
    qd2d = qd.parse_qd2d_counters(boot_log)
    adapter = qd.verify_arm_adapter_witness(arm, boot_log, counters, qd2d, "finder")

    clean_sd = (
        shutdown.get("exit_code") == 0
        and bool(shutdown.get("powerdown"))
        and observe.saw_clean_shutdown(boot_log)
    )
    if not clean_sd:
        raise RuntimeError(f"guest did not complete authentic clean shutdown: {shutdown}")

    shutdown_verdict = "EXITED" if clean_sd else "FAILED"
    verdict_line = (
        f"PASS arm={arm} rom=v02.28 os=0x0922 rtc={RTC_EPOCH} "
        f"shutdown={shutdown_verdict} dserr={dserr.status} "
        f"fastpath={fp.get('jitFastPathState')}"
    )
    return {
        "boot_log": boot_log,
        "boot_sig": launch_fields.get("boot_sig"),
        "vm_policy": vm_ev.to_dict(),
        "dserr": dserr_rec,
        "fastpath": {**fp, "ss_fastpath_cli": ss_fp_out},
        "counters": counters,
        "qd2d": qd2d,
        "adapter_witness": adapter,
        "clean_shutdown": clean_sd,
        "shutdown_verdict": shutdown_verdict,
        "verdict_line": verdict_line,
    }


def run_drawing_arm(
    *,
    arm: str,
    system_disk: Path,
    probe_bin: Path,
    run_dir: Path,
    target_w: int = 640,
    target_h: int = 480,
    keep_clones: bool = False,
) -> dict[str, Any]:
    """Run QdPatternMeasure on one display arm with startup strictly excluded."""
    run_dir = run_dir.resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    clone_disk = run_dir / "system.dsk"
    exchange_disk = base.build_testout_disk(run_dir, probe_bin.resolve(), app_name="QdPatternMeasure")
    invocation_start = int(time.time())
    load_start = list(os.getloadavg())
    extra_env = _common_env(arm, exchange_disk)

    record: dict[str, Any] = {
        "schema_version": 1,
        "suite": "drawing",
        "profile": PROFILE,
        "arm": arm,
        "mode": f"{target_w}x{target_h}x32",
        "rtc_epoch": RTC_EPOCH,
        "loadavg_start": load_start,
    }

    shutdown_done = False
    slot_run_dir: Path | None = None
    try:
        with GuestSession(
            system_disk.resolve(),
            run_dir / "ui",
            profile=PROFILE,
            clone_dest=clone_disk,
            extra_env=extra_env,
            native=native_nvram.launch_inputs("off"),
            foreground_qualified=True,
            admission_mode="shared",
            timeout=300,
            emulator_args=("--ether", "slirp", "--screen", f"win/{target_w}/{target_h}"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                emu_pid, lease_token = base.exact_lease_identity(
                    slot_run_dir, min_start=invocation_start, require_live=True
                )
                binary_path = Path(guest.lease_identity.binary).resolve()
                record["binary"] = str(binary_path)
                record["binary_sha256"] = file_sha256(binary_path)
                record["binary_build_id"] = base.build_identity_for(binary_path)
                record["exact_lease_identity"] = {"emu_pid": emu_pid, "token": lease_token}

                if not wait_for_desktop(guest.guard, 160.0):
                    raise RuntimeError("Finder desktop readiness was not observed within 160s")
                time.sleep(2.5)
                endpoint = rpc.socket_path_from_log(guest.log_text())
                if endpoint is None:
                    raise RuntimeError("C2.0 RPC endpoint missing from boot.log")
                record["mode_setup"] = base.ensure_guest_mode(endpoint, target_w, target_h)

                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=run_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )

                dl = time.monotonic() + 40.0
                while time.monotonic() < dl and "[DISK-CLASSIC] MOUNTED " not in guest.log_text():
                    time.sleep(0.3)
                if "[DISK-CLASSIC] MOUNTED " not in guest.log_text():
                    raise RuntimeError("TestOut exchange disk did not mount within 40s")

                finder.open_path(
                    driver,
                    ("TestOut",),
                    focus_desktop=True,
                    timeout=35.0,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                launch_off = len(guest.log_text())
                for attempt in range(2):
                    try:
                        finder.open_app(
                            driver,
                            "QdPatternMeasure",
                            parent_title="TestOut",
                            window_title="QD Pattern Ready",
                            timeout=40.0,
                        )
                        break
                    except finder.FinderOpenError:
                        if attempt == 1:
                            raise
                        driver.key("ret")
                        time.sleep(0.5)
                        driver.key("esc")
                        time.sleep(0.4)

                ready_m = None
                dl = time.monotonic() + 20.0
                while time.monotonic() < dl:
                    ready_m = QD_PAT_READY_RE.search(guest.log_text()[launch_off:])
                    if ready_m:
                        break
                    time.sleep(0.05)
                if ready_m is None:
                    raise RuntimeError("QdPatternMeasure did not emit 'QD Pattern Ready'")
                time.sleep(0.2)

                # Bracket ONLY the timed drawing workload ('g' -> 'QD Pattern Done').
                with rpc.RpcClient.connect(endpoint, timeout=5.0) as pclient:
                    stats_before = base.parse_rpc_stats(pclient.invoke_get_string(rpc.METHOD_GET_STATS))
                    phase_profile.request_and_wait(pclient, phase_profile.PROFILE_START, "active")
                    rusage_before = base.sample_pid_rusage(emu_pid)

                    phase_off = len(guest.log_text())
                    done_m = None
                    dl = time.monotonic() + 60.0
                    last_send = 0.0
                    while time.monotonic() < dl:
                        sl = guest.log_text()[phase_off:]
                        done_m = QD_PAT_DONE_RE.search(sl)
                        if done_m:
                            break
                        if time.monotonic() - last_send >= 2.0 and not QD_PAT_RUNNING_RE.search(sl):
                            driver.type_text("g", delay=0.02)
                            last_send = time.monotonic()
                        time.sleep(0.02)
                    if done_m is None or done_m.group(1) != "QD Pattern Done":
                        raise RuntimeError(f"QdPatternMeasure failed or timed out: {done_m}")

                    rusage_after = base.sample_pid_rusage(emu_pid)
                    phase_profile.request_and_wait(pclient, phase_profile.PROFILE_STOP, "frozen")
                    stats_after = base.parse_rpc_stats(pclient.invoke_get_string(rpc.METHOD_GET_STATS))

                record["phase_rusage"] = base.delta_rusage(rusage_before, rusage_after)
                record["phase_rpc_stats_delta"] = base.delta_rpc_stats(stats_before, stats_after)
                record["probe_ticks"] = {
                    "ready": int(ready_m.group(1)),
                    "done": int(done_m.group(2)),
                    "delta": int(done_m.group(2)) - int(ready_m.group(1)),
                }

                quit_off = len(guest.log_text())
                dl = time.monotonic() + 20.0
                last_q = 0.0
                while time.monotonic() < dl and not base.FINDER_RETURN_RE.search(guest.log_text()[quit_off:]):
                    if time.monotonic() - last_q >= 2.0:
                        driver.type_text("q", delay=0.02)
                        last_q = time.monotonic()
                    time.sleep(0.05)
                finder.close_to_desktop(driver, timeout=25.0)

                base.exact_lease_identity(slot_run_dir, min_start=invocation_start, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
                shutdown_done = True
                record["shutdown"] = shutdown
            finally:
                base._safe_copy_artifacts(guest, slot_run_dir, run_dir)
                if not shutdown_done:
                    base._terminate_own_slot_if_live(guest, invocation_start)
    finally:
        if not keep_clones:
            clone_disk.unlink(missing_ok=True)

    health = _verify_boot_health(
        arm=arm,
        run_dir=run_dir,
        binary_build_id=record["binary_build_id"],
        shutdown=record["shutdown"],
    )
    journal_text = base.read_testout_journal(
        exchange_disk, run_dir, journal_name="qd_pattern_measure.txt"
    )
    (run_dir / "qd_pattern_measure.txt").write_text(journal_text)
    if not keep_clones:
        exchange_disk.unlink(missing_ok=True)

    journal = qpm.parse_pattern_measure_journal(
        journal_text, expected_w=target_w, expected_h=target_h
    )
    startup_snap, phase_windows = qpm.extract_phase_windows(health["boot_log"])
    if arm in ("sheepstation_on", "sheepstation_fallback_hook"):
        if startup_snap is None or len(phase_windows) != 1:
            raise RuntimeError(
                f"{arm}: expected 1 startup-subtracted phase window, got {len(phase_windows)}"
            )

    record.update(
        {
            "loadavg_end": list(os.getloadavg()),
            "boot_sig": health["boot_sig"],
            "vm_policy": health["vm_policy"],
            "dserr": health["dserr"],
            "fastpath": health["fastpath"],
            "qd2d": health["qd2d"],
            "adapter_witness": health["adapter_witness"],
            "clean_shutdown": health["clean_shutdown"],
            "shutdown_verdict": health["shutdown_verdict"],
            "verdict_line": health["verdict_line"],
            "journal": journal,
            "startup_pattern_snapshot": startup_snap,
            "interaction_pattern_delta": phase_windows[0] if phase_windows else None,
        }
    )
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
    print(f"[drawing] {health['verdict_line']} phase_ri={record['phase_rusage']['ri_instructions']:,}", flush=True)
    return record


def run_finder_arm(
    *,
    arm: str,
    system_disk: Path,
    run_dir: Path,
    repeats: int = 3,
    target_w: int = 640,
    target_h: int = 480,
    keep_clones: bool = False,
) -> dict[str, Any]:
    """Repeat a fixed Finder interaction cycle N times, separating startup cleanly."""
    run_dir = run_dir.resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    clone_disk = run_dir / "system.dsk"
    invocation_start = int(time.time())
    load_start = list(os.getloadavg())
    extra_env = _common_env(arm, None)

    record: dict[str, Any] = {
        "schema_version": 1,
        "suite": "finder",
        "profile": PROFILE,
        "arm": arm,
        "mode": f"{target_w}x{target_h}x32",
        "repeats": repeats,
        "rtc_epoch": RTC_EPOCH,
        "loadavg_start": load_start,
    }

    shutdown_done = False
    slot_run_dir: Path | None = None
    repeat_metrics: list[dict[str, Any]] = []
    try:
        with GuestSession(
            system_disk.resolve(),
            run_dir / "ui",
            profile=PROFILE,
            clone_dest=clone_disk,
            extra_env=extra_env,
            native=native_nvram.launch_inputs("off"),
            foreground_qualified=True,
            admission_mode="shared",
            timeout=360,
            emulator_args=("--ether", "slirp", "--screen", f"win/{target_w}/{target_h}"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                emu_pid, lease_token = base.exact_lease_identity(
                    slot_run_dir, min_start=invocation_start, require_live=True
                )
                binary_path = Path(guest.lease_identity.binary).resolve()
                record["binary"] = str(binary_path)
                record["binary_sha256"] = file_sha256(binary_path)
                record["binary_build_id"] = base.build_identity_for(binary_path)
                record["exact_lease_identity"] = {"emu_pid": emu_pid, "token": lease_token}

                if not wait_for_desktop(guest.guard, 160.0):
                    raise RuntimeError("Finder desktop readiness was not observed within 160s")
                time.sleep(3.0)
                endpoint = rpc.socket_path_from_log(guest.log_text())
                if endpoint is None:
                    raise RuntimeError("C2.0 RPC endpoint missing from boot.log")
                record["mode_setup"] = base.ensure_guest_mode(endpoint, target_w, target_h)

                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=run_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )
                # Ensure desktop is settled with no stale windows before startup snapshot.
                finder.close_to_desktop(driver, timeout=20.0)
                time.sleep(1.0)

                for rep in range(1, repeats + 1):
                    rep_dir = run_dir / f"rep-{rep:02d}"
                    rep_dir.mkdir(exist_ok=True)
                    with rpc.RpcClient.connect(endpoint, timeout=5.0) as pclient:
                        stats_b = base.parse_rpc_stats(pclient.invoke_get_string(rpc.METHOD_GET_STATS))
                        phase_profile.request_and_wait(pclient, phase_profile.PROFILE_START, "active")
                        ru_b = base.sample_pid_rusage(emu_pid)

                        fw = base.run_finder_workload(driver, console, rep_dir, target_w, target_h)

                        ru_a = base.sample_pid_rusage(emu_pid)
                        phase_profile.request_and_wait(pclient, phase_profile.PROFILE_STOP, "frozen")
                        stats_a = base.parse_rpc_stats(pclient.invoke_get_string(rpc.METHOD_GET_STATS))

                    repeat_metrics.append(
                        {
                            "repeat": rep,
                            "rusage": base.delta_rusage(ru_b, ru_a),
                            "rpc_stats_delta": base.delta_rpc_stats(stats_b, stats_a),
                            "finder_workload": fw,
                        }
                    )
                    time.sleep(0.5)

                base.exact_lease_identity(slot_run_dir, min_start=invocation_start, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
                shutdown_done = True
                record["shutdown"] = shutdown
            finally:
                base._safe_copy_artifacts(guest, slot_run_dir, run_dir)
                if not shutdown_done:
                    base._terminate_own_slot_if_live(guest, invocation_start)
    finally:
        if not keep_clones:
            clone_disk.unlink(missing_ok=True)

    health = _verify_boot_health(
        arm=arm,
        run_dir=run_dir,
        binary_build_id=record["binary_build_id"],
        shutdown=record["shutdown"],
    )
    startup_snap, phase_windows = qpm.extract_phase_windows(health["boot_log"])
    if arm == "sheepstation_on":
        if startup_snap is None or len(phase_windows) != repeats:
            raise RuntimeError(
                f"finder {arm}: expected {repeats} phase windows, got {len(phase_windows)}"
            )
        for rep_rec, win in zip(repeat_metrics, phase_windows):
            rep_rec["pattern_delta"] = win
        pattern_agg = qpm.aggregate_pattern_deltas(phase_windows)
    else:
        pattern_agg = None

    ri_vals = [float(r["rusage"]["ri_instructions"]) for r in repeat_metrics]
    cpu_vals = [float(r["rusage"]["ri_cpu_s"]) for r in repeat_metrics]
    wall_vals = [float(r["rusage"]["wall_s"]) for r in repeat_metrics]

    record.update(
        {
            "loadavg_end": list(os.getloadavg()),
            "boot_sig": health["boot_sig"],
            "vm_policy": health["vm_policy"],
            "dserr": health["dserr"],
            "fastpath": health["fastpath"],
            "qd2d": health["qd2d"],
            "adapter_witness": health["adapter_witness"],
            "clean_shutdown": health["clean_shutdown"],
            "shutdown_verdict": health["shutdown_verdict"],
            "verdict_line": health["verdict_line"],
            "startup_pattern_snapshot": startup_snap,
            "repeat_metrics": repeat_metrics,
            "rusage_summary": {
                "ri_instructions": qpm.summarize_spread(ri_vals),
                "ri_cpu_s": qpm.summarize_spread(cpu_vals),
                "wall_s": qpm.summarize_spread(wall_vals),
            },
            "pattern_aggregate": pattern_agg,
        }
    )
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
    print(
        f"[finder] {health['verdict_line']} med_ri={record['rusage_summary']['ri_instructions']['median']:,.0f}",
        flush=True,
    )
    return record


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--suite", choices=("drawing", "finder", "all"), default="all")
    ap.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    ap.add_argument("--probe-bin", type=Path, default=DEFAULT_PROBE_BIN)
    ap.add_argument("--artifacts-dir", type=Path, required=True)
    ap.add_argument("--finder-repeats", type=int, default=3)
    ap.add_argument("--mode", default="640x480")
    ap.add_argument("--keep-clones", action="store_true")
    args = ap.parse_args()

    w, h = (int(x) for x in args.mode.split("x"))
    out = args.artifacts_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)

    summary: dict[str, Any] = {
        "schema_version": 1,
        "profile": PROFILE,
        "rtc_epoch": RTC_EPOCH,
        "mode": f"{w}x{h}x32",
        "suite": args.suite,
    }

    if args.suite in ("drawing", "all"):
        d_off = run_drawing_arm(
            arm="sheepstation_off",
            system_disk=args.system,
            probe_bin=args.probe_bin,
            run_dir=out / "drawing-sheepstation-off",
            target_w=w,
            target_h=h,
            keep_clones=args.keep_clones,
        )
        d_on = run_drawing_arm(
            arm="sheepstation_on",
            system_disk=args.system,
            probe_bin=args.probe_bin,
            run_dir=out / "drawing-sheepstation-on",
            target_w=w,
            target_h=h,
            keep_clones=args.keep_clones,
        )
        d_fb = run_drawing_arm(
            arm="sheepstation_fallback_hook",
            system_disk=args.system,
            probe_bin=args.probe_bin,
            run_dir=out / "drawing-sheepstation-fallback-hook",
            target_w=w,
            target_h=h,
            keep_clones=args.keep_clones,
        )
        cost = qpm.analyze_host_vs_guest_cost(
            off_journal=d_off["journal"],
            on_journal=d_on["journal"],
            on_phase_delta=d_on["interaction_pattern_delta"],
            fallback_hook_journal=d_fb["journal"],
        )
        summary["drawing"] = {
            "arms": {"off": d_off, "on": d_on, "fallback_hook": d_fb},
            "host_vs_guest_cost": cost,
            "pixel_parity_verified": True,
        }

    if args.suite in ("finder", "all"):
        f_on = run_finder_arm(
            arm="sheepstation_on",
            system_disk=args.system,
            run_dir=out / "finder-sheepstation-on",
            repeats=args.finder_repeats,
            target_w=w,
            target_h=h,
            keep_clones=args.keep_clones,
        )
        f_off = run_finder_arm(
            arm="sheepstation_off",
            system_disk=args.system,
            run_dir=out / "finder-sheepstation-off",
            repeats=args.finder_repeats,
            target_w=w,
            target_h=h,
            keep_clones=args.keep_clones,
        )
        summary["finder"] = {"arms": {"on": f_on, "off": f_off}}

    if args.suite == "all":
        summary["recommendation"] = qpm.recommend_prototype_decision(
            finder_agg=summary["finder"]["arms"]["on"]["pattern_aggregate"],
            drawing_cost=summary["drawing"]["host_vs_guest_cost"],
        )

    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    print(f"Wrote measurement summary to {out / 'summary.json'}", flush=True)
    if "recommendation" in summary:
        print(
            f"RECOMMENDATION: {summary['recommendation']['decision']} -- "
            f"{summary['recommendation']['rationale']}",
            flush=True,
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
