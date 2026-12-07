#!/usr/bin/env python3
"""Counterbalanced Photoshop filter A/B with exact lifecycle provenance."""

from __future__ import annotations

import json
import os
from pathlib import Path
import sys
import time

from run_newworld import HostExclusiveLease
from run_newworld_benchmark import (
    EMULATOR, UNSET_TREATMENT_VALUE, ab_schedule, file_sha256, git_revision,
)
from run_newworld_workload import _host_contention_snapshot
from run_photoshop_smoke import (
    BRIDGE_COUNTS_ENV, DEFAULT_DISK, FILTER_BRIDGE_CENSUS_ENV, LEGACY_DIRTY_DISK,
)
from workload_ab import (
    ENV_NAME, SAFE_ID, apply_host_exclusive_evidence, run_host_exclusive_batch,
    run_owned_child, summarize, valid_experiment, verified_heartbeat_quiet,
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
    runs = int(os.environ.get("NS_E2E_PHOTOSHOP_RUNS", "3"))
    if runs < 2:
        print("FAIL: Photoshop A/B requires at least two runs per arm")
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
            print(f"\n=== Photoshop filter {'A/A' if calibration else 'A/B'} "
                  f"{position}/{len(schedule)} "
                  f"arm={arm} {treatment_env}={values[arm]} attempt={attempt} ===",
                  flush=True)
            contention_before = _host_contention_snapshot()
            code = run_owned_child(
                [sys.executable, str(HERE / "run_photoshop_smoke.py")],
                env=child_env)
            contention_after = _host_contention_snapshot()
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
                snapshot.get("qualified") for snapshot in snapshots.values())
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
    timing_qualified = bool(complete and contention_qualified and max_cv < 15.0)
    launch_timing_qualified = bool(
        complete and contention_qualified and launch_max_cv < 15.0)
    if calibration:
        comparison.pop("all_pairs_favor_b", None)
        launch_stats["comparison"].pop("all_pairs_favor_b", None)
    reasons = []
    if not complete:
        reasons.append("batch incomplete")
    if not contention_qualified:
        reasons.append("host contention snapshot failed")
    if max_cv >= 15.0:
        reasons.append(f"filter CV {max_cv:.2f}% >= 15%")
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
    (batch / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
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
    return run_host_exclusive_batch(
        main=main, experiment_id=experiment_id, batch=batch, runs=runs,
        treatment_env=treatment_env, a_value=a_value, b_value=b_value,
        calibration=calibration,
        lease_factory=HostExclusiveLease,
    )


if __name__ == "__main__":
    raise SystemExit(run())
