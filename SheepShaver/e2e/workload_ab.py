"""Shared fail-closed orchestration for workload-specific A/B runners."""

from __future__ import annotations

import inspect
import json
import os
from pathlib import Path
import re
import signal
import statistics
import subprocess
from typing import Any, Callable, Mapping, Sequence

from run_newworld import HostExclusiveError, HostExclusiveLease, TIMING_OBSERVER_GATES
from run_newworld_benchmark import (
    HEARTBEAT_QUIET_ENV, REQUIRE_HEARTBEAT_QUIET_ENV,
)
from sse2e import work_count
from sse2e.session import BootAdmissionError, _shared_boot_admission


SAFE_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*")
ENV_NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
WORK_AB_ENV = "NS_E2E_WORK_AB"
READY_CPU_ENV = "NS_READY_CPU"


def is_work_ab_enabled() -> bool:
    """Return True when shared work-count A/B mode is requested."""
    return os.environ.get(WORK_AB_ENV) == "1"


def work_ab_treatment_conflict(name: str) -> str | None:
    """Reject treatment variables that collide with work-count or timing observers."""
    if name == READY_CPU_ENV:
        return (f"{READY_CPU_ENV}=1 is armed by shared work-count A/B mode "
                "and cannot be the treatment variable")
    if name in TIMING_OBSERVER_GATES:
        return (f"timing-heavy observer gate {name} is forbidden in shared "
                "work-count A/B mode")
    return None


def call_contention_snapshot(fn: Callable[..., dict[str, object]],
                             *, allow_sibling_emulators: bool) -> dict[str, object]:
    """Call host_contention_snapshot while tolerating 0-arg test fakes."""
    try:
        params = inspect.signature(fn).parameters
    except (TypeError, ValueError):
        params = {}
    if "allow_sibling_emulators" in params:
        return fn(allow_sibling_emulators=allow_sibling_emulators)
    return fn()


def _is_sibling_sheepshaver(entry: object) -> bool:
    if isinstance(entry, Mapping):
        cmd = str(entry.get("command", ""))
        exe = Path(cmd.split(None, 1)[0]).name if cmd.strip() else ""
        return exe == "SheepShaver"
    return str(entry).startswith("SheepShaver")


def contention_snapshot_qualified(snapshot: Mapping[str, object],
                                  *, allow_sibling_emulators: bool) -> bool:
    """Evaluate a host contention snapshot under exclusive vs shared work admission."""
    if not allow_sibling_emulators:
        return snapshot.get("qualified") is True
    if snapshot.get("qualified") is True:
        return True
    disqualifying = snapshot.get("disqualifying_emulators")
    if isinstance(disqualifying, list):
        non_sibling = [
            entry for entry in disqualifying
            if not _is_sibling_sheepshaver(entry)
        ]
        return not non_sibling
    return False


def extract_child_work_counts(result: Mapping[str, Any] | None,
                              artifact: Path,
                              log_name: str = "boot.log") -> dict[str, Any] | None:
    """Read or parse per-run work-count receipts from a child workload artifact."""
    if isinstance(result, Mapping) and isinstance(result.get("work_counts"), Mapping):
        return dict(result["work_counts"])
    candidates = [artifact / log_name]
    for fallback in ("boot.log", "emulator.log"):
        path = artifact / fallback
        if path not in candidates:
            candidates.append(path)
    for path in candidates:
        try:
            text = path.read_text(errors="replace")
        except OSError:
            continue
        if "[READY-WORK]" in text or "[JIT-FASTPATH]" in text or "[DISPATCH-OBSERVE]" in text:
            return work_count.collect_boot_work_metrics(text)
    return None


