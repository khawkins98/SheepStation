#!/usr/bin/env python3
"""Counterbalanced AppleWorks Change All A/B with exact lifecycle provenance."""

from __future__ import annotations

import json
import os
from pathlib import Path
import sys
import time

from run_appleworks_smoke import DEFAULT_DISK, EXPECTED_REPLACEMENTS
from run_newworld import HostExclusiveLease, timing_observer_conflicts
from run_newworld_benchmark import (
    EMULATOR, UNSET_TREATMENT_VALUE, ab_schedule, file_sha256, git_revision,
)
from run_newworld_workload import _host_contention_snapshot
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
_summary = summarize


def _experiment_id() -> str:
    return (os.environ.get("NS_E2E_EXPERIMENT_ID", "") or
            f"appleworks-change-all-ab-{time.strftime('%Y%m%d-%H%M%S')}")


_apply_host_exclusive_evidence = apply_host_exclusive_evidence


def main() -> int:
    work_ab = is_work_ab_enabled()
    runs = int(os.environ.get("NS_E2E_APPLEWORKS_RUNS", "3"))
    min_runs = 1 if work_ab else 2
    if runs < min_runs:
        print(f"FAIL: AppleWorks {'work-count ' if work_ab else ''}A/B requires at least "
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
        if work_ab:
            child_env[WORK_AB_ENV] = "1"
            child_env[READY_CPU_ENV] = "1"
        print(f"\n=== AppleWorks Change All {'work-count ' if work_ab else ''}"
              f"{'A/A' if calibration else 'A/B'} "
              f"{position}/{len(schedule)} "
              f"arm={arm} {treatment_env}={values[arm]} ===", flush=True)
        contention_before = call_contention_snapshot(
            _host_contention_snapshot, allow_sibling_emulators=work_ab)
        code = run_owned_child(
            [sys.executable, str(HERE / "run_appleworks_smoke.py")],
            env=child_env)
        contention_after = call_contention_snapshot(
            _host_contention_snapshot, allow_sibling_emulators=work_ab)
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
            contention_snapshot_qualified(snapshot, allow_sibling_emulators=work_ab)
            for snapshot in snapshots.values())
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
        work_metrics = (
            extract_child_work_counts(result, artifact, log_name="emulator.log")
            if not error else None
        )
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
        if work_metrics is not None:
            record["work_counts"] = work_metrics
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
    if work_ab:
        timing_qualified = False
        reasons = []
        if not complete:
            reasons.append("batch incomplete")
        if not contention_qualified:
            reasons.append("foreign non-sibling emulator observed")
    else:
        timing_qualified = bool(complete and contention_qualified and max_cv < 5.0)
        reasons = []
        if not complete:
            reasons.append("batch incomplete")
        if not contention_qualified:
            reasons.append("competing emulator or saturated host observed")
        if max_cv >= 5.0:
            reasons.append(f"Change All CV {max_cv:.2f}% >= 5%")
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
    if work_ab:
        accepted_records = [record for record in records if record["accepted"]]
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
    summary_path = batch / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    if work_ab:
        print(f"\nAppleWorks Change All work-count {'A/A' if calibration else 'A/B'}: "
              f"{'QUALIFIED' if summary['work_qualified'] else 'NON-QUALIFYING'}")
        print(json.dumps({
            "work_counts": summary["work_counts"],
            "reasons": summary["qualification_reasons"],
        }, indent=2, sort_keys=True))
        print(f"summary: {summary_path}")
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
