#!/usr/bin/env python3
"""Counterbalanced AppleWorks Change All A/B with exact lifecycle provenance."""

from __future__ import annotations

import json
import os
from pathlib import Path
import sys
import time

from run_appleworks_smoke import DEFAULT_DISK, EXPECTED_REPLACEMENTS
from run_newworld import HostExclusiveLease
from run_newworld_benchmark import (
    EMULATOR, UNSET_TREATMENT_VALUE, ab_schedule, file_sha256, git_revision,
)
from run_newworld_workload import _host_contention_snapshot
from workload_ab import (
    ENV_NAME, SAFE_ID, apply_host_exclusive_evidence, run_host_exclusive_batch,
    run_owned_child, summarize, valid_experiment, verified_heartbeat_quiet,
)


HERE = Path(__file__).resolve().parent
_summary = summarize


def _experiment_id() -> str:
    return (os.environ.get("NS_E2E_EXPERIMENT_ID", "") or
            f"appleworks-change-all-ab-{time.strftime('%Y%m%d-%H%M%S')}")


_apply_host_exclusive_evidence = apply_host_exclusive_evidence


def main() -> int:
    runs = int(os.environ.get("NS_E2E_APPLEWORKS_RUNS", "3"))
    if runs < 2:
        print("FAIL: AppleWorks A/B requires at least two runs per arm")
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
    if not SAFE_ID.fullmatch(experiment_id):
        print(f"FAIL: unsafe experiment id: {experiment_id!r}")
        return 2

    source = Path(os.environ.get("NS_E2E_APPLEWORKS_DISK", str(DEFAULT_DISK))).resolve()
    if not source.is_file() or not EMULATOR.is_file():
        print("FAIL: AppleWorks source disk or emulator binary is absent")
        return 2
    expected = {
        "binary_sha256": file_sha256(EMULATOR),
        "git_revision": git_revision(),
        "source_sha256": file_sha256(source),
    }
    schedule = ab_schedule(runs)
    batch = HERE / "artifacts" / f"appleworks-{experiment_id}"
    if batch.exists():
        print(f"FAIL: artifact directory already exists: {batch}")
        return 2
    batch.mkdir(parents=True)
    records: list[dict[str, object]] = []
    accepted_by_arm: dict[str, list[float]] = {"A": [], "B": []}
    failure = ""

    for position, arm in enumerate(schedule, 1):
        if (file_sha256(EMULATOR) != expected["binary_sha256"] or
                git_revision() != expected["git_revision"] or
                file_sha256(source) != expected["source_sha256"]):
            failure = f"binary, revision, or source disk changed before position {position}"
            break
        artifact = batch / f"position-{position:02d}-{arm.lower()}"
        child_env = dict(os.environ)
        child_env.update({
            "NS_E2E_APPLEWORKS_ARTIFACT_DIR": str(artifact),
            "NS_E2E_APPLEWORKS_DISK": str(source),
            "NS_E2E_EXPERIMENT_ID": experiment_id,
            "NS_E2E_ARM": arm,
            "NS_E2E_TREATMENT_ENV": treatment_env,
            "NS_E2E_TREATMENT_VALUE": values[arm],
            "NS_E2E_EXPECTED_BINARY_SHA256": expected["binary_sha256"],
            "NS_E2E_EXPECTED_GIT_REVISION": expected["git_revision"],
            "NS_E2E_WORKLOAD_EXPECTED_BINARY_SHA256": expected["binary_sha256"],
            "NS_E2E_WORKLOAD_EXPECTED_GIT_REVISION": expected["git_revision"],
            # A/B timings must never inherit attribution observers from the
            # invoking shell. The child records this independently below.
            "NS_E2E_APPLEWORKS_PROFILE": "0",
            "NS_E2E_APPLEWORKS_HOST_SAMPLE_SECONDS": "0",
            "NS_E2E_JIT_NATIVE_MAP": "0",
        })
        if values[arm] == UNSET_TREATMENT_VALUE:
            child_env.pop(treatment_env, None)
        print(f"\n=== AppleWorks Change All {'A/A' if calibration else 'A/B'} "
              f"{position}/{len(schedule)} "
              f"arm={arm} {treatment_env}={values[arm]} ===", flush=True)
        contention_before = _host_contention_snapshot()
        code = run_owned_child(
            [sys.executable, str(HERE / "run_appleworks_smoke.py")],
            env=child_env)
        contention_after = _host_contention_snapshot()
        result_path = artifact / "result.json"
        result = json.loads(result_path.read_text()) if result_path.is_file() else None
        activity = ((result or {}).get("host_contention", {})
                    if isinstance(result, dict) else {})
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
        elif not isinstance(result, dict):
            error = "child omitted result"
        elif result.get("source_sha256") != expected["source_sha256"]:
            error = "source disk provenance mismatch"
        elif result.get("launch_provenance", {}).get("experiment", {}).get(
                "binary_sha256") != expected["binary_sha256"]:
            error = "binary provenance mismatch"
        elif not verified_heartbeat_quiet(result):
            error = "heartbeat-quiet launch provenance mismatch"
        elif result.get("treatment") != {
                "name": treatment_env, "value": values[arm]}:
            error = "treatment provenance mismatch"
        elif result.get("replacement_count") != EXPECTED_REPLACEMENTS:
            error = "replacement count mismatch"
        elif result.get("timing_observer_free") is not True:
            error = "child timing was not observer-free"
        elif not result.get("verified") or not result.get("clean_shutdown"):
            error = "lifecycle lacked verified result or authentic clean shutdown"
        record = {
            "position": position,
            "arm": arm,
            "treatment_value": values[arm],
            "artifact": str(artifact),
            "exit_code": code,
            "accepted": not error,
            "error": error,
            "host_contention": {"qualified": contention_qualified, **snapshots},
            "result": result,
        }
        records.append(record)
        if error:
            failure = f"position {position}: {error}"
            break
        accepted_by_arm[arm].append(float(result["change_all_s"]))

    complete = not failure and len(records) == len(schedule)
    arms = {arm: _summary(values_) for arm, values_ in accepted_by_arm.items()}
    pair_deltas: list[float] = []
    for left, right in zip(records[0::2], records[1::2]):
        by_arm = {left["arm"]: left, right["arm"]: right}
        if set(by_arm) != {"A", "B"} or not left["accepted"] or not right["accepted"]:
            continue
        a = float(by_arm["A"]["result"]["change_all_s"])
        b = float(by_arm["B"]["result"]["change_all_s"])
        pair_deltas.append((b - a) / a * 100.0)
    contention_qualified = bool(complete and records and all(
        record["host_contention"]["qualified"] for record in records))
    max_cv = max((float(arm.get("cv_pct", 100.0)) for arm in arms.values()),
                 default=100.0)
    timing_qualified = bool(complete and contention_qualified and max_cv < 5.0)
    comparison: dict[str, object] = {"pair_deltas_pct": pair_deltas}
    if arms["A"] and arms["B"]:
        a_median = float(arms["A"]["median"])
        b_median = float(arms["B"]["median"])
        comparison.update({
            "a_median_s": a_median,
            "b_median_s": b_median,
            "b_delta_pct": (b_median - a_median) / a_median * 100.0,
        })
        if not calibration:
            comparison["all_pairs_favor_b"] = bool(
                pair_deltas and all(delta < 0 for delta in pair_deltas))
    reasons = []
    if not complete:
        reasons.append("batch incomplete")
    if not contention_qualified:
        reasons.append("competing emulator or saturated host observed")
    if max_cv >= 5.0:
        reasons.append(f"Change All CV {max_cv:.2f}% >= 5%")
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
        "complete": complete,
        "host_contention_qualified": contention_qualified,
        "timing_qualified": timing_qualified,
        "baseline_qualification": ("qualified" if timing_qualified else
                                   "non_qualifying") if calibration else "not_applicable",
        "timing_claim": False,
        "performance_claim": False,
        "treatment_claim": False,
        "qualification_reasons": reasons,
        "failure": failure,
    }
    summary_path = batch / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    print(f"\nAppleWorks Change All {'A/A' if calibration else 'A/B'}: "
          f"{'QUALIFIED' if timing_qualified else 'NON-QUALIFYING'}")
    print(json.dumps({"arms": arms, "comparison": comparison, "reasons": reasons},
                     indent=2, sort_keys=True))
    print(f"summary: {summary_path}")
    return 0 if complete else 1


def run() -> int:
    """Own one machine-wide lease across the full counterbalanced batch."""
    experiment_id = _experiment_id()
    batch = HERE / "artifacts" / f"appleworks-{experiment_id}"
    treatment_env = os.environ.get("NS_E2E_AB_ENV", "")
    a_value = os.environ.get("NS_E2E_AB_A", "")
    b_value = os.environ.get("NS_E2E_AB_B", "")
    calibration = os.environ.get("NS_E2E_AA") == "1"
    try:
        runs = int(os.environ.get("NS_E2E_APPLEWORKS_RUNS", "3"))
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
