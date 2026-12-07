"""Deferred JIT flush wake receipt at READY, read from a boot log (#2967).

WHY. Every deferred JIT flush latch raises SPCFLAG_JIT_FLUSH_REQUEST, and check_spcflags keeps
the bit while any latch is pending. A consumer regression (a latch that is set but never
cleared) would pin the bit for the rest of the run. Generated code would still be correct, but
every stage-1 not-taken exit would return to C, and the wait would be silent. The receipt
`[JIT-FLUSH-WAKE] phase=ready ... pending_mask=0x..` names the pending latches. At READY every
latch the boot requested has had many dispatches to be consumed, so a non-zero mask there is a
near miss worth showing.

REPORT-ONLY, like sse2e/adb_tail.py: it never changes a verdict. It returns fields for the JSON
and one summary token for the verdict line.

Not established: anything at exit (a teardown request, such as the NVRAM checkpoint's MMIO
unbind, can leave one latch pending by design), or about a binary that predates the receipt
(status "unmeasured").
"""
from __future__ import annotations

import re

_READY = re.compile(r"^\[JIT-FLUSH-WAKE\] phase=ready requests\{([^}]*)\} (.*)$", re.M)
_IDS = ("vm_shadow", "s1a", "xl_arm", "xl_alias", "xl_mmio", "nks", "vec_gate", "fl")


def read(log_text: str) -> dict:
    """The READY wake receipt for one boot log. Pure; never raises on a partial log."""
    m = _READY.findall(log_text)
    if not m:
        return {"status": "unmeasured", "anomaly": False}
    requests, rest = m[-1]
    fields = dict(tok.split("=", 1) for tok in rest.split() if "=" in tok)
    out: dict = {"status": "measured",
                 "requests": {k: int(v) for k, v in
                              (t.split("=", 1) for t in requests.split()) if v.isdigit()}}
    for key in ("under_jit", "wake_seen", "kept"):
        if fields.get(key, "").isdigit():
            out[key] = int(fields[key])
    mask = fields.get("pending_mask")
    if mask is None or not re.fullmatch(r"0x[0-9a-fA-F]+", mask):
        out.update(status="unmeasured", anomaly=False, unmeasured_reason="no pending_mask field")
        return out
    out["pending_mask"] = int(mask, 16)
    out["pending"] = [name for i, name in enumerate(_IDS) if out["pending_mask"] >> i & 1]
    out["anomaly"] = out["pending_mask"] != 0
    return out


def summary(witness: dict) -> str:
    """One token for the verdict line: flush_wake=clean|unmeasured|ANOMALY(pending=...)."""
    if witness.get("status") != "measured":
        return "flush_wake=unmeasured"
    if not witness.get("anomaly"):
        return "flush_wake=clean"
    return f"flush_wake=ANOMALY(pending={','.join(witness.get('pending') or ['?'])})"
