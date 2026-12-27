#!/usr/bin/env python3
"""Issue #205 Section 4 QuickDraw patterned-fill measurement parser and analyzer.

Pure standard-library module (no e2e venv or macOS-only imports) that:
  1. Parses [SHEEPSTATION-QD2D] pattern_snapshot / pattern_bucket lines from
     boot.log and enforces exact count/pixel/reject_ns conservation.
  2. Subtracts startup snapshots from steady-state interaction snapshots
     (strictly separating boot/startup from repeated Finder or drawing-app
     interactions and refusing non-monotonic regressions).
  3. Parses clean-room QdPatternMeasure guest journals, verifies guard-ring and
     work-count invariants, and enforces bit-exact cross-arm pixel parity.
  4. Computes median, IQR, and MAD across repeats, separates host rejection
     overhead from actual guest QuickDraw fallback drawing cost, and produces
     an evidence-backed prototype-vs-defer recommendation.
"""
from __future__ import annotations

from dataclasses import dataclass
import math
import re
import statistics
from typing import Any

SIZE_BUCKETS = ("tiny", "small", "medium", "large")
PATTERN_KINDS = ("mono_1bit", "color_pixpat", "rgb_dither", "other")
TRANSFER_MODES = (
    "patCopy",
    "patOr",
    "patXor",
    "patBic",
    "notPatCopy",
    "notPatOr",
    "notPatXor",
    "notPatBic",
    "other",
)

PATTERN_SNAPSHOT_RE = re.compile(
    r"^\[SHEEPSTATION-QD2D\] pattern_snapshot phase=(\S+) epoch=(\d+) "
    r"attempts_fillrect=(\d+) admitted_fillrect=(\d+) completed_fillrect=(\d+) "
    r"pixels_fillrect=(\d+) attempts_bitblt=(\d+) completed_bitblt=(\d+) "
    r"pixels_bitblt=(\d+) shape_fill_count=(\d+) shape_fill_pixels=(\d+) "
    r"shape_fill_ns=(\d+) "
    r"solid_admitted=\{(\d+),(\d+),(\d+),(\d+)\} "
    r"solid_admitted_px=\{(\d+),(\d+),(\d+),(\d+)\} "
    r"solid_declined=\{(\d+),(\d+),(\d+),(\d+)\} "
    r"solid_declined_px=\{(\d+),(\d+),(\d+),(\d+)\}$",
    re.M,
)

PATTERN_BUCKET_RE = re.compile(
    r"^\[SHEEPSTATION-QD2D\] pattern_bucket phase=(\S+) epoch=(\d+) "
    r"pat=(\S+) mode=(\S+) size=(\S+) count=(\d+) pixels=(\d+) reject_ns=(\d+)$",
    re.M,
)

JOURNAL_ROUTE_RE = re.compile(
    r"^INFO ROUTE route=(\S+) model=(.+) features=(0x[0-9a-fA-F]+)$", re.M
)
JOURNAL_MODE_RE = re.compile(
    r"^INFO MODE depth=(\d+) mode=(\d+)x(\d+) rowBytes=(\d+) "
    r"baseAddr=(0x[0-9a-fA-F]+) win_origin=\((-?\d+),(-?\d+)\)$",
    re.M,
)
JOURNAL_CASE_RE = re.compile(
    r"^(PASS|FAIL) CASE (\S+) pat_class=(\S+) mode=(\S+) size=(\S+) "
    r"w=(\d+) h=(\d+) ops_per_rep=(\d+) reps=(\d+) "
    r"total_ops=(\d+) total_pixels=(\d+) "
    r"rep_us=([0-9,]+) rep_ticks=([0-9,]+) "
    r"rgb24=(0x[0-9a-fA-F]+) raw32=(0x[0-9a-fA-F]+) guard_bad=(\d+)$",
    re.M,
)
JOURNAL_SUMMARY_RE = re.compile(
    r"^SUMMARY probe=(pass|fail) depth=(\d+) mode=(\d+)x(\d+) cases=(\d+) repeats=(\d+)$",
    re.M,
)


def _percentile(sorted_vals: list[float], p: float) -> float:
    """Linear-interpolated percentile (type 7 / NumPy default) on sorted values."""
    n = len(sorted_vals)
    if n == 1:
        return sorted_vals[0]
    pos = (n - 1) * p
    lo = int(math.floor(pos))
    hi = int(math.ceil(pos))
    if lo == hi:
        return sorted_vals[lo]
    frac = pos - lo
    return sorted_vals[lo] + frac * (sorted_vals[hi] - sorted_vals[lo])


