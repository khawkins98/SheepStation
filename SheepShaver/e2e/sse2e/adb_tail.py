"""Cuda/ADB receive-tail near misses, read from a boot log's exit counters (#2959).

WHY. The 2026-11-12 shutdown stall (#2959) had one precursor in the exit counters: the
Power-key release was posted while the guest was still finishing the press
(`[ADB-TAIL] summary ... in_tail_posts=1 dequeue_before_retire=1`). Every clean boot read 0.
The stall itself is too rare to wait for (1 in ~552 retire-gated boots scanned, and that one
was on the unmerged #2950 SPRG build, 1 of 6; 0 seen on main builds), but the precursor is
printed on every boot, so a lifecycle runner can surface it as a near miss.

REPORT-ONLY. This module never changes a verdict: it returns fields for the runner's JSON and
one summary token for its verdict line. Whether a near miss should FAIL a check is #2957's
decision, not this one's.

Fields (all from lines dev_cuda.cpp / main_unix.cpp print at exit):
  - in_tail_posts, dequeue_before_retire, retire_timeouts: `[ADB-TAIL] summary` (bridge half);
  - cuda_in_tail, attn_deferred, attn_raised_at_read, attn_timeouts, attn_mode,
    test_tail_polls: `[CUDA-TAIL]` (device half; the attn fields exist from #2959 on);
  - cuda_stall: a `[CUDA-STALL] transport wedged` line anywhere in the log.
anomaly is true when in_tail_posts > 0, dequeue_before_retire > 0, cuda_in_tail > 0 or
cuda_stall. cuda_in_tail is the device's own count: the bridge half samples once per poll tick,
so it cannot see a post made off the tick (NS_CUDA_TEST_TAIL_POST, or a sub-tick re-post).

What it does NOT establish: that an in-tail post was harmful (since #2959 one whose
announcement was deferred and raised at the tail read survives; attn_raised_at_read says so),
or anything about a boot whose exit block never printed, or that examined no post
(`[CUDA-TAIL] checked=0`): both are status "unmeasured" (a force-quit emulator may not run its
atexit dumps; a Power-key boot posts at least two packets).
"""
from __future__ import annotations

import re

_ADB = re.compile(r"^\[ADB-TAIL\] summary (.*)$", re.M)
_CUDA = re.compile(r"^\[CUDA-TAIL\] (checked=.*)$", re.M)
_STALL = "[CUDA-STALL] transport wedged"


def _int(fields: dict[str, str], key: str) -> int | None:
    value = fields.get(key)
    return int(value) if value is not None and value.isdigit() else None


def _pairs(line: str) -> dict[str, str]:
    return dict(tok.split("=", 1) for tok in line.split() if "=" in tok)


def read(log_text: str) -> dict:
    """The tail witness for one boot log. Pure; never raises on a partial log."""
    adb = _ADB.findall(log_text)
    cuda = _CUDA.findall(log_text)
    out: dict = {"status": "measured" if adb and cuda else "unmeasured",
                 "cuda_stall": _STALL in log_text}
    if adb:
        f = _pairs(adb[-1])
        out.update(in_tail_posts=_int(f, "in_tail_posts"),
                   dequeue_before_retire=_int(f, "dequeue_before_retire"),
                   retire_timeouts=_int(f, "retire_timeouts"))
    if cuda:
        f = _pairs(cuda[-1])
        out.update(cuda_checked=_int(f, "checked"),
                   cuda_in_tail=_int(f, "in_tail"), test_tail_polls=_int(f, "test_tail_polls"),
                   attn_mode=f.get("attn_mode"))
        attn = re.match(r"deferred:(\d+)/read:(\d+)/superseded:(\d+)/timeout:(\d+)$",
                        f.get("attn", ""))
        if attn:
            out.update(attn_deferred=int(attn[1]), attn_raised_at_read=int(attn[2]),
                       attn_superseded=int(attn[3]), attn_timeouts=int(attn[4]))
    # A Power-key shutdown posts at least the press and the release, so an exit block that
    # examined no post did not exercise the path: unmeasured, never "clean".
    if out["status"] == "measured" and not out.get("cuda_checked"):
        out["status"] = "unmeasured"
        out["unmeasured_reason"] = "no ADB post examined ([CUDA-TAIL] checked=0)"
    reasons = []
    if (out.get("in_tail_posts") or 0) > 0:
        reasons.append(f"in_tail_posts={out['in_tail_posts']}")
    if (out.get("dequeue_before_retire") or 0) > 0:
        reasons.append(f"dequeue_before_retire={out['dequeue_before_retire']}")
    if (out.get("cuda_in_tail") or 0) > 0:
        reasons.append(f"cuda_in_tail={out['cuda_in_tail']}")
    if out["cuda_stall"]:
        reasons.append("CUDA-STALL")
    out["anomaly"] = bool(reasons)
    out["anomaly_reasons"] = reasons
    return out


def summary(witness: dict) -> str:
    """One token for a verdict line, e.g. `adb_tail=clean` or `adb_tail=ANOMALY(...)`."""
    if witness.get("anomaly"):
        return f"adb_tail=ANOMALY({','.join(witness['anomaly_reasons'])})"
    if witness.get("status") != "measured":
        return "adb_tail=unmeasured"
    return "adb_tail=clean"