def run_owned_child(command: list[str], *, env: dict[str, str]) -> int:
    """Run one workload child and reap its complete process group on abort."""
    child_env = dict(env)
    # Only the measured A/A/A/B owner calls this helper. Mark its smoke child so
    # the shared SlotRunner adds and later verifies the emulator overlay; setting
    # NS_JIT_NO_HEARTBEAT on this intermediate process alone would prove nothing.
    child_env[REQUIRE_HEARTBEAT_QUIET_ENV] = "1"
    process = subprocess.Popen(command, env=child_env, start_new_session=True)
    try:
        return process.wait()
    except BaseException:
        # The smoke runner starts boot helpers and the emulator below itself.
        # A private session lets cancellation reap that whole owned tree instead
        # of leaving an emulator behind to contaminate the next benchmark.
        try:
            os.killpg(process.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.wait()
        raise


def summarize(values: list[float]) -> dict[str, float | int]:
    """Return the common per-arm dispersion record."""
    if not values:
        return {}
    mean = statistics.fmean(values)
    return {
        "n": len(values),
        "median": statistics.median(values),
        "mean": mean,
        "min": min(values),
        "max": max(values),
        "cv_pct": (100.0 * statistics.pstdev(values) / mean
                   if len(values) > 1 and mean else 0.0),
    }


def verified_heartbeat_quiet(result: object) -> bool:
    """Accept timing only when launch provenance proves the exact quiet overlay."""
    return bool(
        isinstance(result, dict)
        and result.get("launch_provenance", {}).get("experiment", {}).get(
            "heartbeat_quiet") is True)


def valid_treatment(name: str, a_value: str, b_value: str) -> bool:
    """Recognize inputs that main() can safely turn into one immutable batch."""
    return valid_experiment(name, a_value, b_value, calibration=False)


def valid_experiment(name: str, a_value: str, b_value: str,
                     *, calibration: bool) -> bool:
    """Validate a treatment A/B or an explicitly equal-arm A/A request."""
    # Equal arms are accepted only behind the explicit calibration mode. This
    # keeps a mistyped A/B from silently becoming evidence for a null treatment.
    return bool(
        ENV_NAME.fullmatch(name)
        and name != HEARTBEAT_QUIET_ENV
        and a_value
        and b_value
        and ((a_value == b_value) if calibration else (a_value != b_value))
        and not any(char.isspace() for char in a_value + b_value)
    )


def apply_host_exclusive_evidence(summary: dict[str, object],
                                  evidence: dict[str, object]) -> str:
    """Persist the machine-wide census and make contamination fail closed."""
    problem = ""
    if evidence.get("evidence_error"):
        problem = "machine-wide benchmark isolation evidence was unreadable"
    elif not evidence.get("admitted_at"):
        problem = "host did not reach the required exclusive idle window"
    elif evidence.get("foreign_emulators"):
        problem = "machine-wide benchmark lease observed a foreign emulator"
    elif evidence.get("sustained_other_cpu"):
        problem = "machine-wide benchmark lease observed sustained unrelated CPU load"
        # Name the load. A bare percentage reads the same every time, which is
        # how one daemon can spoil session after session without being
        # recognized as the recurring cause.
        blamed = evidence.get("sustained_other_cpu_consumers")
        if isinstance(blamed, list) and blamed:
            named = ", ".join(
                f"{entry.get('command', '?')} (pid {entry.get('pid', '?')}) "
                f"{entry.get('cpu_percent', '?')}%"
                for entry in blamed if isinstance(entry, dict))
            if named:
                problem += f" from {named}"
    summary["host_exclusive"] = evidence
    summary["host_exclusive_qualified"] = not problem
    if problem:
        summary["timing_qualified"] = False
        # An A/A baseline is qualified only by the complete isolation envelope,
        # not the workload-local CV check that ran before lease evidence was
        # persisted. Keep the two verdict fields from contradicting each other.
        if summary.get("experiment_kind") == "aa":
            summary["baseline_qualification"] = "non_qualifying"
        reasons = summary.setdefault("qualification_reasons", [])
        if isinstance(reasons, list) and problem not in reasons:
            reasons.append(problem)
    return problem


def run_host_exclusive_batch(
        *, main: Callable[[], int], experiment_id: str, batch: Path,
        runs: int, treatment_env: str, a_value: str, b_value: str,
        calibration: bool = False,
        lease_factory: Callable[..., HostExclusiveLease] = HostExclusiveLease) -> int:
    """Own one machine-wide lease and persist its evidence around an A/B batch.

    Workload runners retain responsibility for exact provenance, lifecycle, and
    score qualification. This wrapper only centralizes the admission contract;
    keeping those two layers separate prevents a generic success condition from
    silently accepting an incomplete workload.
    """
    if os.environ.get("NS_HOST_EXCLUSIVE_TOKEN"):
        return main()
    if not SAFE_ID.fullmatch(experiment_id):
        return main()
    os.environ["NS_E2E_EXPERIMENT_ID"] = experiment_id
    if (batch.exists() or runs < 2 or
            not valid_experiment(treatment_env, a_value, b_value,
                                 calibration=calibration)):
        # Preserve workload-specific fail-fast diagnostics without queueing or
        # creating an artifact for an invalid request.
        return main()

    lease = lease_factory(
        idle_seconds=float(os.environ.get("NS_E2E_HOST_IDLE_SECONDS", "20")),
        max_other_cpu=float(os.environ.get("NS_E2E_HOST_MAX_OTHER_CPU", "100")),
        wait_seconds=float(os.environ.get("NS_E2E_HOST_EXCLUSIVE_WAIT", "1800")),
    )
    code = 4
    failure = ""
    unexpected: BaseException | None = None
    try:
        with lease:
            # A same-id process may finish while this caller waits. Do not
            # overwrite that process's completed artifact with our evidence.
            if batch.exists():
                print(f"FAIL: artifact directory already exists: {batch}")
                return 2
            code = main()
    except KeyboardInterrupt:
        code = 130
        failure = "host-exclusive run cancelled before completion"
    except (TimeoutError, HostExclusiveError) as exc:
        code = 4
        failure = str(exc)
    except BaseException as exc:
        unexpected = exc
        failure = f"batch raised {type(exc).__name__}: {exc}"

    batch.mkdir(parents=True, exist_ok=True)
    evidence = dict(lease.evidence)
    (batch / "host-exclusive.json").write_text(
        json.dumps(evidence, indent=2, sort_keys=True) + "\n")
    summary_path = batch / "summary.json"
    try:
        summary = json.loads(summary_path.read_text())
    except (OSError, json.JSONDecodeError):
        summary = {
            "schema_version": 1,
            "experiment_id": experiment_id,
            "complete": False,
            "timing_qualified": False,
            "qualification_reasons": [],
        }
    problem = apply_host_exclusive_evidence(summary, evidence)
    if failure:
        summary["failure"] = failure
    summary_path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
    if problem and code == 0:
        code = 4
    if failure:
        print(f"INCONCLUSIVE: {failure}", flush=True)
    elif problem:
        print(f"INCONCLUSIVE: {problem}", flush=True)
    if unexpected is not None:
        raise unexpected
    return code


def apply_shared_work_evidence(summary: dict[str, object],
                               admission: dict[str, object],
                               *, failure: str = "") -> str:
    """Persist shared boot admission evidence and disallow timing claims."""
    summary["admission"] = "shared"
    summary["shared_admission"] = admission
    summary["timing_qualified"] = False
    summary["timing_claim"] = False
    summary["performance_claim"] = False
    summary["treatment_claim"] = False
    if failure:
        summary["work_qualified"] = False
        summary["work_count_claim"] = False
        reasons = summary.setdefault("qualification_reasons", [])
        if isinstance(reasons, list) and failure not in reasons:
            reasons.append(failure)
    return failure


def apply_work_ab_qualification(
    summary: dict[str, Any],
    arm_records: Mapping[str, Sequence[Mapping[str, Any]]],
    *,
    arm_keys: tuple[str, str] = ("off", "on"),
) -> dict[str, Any]:
    """Summarize and qualify work-count A/B metrics on a workload summary."""
    work_summary = work_count.summarize_work_ab(arm_records, arm_keys=arm_keys)
    summary["measurement_kind"] = "observer-work"
    summary.setdefault("admission", "shared")
    summary["work_counts"] = work_summary
    qualified = bool(work_summary["qualified"] and summary.get("complete"))
    summary["work_qualified"] = qualified
    summary["work_count_claim"] = qualified
    summary["timing_qualified"] = False
    summary["timing_claim"] = False
    summary["performance_claim"] = False
    summary["treatment_claim"] = False
    reasons = summary.setdefault("qualification_reasons", [])
    if isinstance(reasons, list):
        for reason in work_summary.get("reasons", []):
            if reason not in reasons:
                reasons.append(reason)
    return work_summary


def run_shared_work_batch(
        *, main: Callable[[], int], experiment_id: str, batch: Path,
        runs: int, treatment_env: str, a_value: str, b_value: str,
        calibration: bool = False,
        admission_probe: Callable[[], dict[str, object]] | None = None) -> int:
    """Run a work-count A/B batch under shared boot admission (no HostExclusiveLease)."""
    if not SAFE_ID.fullmatch(experiment_id):
        return main()
    os.environ["NS_E2E_EXPERIMENT_ID"] = experiment_id
    if (batch.exists() or runs < 1
            or not valid_experiment(treatment_env, a_value, b_value,
                                    calibration=calibration)
            or work_ab_treatment_conflict(treatment_env)):
        return main()

    probe = admission_probe or (lambda: _shared_boot_admission(allow_exclusive=True))
    try:
        admission = dict(probe())
    except BootAdmissionError as exc:
        print(f"INCONCLUSIVE: {exc}", flush=True)
        return 4

    prior_work_ab = os.environ.get(WORK_AB_ENV)
    os.environ[WORK_AB_ENV] = "1"
    failure = ""
    unexpected: BaseException | None = None
    code = 4
    try:
        code = main()
    except KeyboardInterrupt:
        code = 130
        failure = "shared work-count run cancelled before completion"
    except BaseException as exc:
        unexpected = exc
        failure = f"batch raised {type(exc).__name__}: {exc}"
    finally:
        if prior_work_ab is None:
            os.environ.pop(WORK_AB_ENV, None)
        else:
            os.environ[WORK_AB_ENV] = prior_work_ab

    if batch.exists():
        (batch / "shared-admission.json").write_text(
            json.dumps(admission, indent=2, sort_keys=True) + "\n")
        summary_path = batch / "summary.json"
        try:
            summary = json.loads(summary_path.read_text())
        except (OSError, json.JSONDecodeError):
            summary = {
                "schema_version": 1,
                "experiment_id": experiment_id,
                "complete": False,
                "work_qualified": False,
                "qualification_reasons": [],
            }
        apply_shared_work_evidence(summary, admission, failure=failure)
        if failure:
            summary["failure"] = failure
        summary_path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n")
        if not summary.get("work_qualified", False) and code == 0:
            code = 4

    if failure:
        print(f"INCONCLUSIVE: {failure}", flush=True)
    if unexpected is not None:
        raise unexpected
    return code