def summarize_spread(values: list[float]) -> dict[str, Any]:
    """Compute median, IQR (Q3-Q1), MAD, mean, min, and max for numeric repeats."""
    if not values:
        raise ValueError("summarize_spread requires at least one sample")
    xs = [float(v) for v in values]
    s = sorted(xs)
    med = statistics.median(s)
    q1 = _percentile(s, 0.25)
    q3 = _percentile(s, 0.75)
    iqr = q3 - q1
    mad = statistics.median([abs(v - med) for v in s])
    mad_pct = (mad / abs(med) * 100.0) if med else 0.0
    iqr_pct = (iqr / abs(med) * 100.0) if med else 0.0
    return {
        "n": len(xs),
        "values": xs,
        "median": round(med, 3),
        "q1": round(q1, 3),
        "q3": round(q3, 3),
        "iqr": round(iqr, 3),
        "iqr_pct": round(iqr_pct, 3),
        "mad": round(mad, 3),
        "mad_pct": round(mad_pct, 3),
        "mean": round(statistics.fmean(xs), 3),
        "min": round(s[0], 3),
        "max": round(s[-1], 3),
    }


def parse_pattern_snapshots(boot_log: str) -> list[dict[str, Any]]:
    """Parse ordered [SHEEPSTATION-QD2D] pattern_snapshot + pattern_bucket records.

    Returns a list of snapshots in log order and verifies exact conservation
    between each snapshot header and its accompanying pattern_bucket lines.
    """
    snapshots: list[dict[str, Any]] = []
    by_key: dict[tuple[str, int], dict[str, Any]] = {}

    for m in PATTERN_SNAPSHOT_RE.finditer(boot_log):
        phase = m.group(1)
        epoch = int(m.group(2))
        key = (phase, epoch)
        if key in by_key:
            raise ValueError(f"duplicate pattern_snapshot for phase={phase!r} epoch={epoch}")
        snap: dict[str, Any] = {
            "phase": phase,
            "epoch": epoch,
            "attempts_fillrect": int(m.group(3)),
            "admitted_fillrect": int(m.group(4)),
            "completed_fillrect": int(m.group(5)),
            "pixels_fillrect": int(m.group(6)),
            "attempts_bitblt": int(m.group(7)),
            "completed_bitblt": int(m.group(8)),
            "pixels_bitblt": int(m.group(9)),
            "shape_fill_count": int(m.group(10)),
            "shape_fill_pixels": int(m.group(11)),
            "shape_fill_ns": int(m.group(12)),
            "solid_admitted": {
                SIZE_BUCKETS[i]: int(m.group(13 + i)) for i in range(4)
            },
            "solid_admitted_px": {
                SIZE_BUCKETS[i]: int(m.group(17 + i)) for i in range(4)
            },
            "solid_declined": {
                SIZE_BUCKETS[i]: int(m.group(21 + i)) for i in range(4)
            },
            "solid_declined_px": {
                SIZE_BUCKETS[i]: int(m.group(25 + i)) for i in range(4)
            },
            "buckets": {},
        }
        snapshots.append(snap)
        by_key[key] = snap

    for m in PATTERN_BUCKET_RE.finditer(boot_log):
        phase = m.group(1)
        epoch = int(m.group(2))
        key = (phase, epoch)
        if key not in by_key:
            raise ValueError(
                f"orphan pattern_bucket without matching snapshot: phase={phase!r} epoch={epoch}"
            )
        pat = m.group(3)
        mode = m.group(4)
        size = m.group(5)
        if pat not in PATTERN_KINDS or mode not in TRANSFER_MODES or size not in SIZE_BUCKETS:
            raise ValueError(f"unknown pattern_bucket taxonomy: pat={pat!r} mode={mode!r} size={size!r}")
        bkey = f"{pat}|{mode}|{size}"
        snap = by_key[key]
        if bkey in snap["buckets"]:
            raise ValueError(f"duplicate pattern_bucket {bkey!r} for phase={phase!r} epoch={epoch}")
        snap["buckets"][bkey] = {
            "pat": pat,
            "mode": mode,
            "size": size,
            "count": int(m.group(6)),
            "pixels": int(m.group(7)),
            "reject_ns": int(m.group(8)),
        }

    # Verify strict conservation for every parsed snapshot.
    for snap in snapshots:
        b_cnt = sum(b["count"] for b in snap["buckets"].values())
        b_px = sum(b["pixels"] for b in snap["buckets"].values())
        b_ns = sum(b["reject_ns"] for b in snap["buckets"].values())
        if b_cnt != snap["shape_fill_count"]:
            raise ValueError(
                f"pattern_snapshot conservation failure (count): buckets={b_cnt} != "
                f"shape_fill_count={snap['shape_fill_count']} "
                f"(phase={snap['phase']} epoch={snap['epoch']})"
            )
        if b_px != snap["shape_fill_pixels"]:
            raise ValueError(
                f"pattern_snapshot conservation failure (pixels): buckets={b_px} != "
                f"shape_fill_pixels={snap['shape_fill_pixels']} "
                f"(phase={snap['phase']} epoch={snap['epoch']})"
            )
        if b_ns != snap["shape_fill_ns"]:
            raise ValueError(
                f"pattern_snapshot conservation failure (reject_ns): buckets={b_ns} != "
                f"shape_fill_ns={snap['shape_fill_ns']} "
                f"(phase={snap['phase']} epoch={snap['epoch']})"
            )
    return snapshots


