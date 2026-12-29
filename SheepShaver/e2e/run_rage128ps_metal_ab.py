#!/usr/bin/env python3
"""Counterbalanced Rage128Ps Metal cache, queue, or async A/B.

Cache treatment measures both the default-off Metal platform timer and
authenticated changed-scanout cadence inside the proven Deus Ex viewport.
Deferred-queue treatment cannot arm that per-draw timer because doing so
deliberately restores sequential submission; it instead requires exact queue and
batch conservation plus the same authenticated cadence. The latter is a bounded
end-user-visible presentation metric, not the game's internal frame counter and
not a general acceleration claim. Async treatment fixes cache and queue on,
requires one-pending submit/retire conservation, and toggles only ownership
overlap. It can use either quiet-host admission or the separately labelled,
load-balanced busy-host lane.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import statistics
import subprocess
import sys
import time

from sse2e import fast_path

from run_newworld import HostExclusiveLease, ab_schedule
from run_newworld_benchmark import REQUIRE_HEARTBEAT_QUIET_ENV
from workload_ab import apply_host_exclusive_evidence, summarize


HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
CENSUS = SHEEPSHAVER / "tools" / "diagnostics" / "ss-rage128ps-game-census.py"
BINARY = SHEEPSHAVER / "src" / "Unix" / "SheepShaver"
RESOURCE_PREFIX = "[ATI-HOST-3D-RESOURCE] "
DEFER_PREFIX = "[ATI-HOST-3D-DEFER] "
ASYNC_PREFIX = "[ATI-HOST-3D-ASYNC] "
FRAME_PACING_PREFIX = "RAGE128PS_FRAME_PACING "
RUN_DIR_RE = re.compile(r"\bRUNDIR=([^ ]+)")
FRAME_PACING_SECONDS = 10.0
BUSY_FRAME_PACING_SECONDS = 30.0
PRACTICAL_EFFECT_FLOOR_PCT = 5.0
BUSY_PAIR_LOAD_DELTA_MAX_PCT = 25.0
PRE_TREATMENT_RETRIES = 1
BUSY_PAIR_ADMISSION_SECONDS = 20.0


def parse_resource_line(line: str) -> dict[str, str]:
    """Parse the stable key/value resource record and reject other lines."""
    if not line.startswith(RESOURCE_PREFIX):
        return {}
    fields: dict[str, str] = {}
    for token in line[len(RESOURCE_PREFIX):].split():
        name, separator, value = token.partition("=")
        if not separator or not name or not value:
            return {}
        fields[name] = value
    return fields


def parse_defer_line(line: str) -> dict[str, str]:
    """Parse only the terminal deferred-queue record, not its armed banner."""
    if not line.startswith(DEFER_PREFIX):
        return {}
    fields: dict[str, str] = {}
    for token in line[len(DEFER_PREFIX):].split():
        name, separator, value = token.partition("=")
        if not separator or not name or not value or name in fields:
            return {}
        fields[name] = value
    return fields if "enqueued" in fields else {}


def parse_async_line(line: str) -> dict[str, str]:
    """Parse only the terminal async execution record, not its armed banner."""
    if not line.startswith(ASYNC_PREFIX):
        return {}
    fields: dict[str, str] = {}
    for token in line[len(ASYNC_PREFIX):].split():
        name, separator, value = token.partition("=")
        if not separator or not name or not value or name in fields:
            return {}
        fields[name] = value
    return fields if "submitted" in fields else {}


def parse_frame_pacing(stdout: str) -> dict[str, str]:
    """Require exactly one stable pacing record from the semantic child."""
    lines = [line for line in stdout.splitlines()
             if line.startswith(FRAME_PACING_PREFIX)]
    if len(lines) != 1:
        return {}
    fields: dict[str, str] = {}
    for token in lines[0][len(FRAME_PACING_PREFIX):].split():
        name, separator, value = token.partition("=")
        if not separator or not name or not value or name in fields:
            return {}
        fields[name] = value
    return fields


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def parse_child(
        stdout: str) -> tuple[Path | None, dict[str, str], dict[str, str],
                              dict[str, str]]:
    """Bind one child to its exact slot run and terminal Metal/queue reports."""
    matches = RUN_DIR_RE.findall(stdout)
    run_dir = Path(matches[-1]) if matches else None
    if run_dir is None:
        return None, {}, {}, {}
    boot_log = run_dir / "boot.log"
    try:
        text = boot_log.read_text(errors="replace")
    except OSError:
        return run_dir, {}, {}, {}
    reports = [parse_resource_line(line) for line in text.splitlines()
               if line.startswith(RESOURCE_PREFIX)]
    defer_reports = [parse_defer_line(line) for line in text.splitlines()
                     if line.startswith(DEFER_PREFIX)]
    defer_reports = [fields for fields in defer_reports if fields]
    async_reports = [parse_async_line(line) for line in text.splitlines()
                     if line.startswith(ASYNC_PREFIX)]
    async_reports = [fields for fields in async_reports if fields]
    return (run_dir, reports[-1] if reports else {},
            defer_reports[-1] if defer_reports else {},
            async_reports[-1] if async_reports else {})


def pre_treatment_crash_retryable(
        code: int, stdout: str, run_dir: Path | None,
        resource: dict[str, str], defer: dict[str, str],
        async_fields: dict[str, str]) -> bool:
    """Retry one proven pre-viewport crash only when treatment work is zero.

    NewWorld integration boots have an established nondeterministic crash class.
    A timing experiment may replace that failed lifecycle, but only when the
    guest never reached the scored viewport and every renderer ledger proves the
    treatment was vacuous. This prevents a post-treatment failure from being
    sampled away as ordinary harness noise.
    """
    if code == 0 or run_dir is None or \
            "RAGE128PS_LAUNCH_STAGE stage=game-viewport" in stdout:
        return False
    try:
        boot_log = (run_dir / "boot.log").read_text(errors="replace")
        compatibility = slash_counts(resource.get("batch_compat", ""), 9)
        batch = slash_counts(defer.get("batch", ""), 4)
        return (
            "SIGSEGV" in boot_log and compatibility is not None and
            not any(compatibility) and batch is not None and not any(batch) and
            int(resource.get("timing_calls", "-1")) == 0 and
            int(resource.get("mixed", "-1").split("/", 1)[0]) == 0 and
            int(defer.get("enqueued", "-1")) == 0 and
            int(defer.get("executed", "-1")) == 0 and
            int(defer.get("capacity_flushes", "-1")) == 0 and
            int(async_fields.get("pending", "-1")) == 0 and
            int(async_fields.get("submitted", "-1")) == 0 and
            int(async_fields.get("retired", "-1")) == 0 and
            int(async_fields.get("retire_fallback", "-1")) == 0 and
            int(async_fields.get("commands", "-1")) == 0 and
            int(async_fields.get("appended", "0")) == 0 and
            int(async_fields.get("pending_batches", "0")) == 0 and
            int(async_fields.get("max_batches", "0")) == 0)
    except (OSError, ValueError):
        return False


def resource_valid(fields: dict[str, str], expected_cache: str) -> bool:
    """Require a non-vacuous armed timer and the requested cache arm."""
    try:
        calls = int(fields.get("timing_calls", "0"))
        handled = int(fields.get("timing_handled_calls", "0"))
        fallback = int(fields.get("timing_fallback_calls", "0"))
        unclassified = int(fields.get("timing_unclassified_calls", "-1"))
        phase_calls = int(fields.get("timing_phase_calls", "-1"))
        cached_bytes = int(fields.get("cached_bytes", "-1"))
        texture_decode = slash_counts(fields.get("texture_direct_decode", ""), 4)
        texture_buffer = slash_counts(fields.get("texture_cache_buffer", ""), 7)
        capacities = slash_counts(fields.get("capacities", ""), 2)
        depth_upload = slash_counts(fields.get("depth_direct_upload", ""), 3)
        if (capacities is None or depth_upload is None or texture_decode is None
                or texture_buffer is None):
            return False
        surface_capacity, depth_capacity = capacities
        depth_calls, depth_bytes, depth_bad = depth_upload
        texture_calls, texture_texels, texture_bytes, texture_bad = texture_decode
        acquires, allocations, reuses, bypass, failures, buffer_bad, buffer_size = \
            texture_buffer
        snapshot_bytes = int(fields.get("depth_snapshot_bytes", "-1"))
        cache_valid = ((cached_bytes > 0 and allocations > 0 and reuses > 0 and
                          bypass == failures == buffer_bad == 0 and buffer_size > 0 and
                          surface_capacity > 0 and depth_capacity > 0)
                         if expected_cache == "1" else
                         (cached_bytes == 0 and allocations == reuses == failures ==
                          buffer_bad == buffer_size == 0 and bypass == acquires and
                          surface_capacity == 0 and depth_capacity == 0))
        phase_values = [int(fields.get(name, "-1")) for name in (
            "timing_prepare_elapsed_us", "timing_upload_elapsed_us",
            "timing_encode_elapsed_us", "timing_wait_elapsed_us",
            "timing_commit_elapsed_us", "timing_phase_unattributed_us")]
        phase_elapsed = sum(phase_values)
        handled_elapsed = int(fields.get("timing_handled_elapsed_us", "0"))
        return (fields.get("enabled") == expected_cache and
                fields.get("timing") == "1" and
                calls > 0 and handled > 0 and
                calls == handled + fallback and unclassified == 0 and
                int(fields.get("timing_elapsed_us", "0")) > 0 and
                handled_elapsed > 0 and phase_calls == handled and
                all(value >= 0 for value in phase_values) and
                phase_elapsed > 0 and phase_elapsed <= handled_elapsed and
                depth_calls > 0 and depth_bytes > 0 and depth_bad == 0 and
                depth_bytes == snapshot_bytes and
                texture_calls > 0 and texture_texels > 0 and texture_bad == 0 and
                texture_bytes == texture_texels * 4 and acquires == texture_calls and
                acquires == allocations + reuses + bypass + failures and cache_valid and
                float(fields.get("timing_handled_us_per_call", "0")) > 0.0)
    except ValueError:
        return False


def slash_counts(value: str, expected: int) -> list[int] | None:
    """Parse a fixed-width non-negative slash census."""
    try:
        counts = [int(item) for item in value.split("/")]
    except ValueError:
        return None
    if len(counts) != expected or any(item < 0 for item in counts):
        return None
    return counts


def mixed_resource_reuse_valid(fields: dict[str, str], expected_cache: str,
                               require_nonvacuous: bool = False) -> bool:
    """Conserve mixed Metal allocation/decode and its cache-off rollback."""
    pool = slash_counts(fields.get("mixed_texture_pool", ""), 8)
    decode = slash_counts(fields.get("mixed_texture_decode", ""), 4)
    if pool is None or decode is None:
        return False
    acquires, allocations, reuses, bypass, failures, bad, slots, size = pool
    decode_calls, decode_texels, decode_bytes, decode_bad = decode
    if acquires != allocations + reuses + bypass + failures or bad != 0:
        return False
    if (decode_calls != acquires - failures or decode_bytes != decode_texels * 4
            or decode_bad != 0):
        return False
    if require_nonvacuous and acquires == 0:
        return False
    if acquires == 0:
        return allocations == reuses == bypass == failures == slots == size == \
            decode_calls == decode_texels == decode_bytes == 0
    if expected_cache == "1":
        return (bypass == failures == 0 and allocations > 0 and
                slots > 0 and size > 0)
    if expected_cache == "0":
        return (allocations == reuses == slots == size == failures == 0 and
                bypass == acquires)
    return False


def defer_resource_valid(resource: dict[str, str], defer: dict[str, str],
                         expected_defer: str) -> bool:
    """Prove that queue A/B actually selects or excludes combined submission."""
    try:
        compatibility = slash_counts(resource.get("batch_compat", ""), 9)
        if (resource.get("enabled") != "1" or
                resource.get("timing") != "0" or compatibility is None):
            return False
        attempts, compatible, *rejects = compatibility
        union = int(resource.get("batch_union", "-1"))
        if expected_defer == "0":
            return attempts == compatible == union == 0 and not defer
        if expected_defer != "1" or not defer:
            return False
        batch = slash_counts(defer.get("batch", ""), 4)
        reasons = slash_counts(defer.get("batch_reasons", ""), 4)
        compare = slash_counts(defer.get("compare", ""), 5)
        if batch is None or reasons is None or compare is None:
            return False
        batch_attempts, handled, draws, fallback = batch
        enqueued = int(defer.get("enqueued", "0"))
        executed = int(defer.get("executed", "0"))
        return (
            defer.get("enabled") == "1" and enqueued > 0 and
            executed == enqueued and defer.get("queued") == "0" and
            defer.get("conserve") == "1" and
            int(defer.get("cpu_fallback", "-1")) == 0 and
            int(defer.get("ownership_fallback", "-1")) == 0 and
            int(defer.get("capacity_flushes", "-1")) == 0 and
            attempts == batch_attempts > 0 and compatible == attempts and
            not any(rejects) and union > 0 and
            mixed_resource_reuse_valid(resource, "1", True) and
            handled == batch_attempts and draws >= handled * 2 and
            fallback == 0 and not any(reasons) and not any(compare))
    except ValueError:
        return False


def async_resource_valid(resource: dict[str, str], defer: dict[str, str],
                         async_fields: dict[str, str],
                         expected_async: str,
                         expected_chain: str = "0") -> bool:
    """Require exact async ownership and bounded chain conservation per arm."""
    try:
        compatibility = slash_counts(resource.get("batch_compat", ""), 9)
        batch = slash_counts(defer.get("batch", ""), 4)
        reasons = slash_counts(defer.get("batch_reasons", ""), 4)
        compare = slash_counts(defer.get("compare", ""), 5)
        if (resource.get("enabled") != "1" or
                resource.get("timing") != "0" or compatibility is None or
                batch is None or reasons is None or compare is None or
                not defer or not async_fields):
            return False
        attempts, compatible, *rejects = compatibility
        batch_attempts, handled, draws, fallback = batch
        enqueued = int(defer.get("enqueued", "0"))
        executed = int(defer.get("executed", "0"))
        capacity = int(defer.get("capacity_flushes", "0"))
        submitted = int(async_fields.get("submitted", "-1"))
        retired = int(async_fields.get("retired", "-1"))
        commands = int(async_fields.get("commands", "-1"))
        ownership_us = int(async_fields.get("ownership_us", "-1"))
        retire_us = int(async_fields.get("retire_us", "-1"))
        chain = int(async_fields.get("chain", "-1"))
        appended = int(async_fields.get("appended", "-1"))
        pending_batches = int(async_fields.get("pending_batches", "-1"))
        max_batches = int(async_fields.get("max_batches", "-1"))
        common = (
            defer.get("enabled") == "1" and enqueued > 0 and
            executed == enqueued and defer.get("queued") == "0" and
            defer.get("conserve") == "1" and capacity > 0 and
            int(defer.get("cpu_fallback", "-1")) == 0 and
            int(defer.get("ownership_fallback", "-1")) == 0 and
            batch_attempts > 0 and handled > 0 and draws >= handled * 2 and
            attempts > 0 and compatible > 0 and compatible <= attempts and
            int(resource.get("batch_union", "-1")) > 0 and
            mixed_resource_reuse_valid(resource, "1", True) and
            handled + fallback == batch_attempts and
            sum(reasons) == fallback and not any(compare) and
            async_fields.get("pending") == "0" and
            async_fields.get("conserve") == "1" and
            async_fields.get("command_conserve") == "1")
        if not common:
            return False
        if expected_async == "0":
            return (async_fields.get("enabled") == "0" and
                    submitted == retired == commands == ownership_us ==
                    retire_us == chain == appended == pending_batches ==
                    max_batches == 0 and
                    int(async_fields.get("retire_fallback", "-1")) == 0)
        async_common = (
            expected_async == "1" and
            async_fields.get("enabled") == "1" and submitted > 0 and
            retired == submitted and pending_batches == 0 and
            int(async_fields.get("retire_fallback", "-1")) == 0 and
            ownership_us > 0 and retire_us > 0)
        if expected_chain == "0":
            return (async_common and chain == appended == 0 and
                    commands == submitted * 64 and max_batches == 1)
        return (expected_chain == "1" and async_common and chain == 1 and
                appended > 0 and 2 <= max_batches <= 4 and
                commands == (submitted + appended) * 64)
    except ValueError:
        return False


def frame_pacing_valid(fields: dict[str, str],
                       requested_seconds: float = FRAME_PACING_SECONDS) -> bool:
    """Validate a non-vacuous, monotonic ten-second viewport boundary."""
    try:
        start = int(fields.get("start_generation", "0"))
        end = int(fields.get("end_generation", "0"))
        delta = int(fields.get("generation_delta", "0"))
        elapsed_us = int(fields.get("elapsed_us", "0"))
        return (
            fields.get("schema") == "1" and
            fields.get("boundary") == "deus-ex-viewport" and
            int(fields.get("requested_ms", "0")) ==
            int(requested_seconds * 1000) and
            fields.get("monotonic") == "1" and
            fields.get("nonvacuous") == "1" and
            start > 0 and end >= start and delta == end - start and delta > 0 and
            elapsed_us >= int(requested_seconds * 1_000_000) and
            float(fields.get("updates_per_s", "0")) > 0.0)
    except ValueError:
        return False


def paired_reduction(records: list[dict[str, object]]) -> dict[str, object]:
    """Summarize normalized platform time without promoting it to frame time."""
    arms: dict[str, list[float]] = {"off": [], "on": []}
    for record in records:
        value = float(record.get("us_per_call", 0.0))
        if record.get("valid") and value > 0.0:
            arms[str(record["arm"])].append(value)
    summaries = {arm: summarize(values) for arm, values in arms.items()}
    result: dict[str, object] = {"arms": summaries}
    if len(arms["off"]) == len(arms["on"]) and arms["off"]:
        off = statistics.median(arms["off"])
        on = statistics.median(arms["on"])
        result.update({
            "median_reduction_pct": 100.0 * (off - on) / off if off else 0.0,
            "all_pairs_favor_cache": all(
                on_value < off_value
                for off_value, on_value in zip(arms["off"], arms["on"])),
        })
    return result


def paired_frame_pacing(records: list[dict[str, object]]) -> dict[str, object]:
    """Summarize end-user-visible update cadence; higher is better."""
    arms: dict[str, list[float]] = {"off": [], "on": []}
    for record in records:
        if record.get("valid"):
            arms[str(record["arm"])].append(float(record["updates_per_s"]))
    summaries = {arm: summarize(values) for arm, values in arms.items()}
    result: dict[str, object] = {"arms": summaries}
    if len(arms["off"]) == len(arms["on"]) and arms["off"]:
        off = statistics.median(arms["off"])
        on = statistics.median(arms["on"])
        all_pairs_favor_treatment = all(
            on_value > off_value
            for off_value, on_value in zip(arms["off"], arms["on"]))
        result.update({
            "median_improvement_pct": 100.0 * (on - off) / off if off else 0.0,
            "all_pairs_favor_treatment": all_pairs_favor_treatment,
            # Retain the schema-2 spelling for existing cache-summary readers.
            "all_pairs_favor_cache": all_pairs_favor_treatment,
        })
    return result


def busy_load_summary(samples: list[dict[str, object]]) -> dict[str, object]:
    """Describe unrelated CPU observed during one child, never its own work."""
    values = [float(sample["other_cpu_percent"]) for sample in samples
              if isinstance(sample, dict) and
              isinstance(sample.get("other_cpu_percent"), (int, float))]
    foreign = sorted({int(pid) for sample in samples if isinstance(sample, dict)
                      for pid in sample.get("foreign_emulator_pids", [])})
    foreign_sample_count = sum(
        bool(sample.get("foreign_emulator_pids")) for sample in samples
        if isinstance(sample, dict))
    result: dict[str, object] = {
        "samples": len(values), "foreign_emulator_pids": foreign,
        "foreign_emulator_sample_pct": (
            100.0 * foreign_sample_count / len(values) if values else 0.0),
    }
    if values:
        ordered = sorted(values)
        result.update({
            "median_other_cpu_percent": statistics.median(values),
            "min_other_cpu_percent": min(values),
            "max_other_cpu_percent": max(values),
            "p90_other_cpu_percent": ordered[min(
                len(ordered) - 1, int(0.9 * len(ordered)))],
        })
    return result


def foreign_emulator_free_tail_seconds(
        samples: list[dict[str, object]]) -> float:
    """Measure the latest continuous runtime window with no foreign emulator."""
    duration = 0.0
    for sample in reversed(samples):
        if not isinstance(sample, dict) or sample.get("foreign_emulator_pids"):
            break
        interval = sample.get("sample_interval_seconds")
        if not isinstance(interval, (int, float)) or interval <= 0.0:
            break
        duration += float(interval)
    return duration


def wait_for_busy_pair_admission(lease: HostExclusiveLease, pair: int,
                                 stable_seconds: float,
                                 wait_seconds: float) -> None:
    """Wait for a stable no-emulator epoch while still admitting ordinary load.

    Final qualification permits a foreign emulator only when its PID set and
    occupancy match across both children. Starting a pair while one is already
    appearing or disappearing repeatedly manufactured an irreversible mismatch.
    This bounded pre-pair window avoids that known bad epoch; runtime sampling
    and every existing pair-balance gate remain authoritative after launch.
    """
    deadline = time.monotonic() + wait_seconds
    while True:
        runtime = lease.evidence.get("runtime_samples", [])
        samples = list(runtime) if isinstance(runtime, list) else []
        free_seconds = foreign_emulator_free_tail_seconds(samples)
        evidence_error = lease.evidence.get("evidence_error")
        if evidence_error:
            raise RuntimeError(
                f"busy-host pair admission lost its observer: {evidence_error}")
        if stable_seconds == 0.0 or free_seconds >= stable_seconds:
            admissions = lease.evidence.setdefault("pair_admissions", [])
            assert isinstance(admissions, list)
            admissions.append({
                "pair": pair,
                "admitted_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "required_foreign_emulator_free_seconds": stable_seconds,
                "observed_foreign_emulator_free_seconds": free_seconds,
                "ordinary_cpu_policy": "measured-not-rejected",
            })
            return
        if time.monotonic() >= deadline:
            raise TimeoutError(
                "busy-host pair did not reach the required foreign-emulator-free "
                f"admission window (needed {stable_seconds:.1f}s; observed "
                f"{free_seconds:.1f}s; ordinary CPU remained permitted)")
        time.sleep(1.0)


def paired_busy_load(records: list[dict[str, object]]) -> dict[str, object]:
    """Require adjacent counterbalanced arms to see comparable contention."""
    pairs: list[dict[str, object]] = []
    qualified = bool(records) and len(records) % 2 == 0
    for index in range(0, len(records), 2):
        pair = records[index:index + 2]
        if len(pair) != 2:
            qualified = False
            break
        loads = [record.get("busy_host_load", {}) for record in pair]
        medians = [float(load.get("median_other_cpu_percent", 0.0))
                   if isinstance(load, dict) else 0.0 for load in loads]
        samples = [int(load.get("samples", 0)) if isinstance(load, dict) else 0
                   for load in loads]
        foreign = [load.get("foreign_emulator_pids", [])
                   if isinstance(load, dict) else [] for load in loads]
        foreign_pct = [float(load.get("foreign_emulator_sample_pct", 0.0))
                       if isinstance(load, dict) else 0.0 for load in loads]
        denominator = max(medians[0], medians[1], 1.0)
        delta = 100.0 * abs(medians[0] - medians[1]) / denominator
        foreign_balanced = foreign[0] == foreign[1] and \
            abs(foreign_pct[0] - foreign_pct[1]) <= 10.0
        valid = min(samples) >= 3 and foreign_balanced and \
            delta <= BUSY_PAIR_LOAD_DELTA_MAX_PCT
        qualified = qualified and valid
        pairs.append({
            "records": [int(record["index"]) for record in pair],
            "arms": [str(record["arm"]) for record in pair],
            "median_other_cpu_percent": medians,
            "relative_delta_pct": delta,
            "foreign_emulator_pids": foreign,
            "foreign_emulator_sample_pct": foreign_pct,
            "foreign_emulator_balanced": foreign_balanced,
            "valid": valid,
        })
    return {
        "pairs": pairs,
        "max_relative_delta_pct": max(
            (float(pair["relative_delta_pct"]) for pair in pairs), default=0.0),
        "allowed_relative_delta_pct": BUSY_PAIR_LOAD_DELTA_MAX_PCT,
        "qualified": qualified,
    }


def completed_busy_pair_problem(records: list[dict[str, object]]) -> str:
    """Name an irreversible adjacent-pair failure as soon as it is complete."""
    if len(records) < 2 or len(records) % 2 != 0:
        return ""
    comparison = paired_busy_load(records[-2:])
    if comparison.get("qualified") is True:
        return ""
    pair = comparison.get("pairs", [{}])[0]
    if not isinstance(pair, dict):
        return "completed adjacent busy-host pair is invalid"
    if pair.get("foreign_emulator_balanced") is not True:
        return "completed adjacent busy-host pair has mismatched emulator load"
    return "completed adjacent busy-host pair exceeds load-balance limits"


def viewport_pacing_claim(comparison: dict[str, object],
                          qualified: bool, aa_calibration: bool) -> bool:
    """Apply the repository's practical effect floor to the visible boundary."""
    return bool(
        qualified and not aa_calibration and
        comparison.get("all_pairs_favor_treatment") is True and
        float(comparison.get("median_improvement_pct", 0.0)) >=
        PRACTICAL_EFFECT_FLOOR_PCT)


