#!/usr/bin/env python3
"""Counterbalanced Photoshop filter A/B with exact lifecycle provenance."""

from __future__ import annotations

import json
import os
from pathlib import Path
import sys
import time

from run_newworld import HostExclusiveLease, timing_observer_conflicts
from run_newworld_benchmark import (
    EMULATOR, UNSET_TREATMENT_VALUE, ab_schedule, file_sha256, git_revision,
)
from run_newworld_workload import _host_contention_snapshot
from run_photoshop_smoke import (
    BRIDGE_COUNTS_ENV, DEFAULT_DISK, FILTER_BRIDGE_CENSUS_ENV, LEGACY_DIRTY_DISK,
)
from workload_ab import (
    ENV_NAME, READY_CPU_ENV, SAFE_ID, WORK_AB_ENV,
    apply_host_exclusive_evidence, apply_work_ab_qualification,
    call_contention_snapshot, contention_snapshot_qualified,
    extract_child_work_counts, is_work_ab_enabled,
    run_host_exclusive_batch, run_owned_child, run_shared_work_batch,
    summarize, valid_experiment, verified_heartbeat_quiet,
    work_ab_treatment_conflict,
)


HERE = Path(__file__).resolve().parent
FIXTURE_SHA256 = "805752c1eda8c39b1c19a239e43e88829243908c9f830f1077d0edca3b6d2100"

_summary = summarize


def _paired_comparison(records: list[dict[str, object]], metric) -> dict[str, object]:
    """Compare counterbalanced arms for one exact child-result metric."""
    pair_deltas: list[float] = []
    by_arm_values: dict[str, list[float]] = {"A": [], "B": []}
    for record in records:
        by_arm_values[str(record["arm"])].append(float(metric(record)))
    for left, right in zip(records[0::2], records[1::2]):
        by_arm = {str(left["arm"]): left, str(right["arm"]): right}
        if set(by_arm) != {"A", "B"}:
            continue
        a = float(metric(by_arm["A"]))
        b = float(metric(by_arm["B"]))
        pair_deltas.append((b - a) / a * 100.0)
    arms = {arm: _summary(values) for arm, values in by_arm_values.items()}
    comparison: dict[str, object] = {"pair_deltas_pct": pair_deltas}
    if arms["A"] and arms["B"]:
        a_median = float(arms["A"]["median"])
        b_median = float(arms["B"]["median"])
        comparison.update({
            "a_median_s": a_median,
            "b_median_s": b_median,
            "b_delta_pct": (b_median - a_median) / a_median * 100.0,
            "all_pairs_favor_b": bool(pair_deltas and all(x < 0 for x in pair_deltas)),
        })
    return {"arms": arms, "comparison": comparison}


def _known_retryable(result: dict[str, object] | None) -> bool:
    """Retry only failures known to predate a scored filter boundary."""
    if not result or result.get("filter_workload"):
        return False
    error = str(result.get("error", ""))
    return bool(result.get("sigsegv") or
                "before settled Finder" in error or
                "did not reach its default-color dialog" in error)


def _experiment_id() -> str:
    return (os.environ.get("NS_E2E_EXPERIMENT_ID", "") or
            f"photoshop-filter-ab-{time.strftime('%Y%m%d-%H%M%S')}")


_apply_host_exclusive_evidence = apply_host_exclusive_evidence