def compute_snapshot_delta(before: dict[str, Any], after: dict[str, Any]) -> dict[str, Any]:
    """Subtract a startup/pre-window snapshot from a post-window snapshot.

    Refuses any non-monotonic counter regression (after < before).
    """
    scalar_fields = (
        "attempts_fillrect",
        "admitted_fillrect",
        "completed_fillrect",
        "pixels_fillrect",
        "attempts_bitblt",
        "completed_bitblt",
        "pixels_bitblt",
        "shape_fill_count",
        "shape_fill_pixels",
        "shape_fill_ns",
    )
    out: dict[str, Any] = {
        "from_phase": before["phase"],
        "from_epoch": before["epoch"],
        "to_phase": after["phase"],
        "to_epoch": after["epoch"],
    }
    for k in scalar_fields:
        diff = int(after[k]) - int(before[k])
        if diff < 0:
            raise ValueError(
                f"non-monotonic pattern snapshot delta for {k}: after={after[k]} < before={before[k]}"
            )
        out[k] = diff

    for map_key in ("solid_admitted", "solid_admitted_px", "solid_declined", "solid_declined_px"):
        out[map_key] = {}
        for sb in SIZE_BUCKETS:
            diff = int(after[map_key][sb]) - int(before[map_key][sb])
            if diff < 0:
                raise ValueError(
                    f"non-monotonic {map_key}[{sb}]: after={after[map_key][sb]} < before={before[map_key][sb]}"
                )
            out[map_key][sb] = diff

    all_bkeys = sorted(set(before["buckets"].keys()) | set(after["buckets"].keys()))
    delta_buckets: dict[str, dict[str, Any]] = {}
    for bkey in all_bkeys:
        b = before["buckets"].get(bkey)
        a = after["buckets"].get(bkey)
        b_cnt = b["count"] if b else 0
        b_px = b["pixels"] if b else 0
        b_ns = b["reject_ns"] if b else 0
        a_cnt = a["count"] if a else 0
        a_px = a["pixels"] if a else 0
        a_ns = a["reject_ns"] if a else 0
        if a_cnt < b_cnt or a_px < b_px or a_ns < b_ns:
            raise ValueError(
                f"non-monotonic pattern_bucket {bkey}: after=({a_cnt},{a_px},{a_ns}) < "
                f"before=({b_cnt},{b_px},{b_ns})"
            )
        dc = a_cnt - b_cnt
        dp = a_px - b_px
        dn = a_ns - b_ns
        if dc > 0 or dp > 0 or dn > 0:
            pat, mode, size = bkey.split("|")
            delta_buckets[bkey] = {
                "pat": pat,
                "mode": mode,
                "size": size,
                "count": dc,
                "pixels": dp,
                "reject_ns": dn,
            }
    out["buckets"] = delta_buckets
    # Conservation re-check on the delta itself.
    if sum(v["count"] for v in delta_buckets.values()) != out["shape_fill_count"]:
        raise ValueError("delta bucket count sum != shape_fill_count")
    if sum(v["pixels"] for v in delta_buckets.values()) != out["shape_fill_pixels"]:
        raise ValueError("delta bucket pixel sum != shape_fill_pixels")
    if sum(v["reject_ns"] for v in delta_buckets.values()) != out["shape_fill_ns"]:
        raise ValueError("delta bucket reject_ns sum != shape_fill_ns")
    return out


def extract_phase_windows(boot_log: str) -> tuple[dict[str, Any] | None, list[dict[str, Any]]]:
    """Extract startup baseline (first start snapshot) and each start->stop delta window."""
    snaps = parse_pattern_snapshots(boot_log)
    if not snaps:
        return None, []
    startup: dict[str, Any] | None = None
    pending_start: dict[str, Any] | None = None
    windows: list[dict[str, Any]] = []
    for snap in snaps:
        if snap["phase"] == "start":
            if startup is None:
                startup = snap
            pending_start = snap
        elif snap["phase"] == "stop":
            if pending_start is None:
                raise ValueError(f"pattern_snapshot phase=stop epoch={snap['epoch']} without preceding start")
            windows.append(compute_snapshot_delta(pending_start, snap))
            pending_start = None
    return startup, windows


