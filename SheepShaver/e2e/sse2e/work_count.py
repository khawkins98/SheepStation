"""Shared work-count A/B parsing, fast-path verification, and j2i cluster matching.

Layer 2 helper (imports only Python stdlib and Layer-1 ``sse2e.fast_path`` / ``ss-fastpath.py``).
"""
from __future__ import annotations

import importlib.util
from pathlib import Path
import re
import statistics
import sys
from typing import Any, Mapping, Sequence

from sse2e import fast_path

TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
SS_FASTPATH_PATH = TOOLS_DIR / "diagnostics" / "ss-fastpath.py"

READY_WORK_RE = re.compile(
    r"^\[READY-WORK\] blocks=(\d+) comp=(\d+) jNK=(\d+) jDR=(\d+) "
    r"jRAM=(\d+) jARN=(\d+) j2i=(\d+)\b",
    re.M,
)
READY_INSN_RE = re.compile(
    r"^\[READY-INSN\] instructions=(\d+) cycles=(\d+)\b",
    re.M,
)
DISPATCH_OBSERVE_READY_RE = re.compile(
    r"^\[DISPATCH-OBSERVE\] ready mask=0x([0-9a-fA-F]+) forced=(\d+)\b",
    re.M,
)
ILOOKUP_RE = re.compile(
    r"^\[JIT-ILOOKUP\] phase=(ready|exit) armed=(\d+)\b.*?\bhits=(\d+)\b",
    re.M,
)
ILOOKUP_ARENA_RE = re.compile(
    r"^\[JIT-ILOOKUP-ARENA\] phase=(ready|exit) armed=(\d+)\b.*?\bhits=(\d+)\b"
    r"(?:.*?\bbcctr_hits=(\d+)\b)?",
    re.M,
)
ILOOKUP_RAM_RE = re.compile(
    r"^\[JIT-ILOOKUP-RAM\] phase=(ready|exit) armed=(\d+)\b.*?\bhits=(\d+)\b"
    r"(?:.*?\bhits_ir0=(\d+)\b)?",
    re.M,
)

ILOOKUP_HIT_FIELDS = (
    "rom_hits",
    "arena_hits",
    "arena_bcctr_hits",
    "ram_hits",
    "ram_ir0_hits",
)

# Boot-mode j2i clusters documented in docs/dev/HOW-WE-WORK.md (~8,675 / ~8,750 / ~8,800).
J2I_CLUSTERS = (8675, 8750, 8800)
J2I_NAMED_WINDOW_MIN = 8635
J2I_NAMED_WINDOW_MAX = 8880
J2I_NAMED_CUTOFF_LOW = 8712
J2I_NAMED_CUTOFF_MID = 8775
J2I_OTHER_MAX_SPREAD = 40


def _load_ss_fastpath():
    module = sys.modules.get("_sse2e_ss_fastpath")
    if module is not None:
        return module
    spec = importlib.util.spec_from_file_location("_sse2e_ss_fastpath", SS_FASTPATH_PATH)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load ss-fastpath.py from {SS_FASTPATH_PATH}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    sys.modules["_sse2e_ss_fastpath"] = module
    return module


def classify_fastpath(log_text: str) -> dict[str, Any]:
    """Classify JIT dispatch fast-path state using ``ss-fastpath.py``."""
    ss_fp = _load_ss_fastpath()
    classified = dict(ss_fp.classify(log_text))
    receipt = fast_path.receipts(log_text, runner="work-ab", best_effort_warning=True)
    # Also parse [DISPATCH-OBSERVE] ready line if emitted so g_dispatch_observe_mask != 0
    # is caught even before exit.
    obs_matches = list(DISPATCH_OBSERVE_READY_RE.finditer(log_text))
    if obs_matches:
        last_obs = obs_matches[-1]
        mask = int(last_obs.group(1), 16)
        forced = int(last_obs.group(2))
        classified["dispatch_observe_mask"] = mask
        classified["dispatch_observe_forced"] = forced
        classified["dispatch_observe_mask_zero"] = (mask == 0 and forced == 0)
    else:
        classified["dispatch_observe_mask"] = None
        classified["dispatch_observe_forced"] = None
        classified["dispatch_observe_mask_zero"] = None
    classified["exit_line"] = receipt.get("jitFastPathLine")
    return classified


def parse_ready_work(log_text: str) -> dict[str, int] | None:
    """Parse the last ``[READY-WORK]`` line into integer counters."""
    matches = list(READY_WORK_RE.finditer(log_text))
    if not matches:
        return None
    m = matches[-1]
    return {
        "blocks": int(m.group(1)),
        "comp": int(m.group(2)),
        "jNK": int(m.group(3)),
        "jDR": int(m.group(4)),
        "jRAM": int(m.group(5)),
        "jARN": int(m.group(6)),
        "j2i": int(m.group(7)),
    }


def parse_ready_insn(log_text: str) -> dict[str, int] | None:
    """Parse the last numeric ``[READY-INSN]`` line."""
    matches = list(READY_INSN_RE.finditer(log_text))
    if not matches:
        return None
    m = matches[-1]
    return {
        "ri_instructions": int(m.group(1)),
        "ri_cycles": int(m.group(2)),
    }