def baseline_problem(path: Path | None, binary_sha256: str,
                     treatment: str = "cache", busy_host: bool = False) -> str:
    """Require a same-binary, same-treatment qualified A/A."""
    if path is None:
        return "treatment A/B requires --baseline-summary from a qualified A/A"
    try:
        baseline = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError):
        return "A/A baseline summary is unreadable"
    if not isinstance(baseline, dict):
        return "A/A baseline summary is not an object"
    if baseline.get("experiment_kind") != "aa":
        return "baseline summary is not an A/A calibration"
    if baseline.get("schema_version") not in ((4,) if busy_host else (3, 4)):
        return "A/A baseline predates the treatment-aware pacing schema"
    if baseline.get("treatment") != treatment:
        return "A/A baseline used a different Metal treatment"
    if baseline.get("baseline_qualification") != "qualified":
        return "A/A baseline is not qualified"
    if baseline.get("binary_sha256") != binary_sha256:
        return "A/A baseline used a different SheepShaver binary"
    if busy_host:
        if baseline.get("host_condition") != "busy-observed":
            return "A/A baseline did not use busy-host observation"
        if baseline.get("busy_host_qualification") != "qualified":
            return "A/A baseline lacks balanced measured contention"
    elif baseline.get("host_exclusive_qualified") is not True:
        return "A/A baseline lacks qualified whole-host isolation"
    if baseline.get("frame_pacing_qualification") != "qualified":
        return "A/A baseline lacks qualified viewport frame pacing"
    return ""