def aggregate_pattern_deltas(deltas: list[dict[str, Any]]) -> dict[str, Any]:
    """Aggregate startup-subtracted deltas across repeated interaction windows."""
    if not deltas:
        raise ValueError("aggregate_pattern_deltas requires at least one window delta")
    all_bkeys = sorted({k for d in deltas for k in d["buckets"].keys()})
    bucket_summary: dict[str, dict[str, Any]] = {}
    for bkey in all_bkeys:
        pat, mode, size = bkey.split("|")
        counts = [float(d["buckets"].get(bkey, {}).get("count", 0)) for d in deltas]
        pixels = [float(d["buckets"].get(bkey, {}).get("pixels", 0)) for d in deltas]
        rns = [float(d["buckets"].get(bkey, {}).get("reject_ns", 0)) for d in deltas]
        bucket_summary[bkey] = {
            "pat": pat,
            "mode": mode,
            "size": size,
            "count": summarize_spread(counts),
            "pixels": summarize_spread(pixels),
            "reject_ns": summarize_spread(rns),
            "total_count": int(sum(counts)),
            "total_pixels": int(sum(pixels)),
            "total_reject_ns": int(sum(rns)),
        }

    # Also roll up by (pat, mode) ignoring size bucket for decision analysis.
    by_pat_mode: dict[str, dict[str, Any]] = {}
    for b in bucket_summary.values():
        pm = f"{b['pat']}|{b['mode']}"
        if pm not in by_pat_mode:
            by_pat_mode[pm] = {
                "pat": b["pat"],
                "mode": b["mode"],
                "per_window_counts": [0.0] * len(deltas),
                "per_window_pixels": [0.0] * len(deltas),
                "per_window_reject_ns": [0.0] * len(deltas),
            }
        for i in range(len(deltas)):
            by_pat_mode[pm]["per_window_counts"][i] += b["count"]["values"][i]
            by_pat_mode[pm]["per_window_pixels"][i] += b["pixels"]["values"][i]
            by_pat_mode[pm]["per_window_reject_ns"][i] += b["reject_ns"]["values"][i]
    pat_mode_summary: dict[str, dict[str, Any]] = {}
    for pm, rec in sorted(by_pat_mode.items()):
        pat_mode_summary[pm] = {
            "pat": rec["pat"],
            "mode": rec["mode"],
            "count": summarize_spread(rec["per_window_counts"]),
            "pixels": summarize_spread(rec["per_window_pixels"]),
            "reject_ns": summarize_spread(rec["per_window_reject_ns"]),
        }

    return {
        "n_windows": len(deltas),
        "attempts_fillrect": summarize_spread([float(d["attempts_fillrect"]) for d in deltas]),
        "completed_fillrect": summarize_spread([float(d["completed_fillrect"]) for d in deltas]),
        "pixels_fillrect": summarize_spread([float(d["pixels_fillrect"]) for d in deltas]),
        "attempts_bitblt": summarize_spread([float(d["attempts_bitblt"]) for d in deltas]),
        "completed_bitblt": summarize_spread([float(d["completed_bitblt"]) for d in deltas]),
        "pixels_bitblt": summarize_spread([float(d["pixels_bitblt"]) for d in deltas]),
        "shape_fill_count": summarize_spread([float(d["shape_fill_count"]) for d in deltas]),
        "shape_fill_pixels": summarize_spread([float(d["shape_fill_pixels"]) for d in deltas]),
        "shape_fill_ns": summarize_spread([float(d["shape_fill_ns"]) for d in deltas]),
        "solid_admitted_total": summarize_spread(
            [float(sum(d["solid_admitted"].values())) for d in deltas]
        ),
        "solid_admitted_px_total": summarize_spread(
            [float(sum(d["solid_admitted_px"].values())) for d in deltas]
        ),
        "solid_declined_total": summarize_spread(
            [float(sum(d["solid_declined"].values())) for d in deltas]
        ),
        "buckets": bucket_summary,
        "by_pat_mode": pat_mode_summary,
    }