def main() -> int:
    work_ab = is_work_ab_enabled()
    runs = int(os.environ.get("NS_E2E_PHOTOSHOP_RUNS", "3"))
    min_runs = 1 if work_ab else 2
    if runs < min_runs:
        print(f"FAIL: Photoshop {'work-count ' if work_ab else ''}A/B requires at least "
              f"{min_runs} run{'s' if min_runs != 1 else ''} per arm")
        return 2
    treatment_env = os.environ.get("NS_E2E_AB_ENV", "")
    values = {
        "A": os.environ.get("NS_E2E_AB_A", ""),
        "B": os.environ.get("NS_E2E_AB_B", ""),
    }
    calibration = os.environ.get("NS_E2E_AA") == "1"
    experiment_id = _experiment_id()
    if not valid_experiment(treatment_env, values["A"], values["B"],
                            calibration=calibration):
        if not ENV_NAME.fullmatch(treatment_env):
            print(f"FAIL: invalid experiment environment name: {treatment_env!r}")
        elif calibration:
            print("FAIL: A/A values must be equal, non-empty, and whitespace-free")
        else:
            print("FAIL: A/B values must be distinct, non-empty, and whitespace-free")
        return 2
    if treatment_env in (FILTER_BRIDGE_CENSUS_ENV, BRIDGE_COUNTS_ENV):
        print(f"FAIL: {treatment_env} is a census observer and cannot be a timing treatment")
        return 2
    if work_ab:
        conflict = work_ab_treatment_conflict(treatment_env)
        if conflict:
            print(f"FAIL: {conflict}")
            return 2
        conflicts = timing_observer_conflicts([f"{treatment_env}={values['A']}"])
        if conflicts:
            print(f"FAIL: timing-heavy observer gate(s) forbidden in observer-work mode: "
                  f"{', '.join(conflicts)}")
            return 2
    if not SAFE_ID.fullmatch(experiment_id):
        print(f"FAIL: unsafe experiment id: {experiment_id!r}")
        return 2

    default_source = DEFAULT_DISK if DEFAULT_DISK.is_file() else LEGACY_DIRTY_DISK
    source = Path(os.environ.get("NS_E2E_PHOTOSHOP_DISK", str(default_source))).resolve()
    if not source.is_file() or not EMULATOR.is_file():
        print("FAIL: Photoshop source disk or emulator binary is absent")
        return 2
    expected = {
        "binary_sha256": file_sha256(EMULATOR),
        "git_revision": git_revision(),
        "source_sha256": file_sha256(source),
    }
    schedule = ab_schedule(runs)
    batch = HERE / "artifacts" / f"photoshop-filter-{experiment_id}"
    if batch.exists():
        print(f"FAIL: artifact directory already exists: {batch}")
        return 2
    batch.mkdir(parents=True)
    records: list[dict[str, object]] = []
    failure = ""

    for position, arm in enumerate(schedule, 1):
        accepted = False
        for attempt in range(1, 4):
            if (file_sha256(EMULATOR) != expected["binary_sha256"] or
                    git_revision() != expected["git_revision"] or
                    file_sha256(source) != expected["source_sha256"]):
                failure = f"binary, revision, or source disk changed before position {position}"
                break
            artifact = batch / f"position-{position:02d}-attempt-{attempt:02d}-{arm.lower()}"
            child_env = dict(os.environ)
            # The bridge counter can arm directly in the emulator even when
            # the smoke runner's filter census is disabled.
            child_env.pop(BRIDGE_COUNTS_ENV, None)
            child_env.update({
                "NS_E2E_PHOTOSHOP_ARTIFACT_DIR": str(artifact),
                "NS_E2E_PHOTOSHOP_DISK": str(source),
                "NS_E2E_PHOTOSHOP_USE": "1",
                "NS_E2E_PHOTOSHOP_FILTER": "1",
                "NS_E2E_PHOTOSHOP_FILTER_HOST_SAMPLE_SECONDS": "0",
                "NS_E2E_PHOTOSHOP_FILTER_PROFILE": "0",
                FILTER_BRIDGE_CENSUS_ENV: "0",
                "NS_E2E_HOST_SAMPLE_SECONDS": "0",
                "NS_E2E_JIT_NATIVE_MAP": "0",
                "NS_E2E_EXPERIMENT_ID": experiment_id,
                "NS_E2E_ARM": arm,
                "NS_E2E_TREATMENT_ENV": treatment_env,
                "NS_E2E_TREATMENT_VALUE": values[arm],
                "NS_E2E_EXPECTED_BINARY_SHA256": expected["binary_sha256"],
                "NS_E2E_EXPECTED_GIT_REVISION": expected["git_revision"],
            })
            if values[arm] == UNSET_TREATMENT_VALUE:
                child_env.pop(treatment_env, None)
            if work_ab:
                child_env[WORK_AB_ENV] = "1"
                child_env[READY_CPU_ENV] = "1"
            print(f"\n=== Photoshop filter {'work-count ' if work_ab else ''}"
                  f"{'A/A' if calibration else 'A/B'} "
                  f"{position}/{len(schedule)} "
                  f"arm={arm} {treatment_env}={values[arm]} attempt={attempt} ===",
                  flush=True)
            contention_before = call_contention_snapshot(
                _host_contention_snapshot, allow_sibling_emulators=work_ab)
            code = run_owned_child(
                [sys.executable, str(HERE / "run_photoshop_smoke.py")],
                env=child_env)
            contention_after = call_contention_snapshot(
                _host_contention_snapshot, allow_sibling_emulators=work_ab)
            result_path = artifact / "result.json"
            result = json.loads(result_path.read_text()) if result_path.is_file() else None
            filter_result = ((result or {}).get("filter_workload")
                             if isinstance(result, dict) else None)
            activity = (filter_result or {}).get("host_contention", {})
            snapshots = {
                "before": contention_before,
                "activity_start": activity.get("activity_start", {}),
                "activity_end": activity.get("activity_end", {}),
                "after": contention_after,
            }
            contention_qualified = all(
                contention_snapshot_qualified(snapshot, allow_sibling_emulators=work_ab)
                for snapshot in snapshots.values())
            error = ""
            if code != 0:
                error = f"child exit {code}"
            elif not isinstance(result, dict) or not isinstance(filter_result, dict):
                error = "child omitted filter result"
            elif result.get("source_sha256") != expected["source_sha256"]:
                error = "source disk provenance mismatch"
            elif result.get("launch_provenance", {}).get("experiment", {}).get(
                    "binary_sha256") != expected["binary_sha256"]:
                error = "binary provenance mismatch"
            elif not verified_heartbeat_quiet(result):
                error = "heartbeat-quiet launch provenance mismatch"
            elif f"{BRIDGE_COUNTS_ENV}=1" in result.get(
                    "launch_provenance", {}).get("launch", {}).get("env", "").split():
                error = "bridge census was armed during timing"
            elif filter_result.get("fixture_sha256") != FIXTURE_SHA256:
                error = "filter fixture identity mismatch"
            elif not result.get("clean_shutdown"):
                error = "lifecycle lacked authentic clean shutdown"
            elif not isinstance(result.get("app_launch_s"), (int, float)):
                error = "child omitted Photoshop launch interval"
            work_metrics = (
                extract_child_work_counts(result, artifact, log_name="boot.log")
                if not error else None
            )
            record = {
                "position": position,
                "attempt": attempt,
                "arm": arm,
                "treatment_value": values[arm],
                "artifact": str(artifact),
                "exit_code": code,
                "accepted": not error,
                "error": error,
                "retryable": _known_retryable(result),
                "host_contention": {
                    "qualified": contention_qualified,
                    **snapshots,
                },
                "result": result,
            }
            if work_metrics is not None:
                record["work_counts"] = work_metrics
            records.append(record)
            if not error:
                accepted = True
                break
            if not record["retryable"]:
                failure = f"position {position} attempt {attempt}: {error}"
                break
        if failure:
            break
        if not accepted:
            failure = f"position {position}: exhausted known-failure retries"
            break

    accepted_records = [record for record in records if record["accepted"]]
    complete = not failure and len(accepted_records) == len(schedule)
    filter_stats = _paired_comparison(
        accepted_records,
        lambda record: record["result"]["filter_workload"]["filter_s"],
    )
    launch_stats = _paired_comparison(
        accepted_records, lambda record: record["result"]["app_launch_s"])
    arms = filter_stats["arms"]
    comparison = filter_stats["comparison"]
    contention_qualified = bool(complete and accepted_records and all(
        record["host_contention"]["qualified"] for record in accepted_records))
    max_cv = max((float(arm.get("cv_pct", 100.0)) for arm in arms.values()),
                 default=100.0)
    launch_max_cv = max((float(arm.get("cv_pct", 100.0))
                         for arm in launch_stats["arms"].values()), default=100.0)
    if work_ab:
        reasons = []
        if not complete:
            reasons.append("batch incomplete")
        if not contention_qualified:
            reasons.append("foreign non-sibling emulator observed")
        timing_qualified = False
        launch_timing_qualified = False
    else:
        timing_qualified = bool(complete and contention_qualified and max_cv < 15.0)
        launch_timing_qualified = bool(
            complete and contention_qualified and launch_max_cv < 15.0)
        reasons = []
        if not complete:
            reasons.append("batch incomplete")
        if not contention_qualified:
            reasons.append("host contention snapshot failed")
        if max_cv >= 15.0:
            reasons.append(f"filter CV {max_cv:.2f}% >= 15%")
    if calibration:
        comparison.pop("all_pairs_favor_b", None)
        launch_stats["comparison"].pop("all_pairs_favor_b", None)
    summary = {
        "schema_version": 1,
        "experiment_kind": "aa" if calibration else "ab",
        "experiment_id": experiment_id,
        "treatment_env": treatment_env,
        "values": values,
        "schedule": list(schedule),
        **expected,
        "records": records,
        "arms": arms,
        "comparison": comparison,
        "launch_arms": launch_stats["arms"],
        "launch_comparison": launch_stats["comparison"],
        "complete": complete,
        "host_contention_qualified": contention_qualified,
        "timing_qualified": timing_qualified,
        "launch_timing_qualified": launch_timing_qualified,
        "baseline_qualification": ("qualified" if timing_qualified else
                                   "non_qualifying") if calibration else "not_applicable",
        "timing_claim": False,
        "performance_claim": False,
        "treatment_claim": False,
        "qualification_reasons": reasons,
        "failure": failure,
    }
    if work_ab:
        arm_work_records = {
            arm_key: [
                record["work_counts"]
                for record in accepted_records
                if record["arm"] == arm_key and isinstance(record.get("work_counts"), dict)
            ]
            for arm_key in ("A", "B")
        }
        work_summary = apply_work_ab_qualification(
            summary, arm_work_records, arm_keys=("A", "B"))
        if not contention_qualified:
            summary["work_qualified"] = False
            summary["work_count_claim"] = False
        if calibration:
            summary["baseline_qualification"] = (
                "qualified" if summary["work_qualified"] else "non_qualifying")
    (batch / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    if work_ab:
        print(f"\nPhotoshop filter work-count {'A/A' if calibration else 'A/B'}: "
              f"{'QUALIFIED' if summary['work_qualified'] else 'NON-QUALIFYING'}")
        print(json.dumps({
            "work_counts": summary["work_counts"],
            "reasons": summary["qualification_reasons"],
        }, indent=2, sort_keys=True))
        print(f"summary: {batch / 'summary.json'}")
        if not complete:
            return 1
        if not summary["work_qualified"]:
            off_or_mask = any(
                state != "LIVE"
                for states in work_summary.get("fastpath_states", {}).values()
                for state in states
            ) or any("g_dispatch_observe_mask" in r for r in work_summary.get("reasons", []))
            return 3 if off_or_mask else 4
        return 0
    print(f"\nPhotoshop filter {'A/A' if calibration else 'A/B'}: "
          f"{'QUALIFIED' if timing_qualified else 'NON-QUALIFYING'}")
    print(json.dumps({"arms": arms, "comparison": comparison,
                      "reasons": reasons}, indent=2, sort_keys=True))
    print(f"summary: {batch / 'summary.json'}")
    return 0 if complete else 1


def run() -> int:
    """Own one machine-wide lease across the full counterbalanced batch.

    An existing lease token means a higher-level runner already owns and records
    isolation, so avoid nesting. Direct invocations default to safe evidence.
    """
    experiment_id = _experiment_id()
    batch = HERE / "artifacts" / f"photoshop-filter-{experiment_id}"
    treatment_env = os.environ.get("NS_E2E_AB_ENV", "")
    a_value = os.environ.get("NS_E2E_AB_A", "")
    b_value = os.environ.get("NS_E2E_AB_B", "")
    calibration = os.environ.get("NS_E2E_AA") == "1"
    try:
        runs = int(os.environ.get("NS_E2E_PHOTOSHOP_RUNS", "3"))
    except ValueError:
        return main()
    if is_work_ab_enabled():
        return run_shared_work_batch(
            main=main, experiment_id=experiment_id, batch=batch, runs=runs,
            treatment_env=treatment_env, a_value=a_value, b_value=b_value,
            calibration=calibration,
        )
    return run_host_exclusive_batch(
        main=main, experiment_id=experiment_id, batch=batch, runs=runs,
        treatment_env=treatment_env, a_value=a_value, b_value=b_value,
        calibration=calibration,
        lease_factory=HostExclusiveLease,
    )


if __name__ == "__main__":
    if "--work-ab" in sys.argv[1:]:
        os.environ[WORK_AB_ENV] = "1"
    raise SystemExit(run())