def treatment_controls(treatment: str, arm: str, aa_calibration: bool,
                       calibration_cache: str,
                       calibration_defer: str,
                       calibration_chain: str = "1") -> dict[str, str]:
    """Resolve treatment selectors while keeping the non-treatment mechanism fixed."""
    arm_value = "0" if arm == "off" else "1"
    if treatment == "cache":
        cache = calibration_cache if aa_calibration else arm_value
        defer = "0"
    elif treatment == "defer":
        cache = "1"
        defer = calibration_defer if aa_calibration else arm_value
        async_value = "0"
    elif treatment == "async":
        cache = "1"
        defer = "1"
        async_value = calibration_defer if aa_calibration else arm_value
        chain = "0"
    elif treatment == "chain":
        cache = "1"
        defer = "1"
        async_value = "1"
        chain = calibration_chain if aa_calibration else arm_value
    else:
        raise ValueError(f"unknown Metal treatment: {treatment}")
    if treatment not in ("async", "chain"):
        async_value = "0"
    if treatment != "chain":
        chain = "0"
    return {
        "NS_M18_RAGE128PS_3D_RESOURCE_CACHE": cache,
        # Batch-aware timing records one complete submission lifecycle. Keep it
        # off for the defer cadence treatment because it is not that treatment's
        # observable; unlike the pre-S28 observer it no longer disables batches.
        "NS_M18_RAGE128PS_3D_TIMING": "1" if treatment == "cache" else "0",
        "NS_M18_RAGE128PS_3D_DEFER": defer,
        "NS_M18_RAGE128PS_3D_ASYNC": async_value,
        # Chaining is a separate default-off prototype. Keep the established
        # one-batch qualification isolated from an inherited developer shell.
        "NS_M18_RAGE128PS_3D_ASYNC_CHAIN": chain,
        # The private-clone parity replay is deliberately expensive and can
        # perturb cadence. Qualification measures only the selected async
        # mechanism even if a developer's shell has the observer enabled.
        "NS_M18_RAGE128PS_3D_ASYNC_COMPARE": "0",
        "NS_M18_RAGE128PS_3D_COMPARE": "0",
        "NS_M18_RAGE128PS_3D_DEFER_COMPARE": "0",
    }