def parse_pattern_measure_journal(
    journal: str, *, expected_w: int = 640, expected_h: int = 480
) -> dict[str, Any]:
    """Parse and validate a QdPatternMeasure guest journal."""
    for ln in journal.splitlines():
        s = ln.strip()
        if s.startswith("FAIL "):
            raise ValueError(f"QdPatternMeasure journal reported failure: {s}")

    rm = JOURNAL_ROUTE_RE.search(journal)
    mm = JOURNAL_MODE_RE.search(journal)
    sm = JOURNAL_SUMMARY_RE.search(journal)
    if not rm or not mm or not sm:
        raise ValueError("QdPatternMeasure journal missing INFO ROUTE, INFO MODE, or SUMMARY")
    if "PASS NEG_CONTROL mismatch_rejected=1 exact_accepted=1 " not in journal:
        raise ValueError("QdPatternMeasure journal missing PASS NEG_CONTROL receipt")
    if "PASS HANDSHAKE start=g done=title quit=q" not in journal:
        raise ValueError("QdPatternMeasure journal missing PASS HANDSHAKE receipt")

    depth = int(mm.group(1))
    mw, mh = int(mm.group(2)), int(mm.group(3))
    if depth != 32 or mw != expected_w or mh != expected_h:
        raise ValueError(
            f"QdPatternMeasure mode {mw}x{mh}x{depth} != expected {expected_w}x{expected_h}x32"
        )
    if sm.group(1) != "pass":
        raise ValueError("QdPatternMeasure SUMMARY probe != pass")

    expected_cases = int(sm.group(5))
    expected_reps = int(sm.group(6))
    cases: dict[str, dict[str, Any]] = {}
    for cm in JOURNAL_CASE_RE.finditer(journal):
        status = cm.group(1)
        name = cm.group(2)
        pat_class = cm.group(3)
        mode_name = cm.group(4)
        size_bucket = cm.group(5)
        w = int(cm.group(6))
        h = int(cm.group(7))
        ops_per_rep = int(cm.group(8))
        reps = int(cm.group(9))
        total_ops = int(cm.group(10))
        total_pixels = int(cm.group(11))
        rep_us = [int(x) for x in cm.group(12).split(",")]
        rep_ticks = [int(x) for x in cm.group(13).split(",")]
        rgb24 = cm.group(14).lower()
        raw32 = cm.group(15).lower()
        guard_bad = int(cm.group(16))

        if status != "PASS" or guard_bad != 0:
            raise ValueError(f"case {name!r} failed status={status} guard_bad={guard_bad}")
        if reps != expected_reps or len(rep_us) != reps or len(rep_ticks) != reps:
            raise ValueError(f"case {name!r} repeat count mismatch")
        if total_ops != ops_per_rep * reps:
            raise ValueError(
                f"case {name!r} total_ops={total_ops} != ops_per_rep*reps={ops_per_rep * reps}"
            )
        want_px = total_ops * w * h
        if total_pixels != want_px:
            raise ValueError(f"case {name!r} total_pixels={total_pixels} != expected {want_px}")

        us_stats = summarize_spread([float(u) for u in rep_us])
        us_per_op = [u / ops_per_rep for u in rep_us] if ops_per_rep > 0 else [0.0] * reps
        px_per_rep = ops_per_rep * w * h
        us_per_mpix = (
            [u / (px_per_rep / 1e6) for u in rep_us] if px_per_rep > 0 else [0.0] * reps
        )
        cases[name] = {
            "name": name,
            "pat_class": pat_class,
            "mode": mode_name,
            "size": size_bucket,
            "w": w,
            "h": h,
            "ops_per_rep": ops_per_rep,
            "reps": reps,
            "total_ops": total_ops,
            "total_pixels": total_pixels,
            "rep_us": rep_us,
            "rep_ticks": rep_ticks,
            "us_per_rep": us_stats,
            "us_per_op": summarize_spread(us_per_op),
            "us_per_mpix": summarize_spread(us_per_mpix),
            "rgb24": rgb24,
            "raw32": raw32,
            "guard_bad": guard_bad,
        }

    if len(cases) != expected_cases:
        raise ValueError(
            f"QdPatternMeasure parsed {len(cases)} cases != SUMMARY cases={expected_cases}"
        )

    return {
        "route": rm.group(1),
        "model": rm.group(2).strip(),
        "features": rm.group(3).lower(),
        "depth": depth,
        "mode": f"{mw}x{mh}",
        "row_bytes": int(mm.group(4)),
        "base_addr": mm.group(5).lower(),
        "win_origin": [int(mm.group(6)), int(mm.group(7))],
        "repeats": expected_reps,
        "cases": cases,
    }