def parse_ilookup_counters(log_text: str) -> dict[str, dict[str, int]]:
    """Parse and sum all 5 ``[JIT-ILOOKUP*]`` hit counters per phase (ready / exit)."""
    phases: dict[str, dict[str, int]] = {}

    def _phase(name: str) -> dict[str, int]:
        return phases.setdefault(name, {field: 0 for field in ILOOKUP_HIT_FIELDS})

    for m in ILOOKUP_RE.finditer(log_text):
        _phase(m.group(1))["rom_hits"] = int(m.group(3))
    for m in ILOOKUP_ARENA_RE.finditer(log_text):
        entry = _phase(m.group(1))
        entry["arena_hits"] = int(m.group(3))
        entry["arena_bcctr_hits"] = int(m.group(4) or 0)
    for m in ILOOKUP_RAM_RE.finditer(log_text):
        entry = _phase(m.group(1))
        entry["ram_hits"] = int(m.group(3))
        entry["ram_ir0_hits"] = int(m.group(4) or 0)

    for entry in phases.values():
        entry["total_hits"] = sum(entry[field] for field in ILOOKUP_HIT_FIELDS)
    return phases


def j2i_cluster(j2i: int) -> str:
    """Map a ``[READY-WORK] j2i=`` count to its boot-mode cluster."""
    if J2I_NAMED_WINDOW_MIN <= j2i <= J2I_NAMED_WINDOW_MAX:
        if j2i <= J2I_NAMED_CUTOFF_LOW:
            return "~8675"
        if j2i <= J2I_NAMED_CUTOFF_MID:
            return "~8750"
        return "~8800"
    bucket = round(j2i / 50) * 50
    return f"other:{bucket}"


def check_j2i_clusters_match(j2i_values: Sequence[int]) -> tuple[bool, list[str], str | None]:
    """Require all runs across A/B arms to fall in the same ``j2i`` boot-mode cluster."""
    if not j2i_values:
        return False, [], None
    clusters = [j2i_cluster(int(value)) for value in j2i_values]
    unique = set(clusters)
    if len(unique) != 1:
        return False, clusters, None
    matched = clusters[0]
    if matched.startswith("other:") and (max(j2i_values) - min(j2i_values)) > J2I_OTHER_MAX_SPREAD:
        return False, clusters, None
    return True, clusters, matched


def collect_boot_work_metrics(log_text: str) -> dict[str, Any]:
    """Collect work counters, fast-path state, and j2i cluster from one boot log."""
    ready_work = parse_ready_work(log_text)
    ready_insn = parse_ready_insn(log_text)
    ilookup = parse_ilookup_counters(log_text)
    fastpath = classify_fastpath(log_text)

    ready_ilookup = ilookup.get("ready")
    exit_ilookup = ilookup.get("exit")
    ready_hits = int(ready_ilookup["total_hits"]) if ready_ilookup is not None else None
    exit_hits = int(exit_ilookup["total_hits"]) if exit_ilookup is not None else None

    ready_blocks = ready_work["blocks"] if ready_work is not None else None
    ready_total_work = (
        ready_blocks + ready_hits
        if ready_blocks is not None and ready_hits is not None
        else None
    )
    j2i_value = ready_work["j2i"] if ready_work is not None else None
    cluster = j2i_cluster(j2i_value) if j2i_value is not None else None
    ri_instructions = ready_insn["ri_instructions"] if ready_insn is not None else None

    reasons: list[str] = []
    if ready_work is None:
        reasons.append("missing [READY-WORK] receipt (is NS_READY_CPU=1 armed?)")
    if ready_ilookup is None:
        reasons.append("missing [JIT-ILOOKUP*] phase=ready counters")
    if ri_instructions is None:
        reasons.append("missing [READY-INSN] proc_pid_rusage ri_instructions")
    if fastpath.get("state") != "LIVE":
        held = ",".join(fastpath.get("held") or [])
        suffix = f" held={held}" if held else ""
        reasons.append(f"JIT fast path is {fastpath.get('state')}{suffix}, expected LIVE")
    if fastpath.get("dispatch_observe_mask_zero") is False:
        reasons.append(
            f"g_dispatch_observe_mask was non-zero at READY "
            f"(mask=0x{fastpath['dispatch_observe_mask']:016x}, "
            f"forced={fastpath['dispatch_observe_forced']})"
        )

    return {
        "ready_work": ready_work,
        "ready_work_blocks": ready_blocks,
        "j2i": j2i_value,
        "j2i_cluster": cluster,
        "ready_insn": ready_insn,
        "ri_instructions": ri_instructions,
        "ilookup": ilookup,
        "ready_ilookup_hits": ready_hits,
        "exit_ilookup_hits": exit_hits,
        "ready_total_work": ready_total_work,
        "fastpath": fastpath,
        "fastpath_state": fastpath.get("state"),
        "qualified": not reasons,
        "reasons": reasons,
    }