def selected_treatment_value(treatment: str,
                             controls: dict[str, str]) -> str:
    """Return the selector actually varied by this experiment."""
    selector = {
        "cache": "NS_M18_RAGE128PS_3D_RESOURCE_CACHE",
        "defer": "NS_M18_RAGE128PS_3D_DEFER",
        "async": "NS_M18_RAGE128PS_3D_ASYNC",
        "chain": "NS_M18_RAGE128PS_3D_ASYNC_CHAIN",
    }[treatment]
    return controls[selector]


def normalize_claim_class(summary: dict[str, object]) -> dict[str, object]:
    """Return schema-4 claim flags derived from the recorded host condition."""
    normalized = dict(summary)
    if normalized.get("host_condition") == "busy-observed":
        contended = bool(normalized.get("contended_viewport_pacing_claim"))
        normalized["viewport_pacing_claim"] = False
        normalized["end_to_end_claim"] = False
        normalized["contended_viewport_pacing_claim"] = contended
        normalized["claim_class_normalized"] = True
    return normalized


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--slot", type=int, default=4)
    parser.add_argument("--runs-per-arm", type=int, default=3, choices=(3,))
    parser.add_argument("--idle-seconds", type=float, default=20.0)
    parser.add_argument("--max-other-cpu", type=float, default=100.0)
    parser.add_argument("--wait-seconds", type=float, default=1800.0)
    parser.add_argument("--artifact-dir", type=Path)
    parser.add_argument("--aa-calibration", action="store_true")
    parser.add_argument("--treatment", choices=("cache", "defer", "async", "chain"),
                        default="cache")
    parser.add_argument("--calibration-cache", choices=("0", "1"), default="1")
    parser.add_argument("--calibration-defer", choices=("0", "1"), default="1")
    parser.add_argument("--calibration-chain", choices=("0", "1"), default="1")
    parser.add_argument("--baseline-summary", type=Path)
    parser.add_argument("--busy-host", action="store_true",
                        help="measure counterbalanced arms under observed contention")
    parser.add_argument(
        "--busy-pair-admission-seconds", type=float,
        default=BUSY_PAIR_ADMISSION_SECONDS,
        help=("continuous foreign-emulator-free window before each busy-host "
              "pair; ordinary CPU remains admitted (default: 20)"))
    parser.add_argument("--normalize-summary", type=Path,
                        help="write a claim-class-normalized copy and exit")
    args = parser.parse_args()

    if args.busy_pair_admission_seconds < 0:
        parser.error("--busy-pair-admission-seconds must be non-negative")

    if args.normalize_summary is not None:
        try:
            source = json.loads(args.normalize_summary.read_text())
        except (OSError, json.JSONDecodeError) as exc:
            parser.error(f"summary is unreadable: {exc}")
        if not isinstance(source, dict) or source.get("schema_version") != 4:
            parser.error("summary is not a schema-4 Metal result")
        normalized = normalize_claim_class(source)
        output = args.normalize_summary.with_name("summary.normalized.json")
        output.write_text(json.dumps(normalized, indent=2, sort_keys=True) + "\n")
        print(f"normalized summary: {output}")
        return 0

    experiment = time.strftime("%Y%m%d-%H%M%S")
    kind = "aa" if args.aa_calibration else "ab"
    artifact_dir = (args.artifact_dir or HERE / "artifacts" /
                    f"rage128ps-metal-{args.treatment}-{kind}-{experiment}")
    if artifact_dir.exists():
        parser.error(f"artifact directory already exists: {artifact_dir}")
    artifact_dir.mkdir(parents=True)
    if not BINARY.is_file():
        parser.error(f"configured SheepShaver binary is absent: {BINARY}")
    binary_sha256 = sha256(BINARY)
    baseline_error = ("" if args.aa_calibration else
                      baseline_problem(args.baseline_summary, binary_sha256,
                                       args.treatment, args.busy_host))
    if baseline_error:
        parser.error(baseline_error)
    schedule = ab_schedule(args.runs_per_arm, "timing")
    records: list[dict[str, object]] = []
    attempts: list[dict[str, object]] = []
    lease = HostExclusiveLease(
        idle_seconds=args.idle_seconds,
        max_other_cpu=args.max_other_cpu,
        wait_seconds=args.wait_seconds,
        admit_busy=args.busy_host,
    )
    failure = ""
    frame_pacing_seconds = (BUSY_FRAME_PACING_SECONDS if args.busy_host else
                            FRAME_PACING_SECONDS)
    try:
        with lease:
            for index, arm in enumerate(schedule):
                if args.busy_host and index % 2 == 0:
                    wait_for_busy_pair_admission(
                        lease, index // 2 + 1,
                        args.busy_pair_admission_seconds, args.wait_seconds)
                if sha256(BINARY) != binary_sha256:
                    failure = "SheepShaver binary changed during the batch"
                    break
                controls = treatment_controls(
                    args.treatment, arm, args.aa_calibration,
                    args.calibration_cache, args.calibration_defer,
                    args.calibration_chain)
                cache = controls["NS_M18_RAGE128PS_3D_RESOURCE_CACHE"]
                defer = controls["NS_M18_RAGE128PS_3D_DEFER"]
                command = [
                    sys.executable, str(CENSUS), "deus-ex",
                    "--slot", str(args.slot), "--fast-iteration",
                    "--hold-seconds", "2",
                    "--frame-pacing-seconds", str(frame_pacing_seconds),
                    "--close-game-before-shutdown",
                ]
                env = dict(os.environ)
                env.update({
                    "NS_M18_RAGE128PS_3D_BACKEND": "metal",
                    "NS_M18_RAGE128PS_FRAME_LIFECYCLE": "1",
                    REQUIRE_HEARTBEAT_QUIET_ENV: "1",
                })
                env.update(controls)
                accepted = False
                for attempt in range(1, PRE_TREATMENT_RETRIES + 2):
                    suffix = "" if attempt == 1 else f"-attempt{attempt}"
                    child_log = artifact_dir / \
                        f"{index + 1:02d}-{arm}{suffix}.log"
                    started = time.monotonic()
                    runtime_start = int(
                        lease.evidence.get("runtime_sample_count", 0))
                    with child_log.open("w") as output:
                        process = subprocess.Popen(
                            # Match game-lifecycle-gate's ROM and Trampoline lookup.
                            command, cwd=SHEEPSHAVER.parent, env=env,
                            stdout=output, stderr=subprocess.STDOUT,
                            start_new_session=True,
                        )
                        try:
                            code = process.wait()
                        except BaseException:
                            try:
                                os.killpg(process.pid, signal.SIGTERM)
                            except ProcessLookupError:
                                pass
                            try:
                                process.wait(timeout=10)
                            except subprocess.TimeoutExpired:
                                try:
                                    os.killpg(process.pid, signal.SIGKILL)
                                except ProcessLookupError:
                                    pass
                                process.wait()
                            raise
                    wall_s = time.monotonic() - started
                    stdout = child_log.read_text(errors="replace")
                    run_dir, fields, defer_fields, async_fields = \
                        parse_child(stdout)
                    boot_log_receipts = (
                        fast_path.receipts(
                            (run_dir / "boot.log").read_text(errors="replace"),
                            runner=f"rage128ps-metal-ab ({args.treatment}/{arm})",
                        )
                        if run_dir is not None and (run_dir / "boot.log").is_file()
                        else None
                    )
                    pacing = parse_frame_pacing(stdout)
                    binary_unchanged = sha256(BINARY) == binary_sha256
                    semantic = (
                        "RAGE128PS_LAUNCH_STAGE stage=game-viewport" in stdout and
                        "RAGE128PS_FINAL_VISUAL state=rendered" in stdout and
                        "NS_JIT_NO_HEARTBEAT=1" in stdout and
                        "NS_TIME_SCALE=1" in stdout)
                    mechanism_valid = (
                        resource_valid(fields, cache)
                        if args.treatment == "cache" else
                        async_resource_valid(
                            fields, defer_fields, async_fields,
                            controls["NS_M18_RAGE128PS_3D_ASYNC"],
                            controls["NS_M18_RAGE128PS_3D_ASYNC_CHAIN"])
                        if args.treatment in ("async", "chain") else
                        defer_resource_valid(fields, defer_fields, defer))
                    valid = bool(
                        code == 0 and semantic and binary_unchanged and
                        mechanism_valid and
                        frame_pacing_valid(pacing, frame_pacing_seconds))
                    retryable = bool(
                        args.treatment in ("async", "chain") and not valid and
                        attempt <= PRE_TREATMENT_RETRIES and
                        binary_unchanged and pre_treatment_crash_retryable(
                            code, stdout, run_dir, fields, defer_fields,
                            async_fields))
                    record = {
                        "index": index + 1, "attempt": attempt, "arm": arm,
                        "treatment": args.treatment,
                        "treatment_value": selected_treatment_value(
                            args.treatment, controls),
                        "cache": cache, "defer": defer,
                        "exit": code, "wall_s": wall_s,
                        "run_dir": str(run_dir or ""),
                        "resource": fields, "defer_report": defer_fields,
                        "async_report": async_fields,
                        "semantic_controls": semantic,
                        "frame_pacing": pacing,
                        "binary_unchanged": binary_unchanged,
                        "mechanism_valid": mechanism_valid,
                        "valid": valid, "retryable": retryable,
                        "us_per_call": float(
                            fields.get("timing_handled_us_per_call", "0")),
                        "updates_per_s": float(
                            pacing.get("updates_per_s", "0")),
                    }
                    if boot_log_receipts is not None:
                        record["bootLogReceipts"] = boot_log_receipts
                    if args.busy_host:
                        runtime = lease.evidence.get("runtime_samples", [])
                        record["busy_host_load"] = busy_load_summary(
                            [sample for sample in runtime
                             if isinstance(sample, dict) and
                             int(sample.get("ordinal", 0)) > runtime_start]
                            if isinstance(runtime, list) else [])
                    attempts.append(record)
                    print("RAGE128PS_METAL_AB " +
                          json.dumps(record, sort_keys=True), flush=True)
                    if valid:
                        records.append(record)
                        accepted = True
                        break
                    if retryable:
                        print(
                            f"RAGE128PS_METAL_AB_RETRY position={index + 1} "
                            f"arm={arm} failed_attempt={attempt} "
                            "reason=pre-treatment-sigsegv",
                            flush=True)
                        continue
                    records.append(record)
                    failure = (
                        f"arm {index + 1} ({arm}) attempt {attempt} "
                        "failed closed")
                    break
                if not accepted:
                    break
                if args.busy_host:
                    pair_problem = completed_busy_pair_problem(records)
                    if pair_problem:
                        # Later positions cannot repair an already completed
                        # adjacent pair. Stop before more authentic boots so an
                        # impossible qualification does not waste guest work.
                        failure = pair_problem
                        break
    except (TimeoutError, RuntimeError) as exc:
        failure = str(exc)

    comparison = paired_reduction(records)
    pacing_comparison = paired_frame_pacing(records)
    busy_load_comparison = paired_busy_load(records) if args.busy_host else {}
    complete = len(records) == len(schedule) and all(
        bool(record["valid"]) for record in records)
    max_cv = max((float(summary.get("cv_pct", 100.0))
                  for summary in comparison["arms"].values()), default=100.0)
    timing_applicable = args.treatment == "cache"
    timing_qualified = timing_applicable and complete and max_cv < 15.0
    mechanism_qualified = complete and (
        timing_qualified if timing_applicable else
        all(bool(record.get("mechanism_valid")) for record in records))
    pacing_max_cv = max((float(summary.get("cv_pct", 100.0))
                         for summary in pacing_comparison["arms"].values()),
                        default=100.0)
    pacing_qualified = complete and pacing_max_cv < 15.0
    busy_host_qualified = bool(
        args.busy_host and complete and busy_load_comparison.get("qualified") and
        not lease.evidence.get("evidence_error"))
    reasons = [] if complete else [failure or "batch incomplete"]
    if complete and timing_applicable and max_cv >= 15.0:
        reasons.append(f"platform-attempt CV {max_cv:.2f}% >= 15%")
    if complete and pacing_max_cv >= 15.0:
        reasons.append(f"viewport pacing CV {pacing_max_cv:.2f}% >= 15%")
    if args.busy_host and complete and not busy_host_qualified:
        reasons.append("adjacent arms did not observe balanced busy-host load")
    visible_claim = viewport_pacing_claim(
        pacing_comparison, pacing_qualified and
        (busy_host_qualified if args.busy_host else True), args.aa_calibration)
    if complete and not args.aa_calibration and not visible_claim:
        if pacing_comparison.get("all_pairs_favor_treatment") is not True:
            reasons.append("viewport pacing pair direction is not unanimous")
        if float(pacing_comparison.get("median_improvement_pct", 0.0)) < \
                PRACTICAL_EFFECT_FLOOR_PCT:
            reasons.append(
                "viewport pacing improvement is below the 5% practical floor")
    baseline_qualified = (mechanism_qualified and pacing_qualified and
                          (busy_host_qualified if args.busy_host else True))
    summary: dict[str, object] = {
        "schema_version": 4,
        "experiment_id": experiment,
        "binary": str(BINARY),
        "binary_sha256": binary_sha256,
        "experiment_kind": kind,
        "treatment": args.treatment,
        "calibration_cache": args.calibration_cache if args.aa_calibration else None,
        "calibration_defer": args.calibration_defer if args.aa_calibration else None,
        "calibration_chain": args.calibration_chain if args.aa_calibration else None,
        "baseline_summary": str(args.baseline_summary or ""),
        "schedule": list(schedule),
        "records": records,
        "attempts": attempts,
        "comparison": comparison,
        "frame_pacing_comparison": pacing_comparison,
        "host_condition": "busy-observed" if args.busy_host else "quiet-exclusive",
        "frame_pacing_seconds": frame_pacing_seconds,
        "busy_host_load_comparison": busy_load_comparison,
        "busy_host_qualification": (
            "qualified" if busy_host_qualified else "non_qualifying")
            if args.busy_host else "not_applicable",
        "complete": complete,
        "platform_timing_applicable": timing_applicable,
        "timing_qualified": timing_qualified,
        "mechanism_qualified": mechanism_qualified,
        "baseline_qualification": ("qualified" if baseline_qualified else
                                   "non_qualifying") if args.aa_calibration else
                                  "bound",
        "frame_pacing_qualification": (
            "qualified" if pacing_qualified else "non_qualifying")
            if args.aa_calibration else "bound",
        "qualification_reasons": reasons,
        "mechanism_claim": mechanism_qualified and not args.aa_calibration,
        # Busy-host evidence is intentionally a narrower claim class. Do not
        # let a contended result inherit the generic/quiet-host flags merely
        # because both use the same authenticated viewport observable.
        "viewport_pacing_claim": visible_claim and not args.busy_host,
        "end_to_end_claim": visible_claim and not args.busy_host,
        "performance_claim": False,
        "contended_viewport_pacing_claim": visible_claim if args.busy_host else False,
        "truth_boundary": (
            "Deus Ex viewport changed-scanout presentation cadence plus Metal "
            "platform-attempt time; not engine FPS or general acceleration"
            if timing_applicable else
            "Deus Ex viewport changed-scanout presentation cadence plus exact "
            "deferred/batched-draw and, for async/chain treatment, submit/retire "
            "conservation; not engine FPS, per-draw timing, or general "
            "acceleration"),
        "failure": failure,
    }
    if args.busy_host:
        summary["host_exclusive"] = dict(lease.evidence)
        summary["host_exclusive_qualified"] = False
        problem = "" if busy_host_qualified else \
            "busy-host observation or pair balance did not qualify"
    else:
        problem = apply_host_exclusive_evidence(summary, dict(lease.evidence))
    if problem:
        summary["mechanism_claim"] = False
        summary["viewport_pacing_claim"] = False
        summary["end_to_end_claim"] = False
        if args.aa_calibration:
            summary["baseline_qualification"] = "non_qualifying"
            summary["frame_pacing_qualification"] = "non_qualifying"
    (artifact_dir / "host-exclusive.json").write_text(
        json.dumps(lease.evidence, indent=2, sort_keys=True) + "\n")
    (artifact_dir / "summary.json").write_text(
        json.dumps(summary, indent=2, sort_keys=True) + "\n")
    print(f"summary: {artifact_dir / 'summary.json'}", flush=True)
    passed = (summary["baseline_qualification"] == "qualified"
              if args.aa_calibration else
              summary["contended_viewport_pacing_claim"] if args.busy_host else
              summary["viewport_pacing_claim"])
    return 0 if passed else 4


if __name__ == "__main__":
    raise SystemExit(main())