def verify_journal_pixel_parity(
    oracle: dict[str, Any], candidate: dict[str, Any], label: str
) -> None:
    """Require bit-exact rgb24 and raw32 pixel digests across every measured case."""
    o_cases = oracle["cases"]
    c_cases = candidate["cases"]
    if set(o_cases.keys()) != set(c_cases.keys()):
        raise ValueError(f"PIXEL PARITY FAILURE ({label}): case keys differ")
    for name, oc in o_cases.items():
        cc = c_cases[name]
        if oc["rgb24"] != cc["rgb24"] or oc["raw32"] != cc["raw32"]:
            raise ValueError(
                f"PIXEL PARITY FAILURE ({label}) case={name}: "
                f"oracle=({oc['rgb24']},{oc['raw32']}) != cand=({cc['rgb24']},{cc['raw32']})"
            )


def analyze_host_vs_guest_cost(
    *,
    off_journal: dict[str, Any],
    on_journal: dict[str, Any],
    on_phase_delta: dict[str, Any],
    fallback_hook_journal: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Separate host rejection overhead from actual guest QuickDraw fallback drawing cost.

    Crucial distinction (#205 S4): gfxaccel.cpp's shape_declines timer stops
    before guest QuickDraw runs the fallback fill. This analyzer combines:
      - Host rejection cost: exact reject_ns recorded inside NQD_fillrect_hook_ctx
        for declined patterned fills (per op and total across the measured phase).
      - Guest fallback drawing cost: actual guest QuickDraw execution time from
        Microseconds() in the unhooked ACCEL=off arm AND (on_us - host_reject_us)
        in the ACCEL=on arm.
      - Host acceleration ceiling: solid patCopy speedup (off / on) at matched
        tiny/small/medium/large rect sizes.
    """
    verify_journal_pixel_parity(off_journal, on_journal, "sheepstation_on_vs_off")
    if fallback_hook_journal is not None:
        verify_journal_pixel_parity(
            off_journal, fallback_hook_journal, "sheepstation_fallback_hook_vs_off"
        )

    total_pattern_ops = int(on_phase_delta["shape_fill_count"])
    total_host_reject_ns = int(on_phase_delta["shape_fill_ns"])
    if total_pattern_ops <= 0 or total_host_reject_ns <= 0:
        raise ValueError(
            f"expected positive patterned-fill shape declines in on_phase_delta, got "
            f"count={total_pattern_ops} reject_ns={total_host_reject_ns}"
        )
    mean_host_reject_us_per_op = (total_host_reject_ns / 1000.0) / total_pattern_ops

    # Build lookup of per-bucket average host reject us/op from the exact phase delta.
    bucket_reject_us_per_op: dict[tuple[str, str, str], float] = {}
    for b in on_phase_delta["buckets"].values():
        if b["count"] > 0:
            bucket_reject_us_per_op[(b["pat"], b["mode"], b["size"])] = (
                b["reject_ns"] / 1000.0
            ) / b["count"]

    per_case: dict[str, dict[str, Any]] = {}
    patterned_guest_total_us = 0.0
    patterned_on_total_us = 0.0
    patterned_host_reject_total_us = total_host_reject_ns / 1000.0

    # Map probe pat_class to accl_params pattern kind for bucket lookup.
    pat_class_map = {
        "pat1": "mono_1bit",
        "pixpat_color": "color_pixpat",
        "pixpat_rgb": "rgb_dither",
    }

    for name, off_c in off_journal["cases"].items():
        on_c = on_journal["cases"][name]
        off_med_us = float(off_c["us_per_rep"]["median"])
        on_med_us = float(on_c["us_per_rep"]["median"])
        ops_per_rep = int(off_c["ops_per_rep"])
        reps = int(off_c["reps"])
        off_op_us = float(off_c["us_per_op"]["median"])
        on_op_us = float(on_c["us_per_op"]["median"])

        rec: dict[str, Any] = {
            "name": name,
            "pat_class": off_c["pat_class"],
            "mode": off_c["mode"],
            "size": off_c["size"],
            "w": off_c["w"],
            "h": off_c["h"],
            "ops_per_rep": ops_per_rep,
            "reps": reps,
            "total_ops": off_c["total_ops"],
            "total_pixels": off_c["total_pixels"],
            "off_rep_us": off_c["us_per_rep"],
            "on_rep_us": on_c["us_per_rep"],
            "off_us_per_op": off_c["us_per_op"],
            "on_us_per_op": on_c["us_per_op"],
            "off_us_per_mpix": off_c["us_per_mpix"],
            "on_us_per_mpix": on_c["us_per_mpix"],
            "on_vs_off_ratio": round(on_med_us / off_med_us, 3) if off_med_us > 0 else None,
            "speedup_off_over_on": round(off_med_us / on_med_us, 3) if on_med_us > 0 else None,
        }
        if fallback_hook_journal is not None:
            fb_c = fallback_hook_journal["cases"][name]
            rec["fallback_hook_rep_us"] = fb_c["us_per_rep"]
            rec["fallback_hook_us_per_op"] = fb_c["us_per_op"]

        if off_c["pat_class"] in pat_class_map:
            pk = pat_class_map[off_c["pat_class"]]
            # MakeRGBPat may classify under color_pixpat or rgb_dither depending on QuickDraw's
            # 32-bit expansion; fall back cleanly to color_pixpat then global mean if exact cell absent.
            host_rej_op_us = bucket_reject_us_per_op.get((pk, off_c["mode"], off_c["size"]))
            if host_rej_op_us is None and pk == "rgb_dither":
                host_rej_op_us = bucket_reject_us_per_op.get(
                    ("color_pixpat", off_c["mode"], off_c["size"])
                )
            if host_rej_op_us is None:
                host_rej_op_us = mean_host_reject_us_per_op
            host_rej_rep_us = host_rej_op_us * ops_per_rep
            guest_draw_from_on_rep_us = max(0.0, on_med_us - host_rej_rep_us)
            host_reject_share_pct = (
                (host_rej_rep_us / on_med_us * 100.0) if on_med_us > 0 else 0.0
            )
            guest_draw_share_pct = (
                (guest_draw_from_on_rep_us / on_med_us * 100.0) if on_med_us > 0 else 0.0
            )
            rec["host_reject_us_per_op"] = round(host_rej_op_us, 3)
            rec["host_reject_rep_us"] = round(host_rej_rep_us, 3)
            rec["guest_fallback_draw_rep_us_from_off"] = round(off_med_us, 3)
            rec["guest_fallback_draw_rep_us_from_on_minus_reject"] = round(
                guest_draw_from_on_rep_us, 3
            )
            rec["host_reject_share_of_on_pct"] = round(host_reject_share_pct, 3)
            rec["guest_draw_share_of_on_pct"] = round(guest_draw_share_pct, 3)
            rec["empirical_on_minus_off_us_per_op"] = round(on_op_us - off_op_us, 3)

            patterned_guest_total_us += off_med_us * reps
            patterned_on_total_us += on_med_us * reps

        per_case[name] = rec

    # Solid acceleration ceiling by size bucket (matched solid_patcopy_*).
    solid_ceiling: dict[str, dict[str, Any]] = {}
    for sb in SIZE_BUCKETS:
        cname = f"solid_patcopy_{sb}"
        if cname in per_case:
            sc = per_case[cname]
            solid_ceiling[sb] = {
                "off_median_rep_us": sc["off_rep_us"]["median"],
                "on_median_rep_us": sc["on_rep_us"]["median"],
                "speedup_off_over_on": sc["speedup_off_over_on"],
            }

    host_share_total_pct = (
        (patterned_host_reject_total_us / patterned_on_total_us * 100.0)
        if patterned_on_total_us > 0
        else 0.0
    )
    guest_share_total_pct = max(0.0, 100.0 - host_share_total_pct)

    return {
        "total_patterned_declines": total_pattern_ops,
        "total_host_reject_us": round(patterned_host_reject_total_us, 3),
        "mean_host_reject_us_per_op": round(mean_host_reject_us_per_op, 3),
        "total_patterned_guest_off_us": round(patterned_guest_total_us, 3),
        "total_patterned_on_us": round(patterned_on_total_us, 3),
        "host_reject_share_of_patterned_total_pct": round(host_share_total_pct, 3),
        "guest_fallback_share_of_patterned_total_pct": round(guest_share_total_pct, 3),
        "solid_accel_ceiling_by_size": solid_ceiling,
        "cases": per_case,
    }


def recommend_prototype_decision(
    *,
    finder_agg: dict[str, Any],
    drawing_cost: dict[str, Any],
    min_finder_patcopy_pixel_share_pct: float = 15.0,
    min_finder_patcopy_large_ops_per_window: float = 20.0,
) -> dict[str, Any]:
    """Produce a transparent, evidence-backed prototype-vs-defer recommendation.

    Criteria for recommending a narrow patterned patCopy prototype (otherwise
    RECORD_AND_DEFER):
      1. In steady-state Finder interactions (startup strictly subtracted), a
         single (pattern_type, patCopy) class accounts for >=
         min_finder_patcopy_pixel_share_pct of total steady-state FillRect
         pixels AND >= min_finder_patcopy_large_ops_per_window medium/large ops
         per interaction window (or large-rect guest fallback drawing cost is
         materially higher than accelerated solid fills in drawing-app work).
      2. Regardless of Finder weight, explicitly report whether drawing-app
         large patterned patCopy fills show a >2x speedup ceiling over guest
         QuickDraw so the maintainer has both the Finder and drawing-app view.
    """
    med_shape_px = float(finder_agg["shape_fill_pixels"]["median"])
    med_solid_px = float(finder_agg["pixels_fillrect"]["median"])
    total_finder_fill_px = med_shape_px + med_solid_px
    finder_pat_px_share = (
        (med_shape_px / total_finder_fill_px * 100.0) if total_finder_fill_px > 0 else 0.0
    )

    # Identify top (pat, mode) bucket in steady-state Finder by median pixels.
    top_pm_key = None
    top_pm_pixels = -1.0
    top_pm_count = 0.0
    for pm_key, pm_rec in finder_agg["by_pat_mode"].items():
        px = float(pm_rec["pixels"]["median"])
        if px > top_pm_pixels:
            top_pm_pixels = px
            top_pm_count = float(pm_rec["count"]["median"])
            top_pm_key = pm_key

    top_patcopy_med_large_ops = 0.0
    top_patcopy_px = 0.0
    for b in finder_agg["buckets"].values():
        if b["mode"] == "patCopy" and b["size"] in ("medium", "large"):
            top_patcopy_med_large_ops += float(b["count"]["median"])
            top_patcopy_px += float(b["pixels"]["median"])
    finder_patcopy_med_large_share = (
        (top_patcopy_px / total_finder_fill_px * 100.0) if total_finder_fill_px > 0 else 0.0
    )

    # Drawing-app large patCopy headroom vs accelerated solid_patcopy_large.
    solid_large_on = (
        drawing_cost["cases"].get("solid_patcopy_large", {}).get("on_rep_us", {}).get("median", 0.0)
    )
    pat1_large_on = (
        drawing_cost["cases"].get("pat1_patcopy_large", {}).get("on_rep_us", {}).get("median", 0.0)
    )
    pixpat_large_on = (
        drawing_cost["cases"]
        .get("pixpat_color_patcopy_large", {})
        .get("on_rep_us", {})
        .get("median", 0.0)
    )
    pat1_large_headroom = (
        round(pat1_large_on / solid_large_on, 2) if solid_large_on and pat1_large_on else None
    )
    pixpat_large_headroom = (
        round(pixpat_large_on / solid_large_on, 2) if solid_large_on and pixpat_large_on else None
    )

    finder_warrants = (
        finder_patcopy_med_large_share >= min_finder_patcopy_pixel_share_pct
        and top_patcopy_med_large_ops >= min_finder_patcopy_large_ops_per_window
    )

    if finder_warrants:
        decision = "CANDIDATE_NARROW_PATCOPY_PROTOTYPE"
        rationale = (
            f"Steady-state Finder patterned patCopy (medium+large) accounts for "
            f"{finder_patcopy_med_large_share:.1f}% of FillRect pixels "
            f"({top_patcopy_med_large_ops:.0f} ops/window, dominant bucket {top_pm_key}); "
            f"drawing-app large patCopy guest fallback is {pat1_large_headroom}x (1-bit) / "
            f"{pixpat_large_headroom}x (color PixPat) slower than host-accelerated solid fills."
        )
    else:
        decision = "RECORD_AND_DEFER"
        rationale = (
            f"Steady-state Finder patterned fills are small in pixel share "
            f"({finder_pat_px_share:.1f}% total patterned FillRect pixels; "
            f"{finder_patcopy_med_large_share:.1f}% medium+large patCopy across "
            f"{top_patcopy_med_large_ops:.0f} ops/window; dominant bucket {top_pm_key}), "
            f"even though synthetic large drawing-app patCopy fills show "
            f"{pat1_large_headroom}x (1-bit) / {pixpat_large_headroom}x (color PixPat) "
            f"guest-fallback headroom over accelerated solid fills."
        )

    return {
        "decision": decision,
        "finder_warrants_prototype": finder_warrants,
        "finder_total_fillrect_median_pixels": round(total_finder_fill_px, 1),
        "finder_patterned_pixel_share_pct": round(finder_pat_px_share, 2),
        "finder_patcopy_medium_large_pixel_share_pct": round(finder_patcopy_med_large_share, 2),
        "finder_patcopy_medium_large_ops_median": round(top_patcopy_med_large_ops, 2),
        "finder_dominant_pat_mode": top_pm_key,
        "finder_dominant_pat_mode_median_count": round(top_pm_count, 2),
        "finder_dominant_pat_mode_median_pixels": round(max(0.0, top_pm_pixels), 1),
        "drawing_pat1_large_headroom_vs_solid_on": pat1_large_headroom,
        "drawing_pixpat_large_headroom_vs_solid_on": pixpat_large_headroom,
        "rationale": rationale,
    }