def _metric_summary(values: Sequence[float | int]) -> dict[str, float | int]:
    if not values:
        return {}
    floats = [float(v) for v in values]
    mean = statistics.fmean(floats)
    return {
        "n": len(floats),
        "median": statistics.median(floats),
        "mean": mean,
        "min": min(floats),
        "max": max(floats),
        "cv_pct": (100.0 * statistics.pstdev(floats) / mean
                   if len(floats) > 1 and mean else 0.0),
    }


def summarize_work_ab(
    arm_records: Mapping[str, Sequence[Mapping[str, Any]]],
    *,
    arm_keys: tuple[str, str] = ("off", "on"),
) -> dict[str, Any]:
    """Summarize and qualify a two-arm work-count A/B comparison."""
    left_key, right_key = arm_keys
    reasons: list[str] = []
    fastpath_states: dict[str, list[str]] = {left_key: [], right_key: []}
    j2i_values: list[int] = []
    per_arm_j2i: dict[str, list[int]] = {left_key: [], right_key: []}

    metric_names = (
        "ready_work_blocks",
        "ready_ilookup_hits",
        "ready_total_work",
        "exit_ilookup_hits",
        "ri_instructions",
        "j2i",
    )
    arm_stats: dict[str, dict[str, dict[str, float | int]]] = {left_key: {}, right_key: {}}

    for arm in arm_keys:
        records = list(arm_records.get(arm, ()))
        if not records:
            reasons.append(f"arm {arm} has no work-count records")
            continue
        buckets: dict[str, list[float]] = {name: [] for name in metric_names}
        for idx, rec in enumerate(records, 1):
            state = str(rec.get("fastpath_state") or "UNMEASURED")
            fastpath_states[arm].append(state)
            if state != "LIVE":
                reasons.append(f"arm {arm} run {idx} JIT fast path was {state} (expected LIVE)")
            fp = rec.get("fastpath")
            if isinstance(fp, Mapping) and fp.get("dispatch_observe_mask_zero") is False:
                reasons.append(f"arm {arm} run {idx} g_dispatch_observe_mask != 0")
            if rec.get("ready_work_blocks") is None:
                reasons.append(f"arm {arm} run {idx} missing [READY-WORK] blocks")
            if rec.get("ready_ilookup_hits") is None:
                reasons.append(f"arm {arm} run {idx} missing [JIT-ILOOKUP*] phase=ready hits")
            if rec.get("ri_instructions") is None:
                reasons.append(f"arm {arm} run {idx} missing [READY-INSN] ri_instructions")
            j2i_val = rec.get("j2i")
            if isinstance(j2i_val, int) and not isinstance(j2i_val, bool):
                j2i_values.append(j2i_val)
                per_arm_j2i[arm].append(j2i_val)
            else:
                reasons.append(f"arm {arm} run {idx} missing [READY-WORK] j2i")
            for name in metric_names:
                val = rec.get(name)
                if isinstance(val, (int, float)) and not isinstance(val, bool):
                    buckets[name].append(float(val))
        for name, vals in buckets.items():
            if vals:
                arm_stats[arm][name] = _metric_summary(vals)

    expected_total = sum(len(arm_records.get(arm, ())) for arm in arm_keys)
    j2i_matched = False
    j2i_clusters_list: list[str] = []
    matched_cluster: str | None = None
    if len(j2i_values) == expected_total and expected_total > 0:
        j2i_matched, j2i_clusters_list, matched_cluster = check_j2i_clusters_match(j2i_values)
        if not j2i_matched:
            reasons.append(
                f"j2i boot-mode cluster mismatch across arms: "
                f"{ {k: per_arm_j2i[k] for k in arm_keys} } -> clusters={sorted(set(j2i_clusters_list))}"
            )
    else:
        j2i_clusters_list = [j2i_cluster(v) for v in j2i_values]

    comparisons: dict[str, dict[str, float]] = {}
    for name in ("ready_work_blocks", "ready_ilookup_hits", "ready_total_work", "exit_ilookup_hits", "ri_instructions"):
        left_stat = arm_stats[left_key].get(name)
        right_stat = arm_stats[right_key].get(name)
        if left_stat and right_stat and left_stat.get("median"):
            a_med = float(left_stat["median"])
            b_med = float(right_stat["median"])
            comparisons[name] = {
                f"{left_key}_median": a_med,
                f"{right_key}_median": b_med,
                "delta": b_med - a_med,
                "delta_pct": round((b_med - a_med) / a_med * 100.0, 3),
            }

    # Deduplicate reasons while preserving order.
    deduped_reasons = list(dict.fromkeys(reasons))
    return {
        "qualified": not deduped_reasons,
        "reasons": deduped_reasons,
        "arms": arm_stats,
        "comparisons": comparisons,
        "fastpath_states": fastpath_states,
        "j2i_by_arm": per_arm_j2i,
        "j2i_clusters": j2i_clusters_list,
        "j2i_matched_cluster": matched_cluster,
        "j2i_clusters_matched": j2i_matched,
    }
