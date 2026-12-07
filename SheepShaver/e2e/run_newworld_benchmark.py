#!/usr/bin/env python3
"""Dedicated NewWorld Speedometer benchmark (issue #484).

The runner derives one disposable ATA image by grafting the existing private
Speedometer HFS volume onto the canonical locked 9.2.1 boot image, launches it
through the slot protocol, and drives the guest exclusively through VNC and
UIDUMP.  No source media is modified.
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import uuid
from pathlib import Path

from sse2e import (
    bench_export, config, drive, fast_path, guest_clock, harness, newworld, phase_profile, rpc,
    scenario, session, uidump, vm_policy,
)
from sse2e.vnc import Vnc
from sse2e.session import (
    APM_TOOL,
    DEFAULT_SLOT_CRASH_REPORT_WAIT_S,
    EMULATOR,
    ENV_NAME_RE,
    HEARTBEAT_QUIET_ENV,
    LEASE_EXIT_STATUS_RE,
    LEGACY_BENCH,
    LeaseBoundClient,
    LifecycleLeaseError,
    LifecycleLeaseExited,
    LifecycleLeaseGuard,
    LifecycleLeaseNotPublished,
    REPO,
    REQUIRE_HEARTBEAT_QUIET_ENV,
    SHEEP,
    SLOT_EXIT_LINE_RE,
    SLOT_TEARDOWN_MARGIN_S,
    SlotRunner,
    UNSET_TREATMENT_VALUE,
    build_media,
    classify_lease_refusal,
    file_sha256,
    format_slot_outcome,
    git_revision,
    resolve_sheep_asset,
    slot_teardown_settle_s,
    stop_unbound_relay,
    treatment_from_environment,
    validate_launch_provenance,
    wait_for_lifecycle_lease,
    wait_for_port,
)


HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
PROFILE = "newworld-e2e"
APP_VOLUME = "MacEmu test system"
APP_NAME = "Speedometer 4.02"
APP_DESKTOP_POINT = (368, 225)


def launch_speedometer(runner: SlotRunner, vnc: Vnc, dump_dir: Path,
                       artifacts: Path) -> None:
    """Open the writable apps volume and launch its root-level Speedometer."""
    for _ in range(2):
        vnc.key("super-w")
        time.sleep(0.5)
    vnc.type_text(APP_VOLUME, delay=0.08)
    vnc.key("super-o")
    time.sleep(2.0)
    snap = runner.action(lambda: uidump.snapshot(dump_dir, timeout=10.0))
    (artifacts / "apps-volume.txt").write_text(snap.render() + "\n")
    vnc.capture(str(artifacts / "apps-volume.png"))
    print(snap.render(), flush=True)
    # This HFS volume's Desktop Folder is projected onto the global Finder
    # desktop, as proved by the live root-window frame.  Close the root window
    # and double-click the app at its preserved Finder-info location.  Using
    # the catalog's desktop placement avoids Finder's unreliable icon-view
    # type-selection (which retained the prior selection in the first probe).
    front = snap.front_window()
    if front is None or front.title != APP_VOLUME:
        raise RuntimeError(f"Finder did not open {APP_VOLUME!r} (front={front})")
    vnc.key("super-w")
    time.sleep(0.8)
    vnc.type_text("Speedometer", delay=0.08)
    vnc.key("super-o")
    if not scenario._await_app(runner, "Speedometer", 45.0):
        raise RuntimeError("Finder did not launch Speedometer from the writable apps volume")


def _single_run() -> int:
    artifacts = HERE / "artifacts" / f"newworld-benchmark-{time.strftime('%Y%m%d-%H%M%S')}"
    artifacts.mkdir(parents=True)
    dump_dir = artifacts / "ui"
    dump_dir.mkdir()
    work = Path(tempfile.mkdtemp(prefix="ns-newworld-benchmark-"))
    media = work / "newworld-speedometer.dsk"
    runner: SlotRunner | None = None
    vnc: Vnc | None = None
    profile_client: rpc.RpcClient | None = None
    profile_active = False
    host_sample: phase_profile.HostSample | None = None
    profile_error = ""
    profile_evidence: dict[str, object] = {}
    start_stats: dict[str, str] = {}
    try:
        boot, bench = build_media(media)
        if not bench_export.seed_text_file(
                str(media), folder="Desktop Folder", name="e2e-report",
                text=bench_export.REPORT_SENTINEL + "\n", partition=2):
            raise RuntimeError("could not seed the Standard File report target on HFS partition 2")
        print(f"derived media: boot={boot} benchmark={bench} output={media}", flush=True)
        slot = int(os.environ.get("NS_E2E_SLOT", "3"))
        runner = SlotRunner(media, dump_dir, slot, measured=True)
        runner.start()
        if not drive._await_ready(runner, 130.0):
            raise RuntimeError("NewWorld boot did not reach settled Finder")
        port = runner.vnc_port()
        if port <= 0 or not wait_for_port(port):
            raise RuntimeError("settled Finder did not expose its VNC listener")
        vnc = runner.guarded_client(runner.action(lambda: Vnc(port=port)))
        launch_speedometer(runner, vnc, dump_dir, artifacts)

        if scenario._drive_until(
                runner, vnc, "enter", lambda event: "Speedometer" in event.app and not event.modal,
                "splash->main", timeout=45.0, resend=3.0) is None:
            raise RuntimeError("Speedometer splash did not reach its main window")
        vnc.key("esc")
        time.sleep(0.5)
        if scenario._drive_until(
                runner, vnc, "super-a", lambda event: event.modal,
                "choose-disk dialog", timeout=20.0, resend=4.0) is None:
            raise RuntimeError("Speedometer did not open its choose-disk dialog")
        snap = runner.action(lambda: uidump.snapshot(dump_dir, timeout=10.0))
        (artifacts / "choose-disk.txt").write_text(snap.render() + "\n")
        (artifacts / "choose-disk.json").write_text(
            json.dumps(snap.raw, indent=2, sort_keys=True) + "\n")
        vnc.capture(str(artifacts / "choose-disk.png"))
        print(snap.render(), flush=True)

        # The dialog's observed ordering is locked boot volume first, writable
        # benchmark volume second.  Select the writable disk before running the
        # disk subtests and before saving the report.
        phase_requested = os.environ.get("NS_E2E_PHASE_PROFILE") == "1"
        if phase_requested:
            try:
                endpoint = rpc.socket_path_from_log(runner.log_text())
                if endpoint is None:
                    raise RuntimeError("boot log omitted the exact RPC endpoint")
                profile_client = runner.guarded_client(
                    runner.action(lambda: rpc.RpcClient.connect(endpoint)))
                start_stats = phase_profile.request_and_wait(
                    profile_client, phase_profile.PROFILE_START, "active")
                profile_active = True
                profile_evidence["start_stats"] = start_stats
                profile_evidence["phase_started_monotonic"] = time.monotonic()

                sample_seconds = int(os.environ.get("NS_E2E_HOST_SAMPLE_SECONDS", "0"))
                if sample_seconds:
                    if runner.run_dir is None:
                        raise RuntimeError("slot run omitted launch provenance before sampling")
                    launch = runner.launch_metadata()
                    binary, metadata = validate_launch_provenance(launch)
                    pid = runner._emulator_pid()
                    process_command = phase_profile.validate_emulator_pid(pid, binary)
                    host_sample = phase_profile.HostSample.start(
                        pid, sample_seconds, artifacts / "host-sample.txt")
                    profile_evidence.update({
                        "sample_pid": pid,
                        "sample_process_command": process_command,
                        "sample_command": host_sample.command,
                        "binary": str(binary),
                        "binary_sha256": metadata["binary_sha256"],
                        "git_revision": metadata["git_revision"],
                    })
            except LifecycleLeaseError:
                raise
            except Exception as exc:
                profile_error = f"profile START was inconclusive: {exc}"

        since = scenario._nlines(runner)
        vnc.key("down")
        time.sleep(0.4)
        vnc.key("enter")
        duration_s = scenario._await_since(
            runner, since, lambda event: "All Done" in event.title,
            scenario.BENCH_DONE_TIMEOUT, "benchmark")
        if duration_s is None:
            raise RuntimeError("full Speedometer suite did not reach All Done")
        if phase_requested:
            profile_evidence["all_done_monotonic"] = time.monotonic()
            if host_sample is not None:
                try:
                    if host_sample.process.poll() is None:
                        raise RuntimeError("host sample did not finish before All Done")
                    host_sample.finish(timeout=0.1)
                    profile_evidence["sample_started_monotonic"] = host_sample.started_monotonic
                    profile_evidence["sample_ended_monotonic"] = host_sample.ended_monotonic
                except Exception as exc:
                    profile_error = profile_error or f"host sample was inconclusive: {exc}"
                    host_sample.terminate()
            if profile_active and profile_client is not None:
                try:
                    stop_stats = phase_profile.request_and_wait(
                        profile_client, phase_profile.PROFILE_STOP, "frozen")
                    profile_active = False
                    profile_evidence["phase_stopped_monotonic"] = time.monotonic()
                    profile_evidence["stop_stats"] = stop_stats
                    start_generation = start_stats.get("cache_generation")
                    stop_generation = stop_stats.get("cache_generation")
                    if start_generation != stop_generation:
                        raise RuntimeError(
                            f"JIT cache generation changed {start_generation}->{stop_generation}")
                    parsed_profile = json.loads(phase_profile.read_frozen_profile(profile_client))
                    if parsed_profile.get("state") != "frozen":
                        raise RuntimeError("phase profile getter did not return a frozen snapshot")
                    (artifacts / "jit-phase-profile.json").write_text(
                        json.dumps(parsed_profile, indent=2, sort_keys=True) + "\n")
                except LifecycleLeaseError:
                    raise
                except Exception as exc:
                    profile_error = profile_error or f"profile STOP was inconclusive: {exc}"
            profile_evidence["verdict"] = "INCONCLUSIVE" if profile_error else "QUALIFIED"
            profile_evidence["reason"] = profile_error
            (artifacts / "profile-provenance.json").write_text(
                json.dumps(profile_evidence, indent=2, sort_keys=True) + "\n")
        score_log = "\n".join(runner.log_text().splitlines()[since:])
        clock = guest_clock.qualify(
            score_log, require_guest_owner=True, require_timescale_one=True,
            config_text=runner.log_text())
        (artifacts / "guest-clock.json").write_text(
            json.dumps(clock.to_dict(), indent=2, sort_keys=True) + "\n")
        if not clock.valid:
            raise RuntimeError(f"score interval guest clock is not comparable: {clock.reason}")
        time.sleep(1.0)
        result_image = artifacts / "benchmark-result.png"
        vnc.capture(str(result_image))
        vnc.key("enter")
        time.sleep(1.5)
        if not scenario._save_text_report(
                runner, vnc, dump_dir=str(dump_dir), select_existing=True):
            raise RuntimeError("Speedometer text report was not committed")
        if not scenario._quit_to_finder(runner, vnc, dump_dir=str(dump_dir)):
            raise RuntimeError("Speedometer did not return to a stable Finder")
        vnc.close()
        vnc = None
        runner.request_shutdown()
        code = runner.wait(90.0)
        text = runner.log_text()
        if code != 0 or not drive.clean_shutdown(code, text):
            raise RuntimeError(f"probe lifecycle was not clean (exit={code})")
        if "BOOT-VERDICT: PASS" not in runner.wrapper_text():
            raise RuntimeError("slot wrapper did not issue BOOT-VERDICT: PASS")

        # The grafted Speedometer volume is the second HFS partition in the APM.
        # Parse and archive with the exact same report parser/score columns as
        # OldWorld, but keep a separate history root so unlike machine profiles
        # can never be silently compared as one longitudinal series.
        raw = bench_export.extract_report(str(media), name="e2e-report", partition=2)
        if raw is None:
            files = bench_export.list_files(str(media), partition=2)
            raise RuntimeError(f"saved report was not extractable from HFS partition 2: {files}")
        report = bench_export.parse_report(raw)
        missing_scores = [name for name in bench_export.REQUIRED_SCORES
                          if name not in report.scores]
        if bench_export.REPORT_SENTINEL in raw or missing_scores:
            raise RuntimeError(
                "guest did not replace the sentinel with the comparable Speedometer scores: "
                + ", ".join(missing_scores))
        history_root = HERE / "artifacts" / "newworld-benchmark-history"
        stamp = time.strftime("%Y-%m-%dT%H-%M-%S")
        if runner.run_dir is None:
            raise RuntimeError("slot run omitted its launch provenance directory")
        launch = runner.launch_metadata()
        binary, metadata = validate_launch_provenance(launch)
        archived = bench_export.archive_run(
            report=report, raw_text=raw, png=result_image,
            history_root=history_root, timestamp=stamp, duration_s=duration_s,
            jit_blocks="", guest_clock=clock.to_dict(),
            metadata=metadata)
        observed = {
            prefix: next((line for line in text.splitlines() if line.startswith(prefix)), "")
            for prefix in ("[MACHINE]", "CONFIG-FP:", "[SYSV]")
        }
        (archived / "provenance.json").write_text(json.dumps({
            "machine": "newworld", "profile": PROFILE, "guest_system": "9.2.1",
            "boot_media": str(boot), "benchmark_media": str(bench),
            "benchmark_hfs_partition": 2, "slot": slot, "observed": observed,
            "bootLogReceipts": fast_path.receipts(text, runner="newworld-benchmark"),
            "experiment": metadata, "binary": str(binary), "launch": launch,
        }, indent=2, sort_keys=True) + "\n")
        runner.copy_artifacts(artifacts)
        runner.copy_artifacts(archived)
        for name in ("jit-phase-profile.json", "profile-provenance.json", "host-sample.txt"):
            source = artifacts / name
            if source.exists():
                shutil.copy2(source, archived / name)
        print(bench_export.format_delta(history_root / "history.csv"))
        print(f"PASS: comparable NewWorld Speedometer result archived at {history_root / stamp}")
        if profile_error:
            print(f"INCONCLUSIVE: {profile_error}")
            return 4
        return 0
    except LifecycleLeaseError as exc:
        # #1879: only our own proven guest exit becomes a FAIL; identity loss
        # stays FATAL-HARNESS.  See classify_lease_refusal for the limits.
        record = classify_lease_refusal(runner, exc)
        guest_exit = record["verdict"] == "FAIL"
        receipt = artifacts / ("guest-exit.json" if guest_exit else "refusal.json")
        try:
            with tempfile.TemporaryDirectory(dir=artifacts, prefix=f".{receipt.stem}-") as staging:
                pending = Path(staging) / receipt.name
                pending.write_text(json.dumps(record, indent=2) + "\n")
                pending.replace(receipt)
        except OSError as write_error:
            print(f"could not publish benchmark receipt {receipt}: {write_error}",
                  file=sys.stderr, flush=True)
        if guest_exit:
            print(f"FAIL: {record['reason']} "
                  f"({format_slot_outcome(record['slot_outcome'])})", flush=True)
            return 1
        print(f"FATAL-HARNESS: lease refusal: {exc}", flush=True)
        return 4
    except Exception as exc:
        print(f"FAIL: {exc}", flush=True)
        return 1
    finally:
        if vnc is not None:
            try:
                vnc.close()
            except Exception:
                pass
        if host_sample is not None:
            host_sample.terminate()
        if profile_active and profile_client is not None:
            try:
                phase_profile.request_and_wait(
                    profile_client, phase_profile.PROFILE_STOP, "frozen", timeout=1.0)
            except Exception:
                pass
        if profile_client is not None:
            profile_client.close()
        drive.reactor_shutdown()
        if runner is not None:
            runner.terminate()
        if runner is None or not runner.is_running():
            shutil.rmtree(work, ignore_errors=True)
        else:
            print(f"retained media for bounded wrapper cleanup: {work}", flush=True)


def ab_schedule(runs_per_arm: int) -> tuple[str, ...]:
    """Counterbalance order while preserving the proven three-run ABBAAB shape."""
    if runs_per_arm < 1:
        raise ValueError("runs per arm must be at least one")
    schedule: list[str] = []
    for pair in range(runs_per_arm):
        schedule.extend(("A", "B") if pair % 2 == 0 else ("B", "A"))
    return tuple(schedule)


def _run_ab(runs_per_arm: int) -> int:
    """Run a generic, same-binary two-arm Speedometer experiment."""
    treatment_env = os.environ.get("NS_E2E_AB_ENV", "")
    value_a = os.environ.get("NS_E2E_AB_A", "")
    value_b = os.environ.get("NS_E2E_AB_B", "")
    experiment_id = (os.environ.get("NS_E2E_EXPERIMENT_ID", "") or
                     f"ab-{time.strftime('%Y%m%d-%H%M%S')}")
    if not ENV_NAME_RE.fullmatch(treatment_env):
        print(f"FAIL: invalid AB_ENV environment name: {treatment_env!r}")
        return 2
    if (not value_a or not value_b or value_a == value_b or
            any(char.isspace() for char in value_a + value_b)):
        print("FAIL: AB_A and AB_B must be distinct, non-empty values without whitespace")
        return 2
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", experiment_id):
        print(f"FAIL: unsafe EXPERIMENT_ID: {experiment_id!r}")
        return 2

    binary = EMULATOR.resolve()
    if not binary.is_file():
        print(f"FAIL: benchmark binary is absent: {binary}")
        return 2
    expected_binary_sha = file_sha256(binary)
    expected_revision = git_revision()
    experiment_dir = HERE / "artifacts" / f"newworld-ab-{experiment_id}"
    if experiment_dir.exists():
        print(f"FAIL: experiment artifact directory already exists: {experiment_dir}")
        return 2
    experiment_dir.mkdir(parents=True)
    history = HERE / "artifacts" / "newworld-benchmark-history" / "history.csv"
    values = {"A": value_a, "B": value_b}
    rows_by_arm: dict[str, list[dict]] = {"A": [], "B": []}
    run_records: list[dict] = []
    schedule = ab_schedule(runs_per_arm)
    failure = ""

    for index, arm in enumerate(schedule, 1):
        if file_sha256(binary) != expected_binary_sha:
            failure = f"benchmark binary changed before run {index}"
            break
        if git_revision() != expected_revision:
            failure = f"repository revision changed before run {index}"
            break
        before = len(bench_export.read_history(history))
        child_env = dict(
            os.environ,
            NS_E2E_RUNS="1",
            NS_E2E_AB="0",
            NS_E2E_EXPERIMENT_ID=experiment_id,
            NS_E2E_ARM=arm,
            NS_E2E_TREATMENT_ENV=treatment_env,
            NS_E2E_TREATMENT_VALUE=values[arm],
            NS_E2E_EXPECTED_BINARY_SHA256=expected_binary_sha,
            NS_E2E_EXPECTED_GIT_REVISION=expected_revision,
        )
        if values[arm] == UNSET_TREATMENT_VALUE:
            child_env.pop(treatment_env, None)
        print(f"\n=== NewWorld A/B {index}/{len(schedule)} "
              f"arm={arm} {treatment_env}={values[arm]} ===", flush=True)
        code = subprocess.run(
            [sys.executable, str(Path(__file__).resolve())], env=child_env).returncode
        rows = bench_export.read_history(history)
        appended = rows[before:]
        error = ""
        if code != 0:
            error = f"child exit {code}"
        elif len(appended) != 1:
            error = f"expected one history row, got {len(appended)}"
        elif file_sha256(binary) != expected_binary_sha:
            error = "benchmark binary changed during the child run"
        elif git_revision() != expected_revision:
            error = "repository revision changed during the child run"
        else:
            row = appended[0]
            expected = {
                "experiment_id": experiment_id,
                "arm": arm,
                "treatment_env": treatment_env,
                "treatment_value": values[arm],
                "binary_sha256": expected_binary_sha,
                "git_revision": expected_revision,
            }
            if any(row.get(name) != value for name, value in expected.items()):
                error = "history provenance did not match the scheduled treatment"
            else:
                rows_by_arm[arm].append(row)
        run_records.append({
            "index": index, "arm": arm, "treatment_value": values[arm],
            "exit_code": code, "error": error,
            "row": appended[0] if len(appended) == 1 else None,
        })
        if error:
            failure = f"run {index} arm {arm}: {error}"
            break

    measured_metrics = ("cpu", "graphics", "disk", "math", "duration_s")
    arm_summaries = {
        arm: bench_export.summarize(rows, metrics=measured_metrics)
        for arm, rows in rows_by_arm.items()
    }
    comparisons: dict[str, dict[str, float]] = {}
    for metric in measured_metrics:
        a_metric = arm_summaries["A"].get(metric)
        b_metric = arm_summaries["B"].get(metric)
        if a_metric and b_metric and a_metric["median"]:
            comparisons[metric] = {
                "a_median": a_metric["median"],
                "b_median": b_metric["median"],
                "b_delta_pct": ((b_metric["median"] - a_metric["median"]) /
                                a_metric["median"] * 100.0),
            }
    complete = (not failure and
                all(len(rows_by_arm[arm]) == runs_per_arm for arm in rows_by_arm))
    summary = {
        "schema_version": 1,
        "experiment_id": experiment_id,
        "treatment_env": treatment_env,
        "values": values,
        "binary": str(binary),
        "binary_sha256": expected_binary_sha,
        "git_revision": expected_revision,
        "schedule": list(schedule),
        "runs_per_arm": runs_per_arm,
        "runs": run_records,
        "arms": arm_summaries,
        "comparisons": comparisons,
        "complete": complete,
        "failure": failure,
    }
    summary_path = experiment_dir / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    for arm in ("A", "B"):
        print("\n" + bench_export.format_summary(
            arm_summaries[arm], label=f"arm {arm} {len(rows_by_arm[arm])} runs"))
    if comparisons:
        print("\nArm B versus arm A medians:")
        for metric, values_for_metric in comparisons.items():
            print(f"  {metric:<10} {values_for_metric['a_median']:.3f} -> "
                  f"{values_for_metric['b_median']:.3f} "
                  f"({values_for_metric['b_delta_pct']:+.1f}%)")
    if failure:
        print(f"\nFAIL: {failure}")
    print(f"\nexperiment summary: {summary_path}")
    return 0 if complete else 1


def main() -> int:
    """Run one cycle, or re-exec for a less-noisy multi-run batch."""
    runs = max(1, int(os.environ.get("NS_E2E_RUNS", "1")))
    if os.environ.get("NS_E2E_AB") == "1":
        return _run_ab(runs)
    if runs == 1:
        return _single_run()
    history = HERE / "artifacts" / "newworld-benchmark-history" / "history.csv"
    before = len(bench_export.read_history(history))
    child_env = dict(os.environ, NS_E2E_RUNS="1")
    failures = 0
    for index in range(runs):
        print(f"\n=== NewWorld benchmark run {index + 1}/{runs} ===", flush=True)
        code = subprocess.run([sys.executable, str(Path(__file__).resolve())], env=child_env).returncode
        failures += int(code != 0)
    rows = bench_export.read_history(history)[before:]
    if len(rows) > 1:
        print("\n" + bench_export.format_summary(
            bench_export.summarize(rows), label=f"NewWorld {len(rows)} runs"))
    else:
        print(f"\n(only {len(rows)} run(s) produced comparable scores — no batch summary)")
    return 0 if failures == 0 else 1


__all__ = [
    "APM_TOOL",
    "DEFAULT_SLOT_CRASH_REPORT_WAIT_S",
    "EMULATOR",
    "ENV_NAME_RE",
    "HEARTBEAT_QUIET_ENV",
    "LEASE_EXIT_STATUS_RE",
    "LEGACY_BENCH",
    "LeaseBoundClient",
    "LifecycleLeaseError",
    "LifecycleLeaseExited",
    "LifecycleLeaseGuard",
    "LifecycleLeaseNotPublished",
    "REPO",
    "REQUIRE_HEARTBEAT_QUIET_ENV",
    "SHEEP",
    "SLOT_EXIT_LINE_RE",
    "SLOT_TEARDOWN_MARGIN_S",
    "SlotRunner",
    "UNSET_TREATMENT_VALUE",
    "build_media",
    "classify_lease_refusal",
    "config",
    "file_sha256",
    "format_slot_outcome",
    "git_revision",
    "hashlib",
    "launch_speedometer",
    "main",
    "newworld",
    "resolve_sheep_asset",
    "signal",
    "slot_teardown_settle_s",
    "socket",
    "stop_unbound_relay",
    "threading",
    "treatment_from_environment",
    "uuid",
    "validate_launch_provenance",
    "vm_policy",
    "wait_for_lifecycle_lease",
    "wait_for_port",
]

session.install_shim_module(__name__, session, frozenset({
    "APM_TOOL",
    "DEFAULT_SLOT_CRASH_REPORT_WAIT_S",
    "EMULATOR",
    "ENV_NAME_RE",
    "HEARTBEAT_QUIET_ENV",
    "LEASE_EXIT_STATUS_RE",
    "LEGACY_BENCH",
    "LeaseBoundClient",
    "LifecycleLeaseError",
    "LifecycleLeaseExited",
    "LifecycleLeaseGuard",
    "LifecycleLeaseNotPublished",
    "REPO",
    "REQUIRE_HEARTBEAT_QUIET_ENV",
    "SHEEP",
    "SLOT_EXIT_LINE_RE",
    "SLOT_TEARDOWN_MARGIN_S",
    "SlotRunner",
    "UNSET_TREATMENT_VALUE",
    "build_media",
    "classify_lease_refusal",
    "file_sha256",
    "format_slot_outcome",
    "git_revision",
    "resolve_sheep_asset",
    "slot_teardown_settle_s",
    "stop_unbound_relay",
    "treatment_from_environment",
    "validate_launch_provenance",
    "wait_for_lifecycle_lease",
    "wait_for_port",
}))


if __name__ == "__main__":
    harness.hard_exit(main())
