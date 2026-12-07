"""Layer-1 parser for ``[ALTIVEC-CENSUS]`` emulator fallback summaries."""
from __future__ import annotations

import re
from typing import Any

_CENSUS_PHASE_RE = re.compile(r"^\[ALTIVEC-CENSUS\]\s+phase=(\S+)\s+(.*)$")
_CENSUS_TOP_RE = re.compile(r"^\[ALTIVEC-CENSUS\]\s+top\s+(.*)$")


def _parse_kv_fields(body: str) -> dict[str, Any]:
    fields: dict[str, Any] = {}
    for tok in body.split():
        if "=" not in tok:
            continue
        key, val = tok.split("=", 1)
        if key in ("first_pc", "form", "route", "encoding"):
            fields[key] = val
            continue
        try:
            fields[key] = int(val)
        except ValueError:
            try:
                fields[key] = float(val)
            except ValueError:
                fields[key] = val
    return fields


def parse_altivec_census(log_text: str) -> dict[str, Any]:
    """Parse ``[ALTIVEC-CENSUS]`` phase lines, top forms, and unique ``first_pc`` values."""
    armed = False
    phases: dict[str, dict[str, Any]] = {}
    current_phase: str | None = None
    top_by_phase: dict[str, list[dict[str, Any]]] = {}
    unique_pcs: set[str] = set()

    for line in log_text.splitlines():
        if not line.startswith("[ALTIVEC-CENSUS]"):
            continue
        if " armed " in line:
            armed = True
            continue
        m_phase = _CENSUS_PHASE_RE.match(line)
        if m_phase:
            current_phase = m_phase.group(1)
            phases[current_phase] = _parse_kv_fields(m_phase.group(2))
            top_by_phase.setdefault(current_phase, [])
            continue
        m_top = _CENSUS_TOP_RE.match(line)
        if m_top:
            entry = _parse_kv_fields(m_top.group(1))
            phase_key = current_phase or "unknown"
            top_by_phase.setdefault(phase_key, []).append(entry)
            first_pc = entry.get("first_pc")
            if isinstance(first_pc, str) and first_pc:
                unique_pcs.add(first_pc)

    ready = phases.get("ready")
    shutdown = phases.get("shutdown-request") or phases.get("shutdown")
    last_top_phase = (
        "shutdown-request"
        if "shutdown-request" in top_by_phase
        else ("shutdown" if "shutdown" in top_by_phase else (current_phase or ""))
    )
    delta: dict[str, int] | None = None
    if ready is not None and shutdown is not None:
        delta = {
            k: int(shutdown[k]) - int(ready[k])
            for k in ("bridge_total", "altivec_total", "explicit", "implicit", "native_forced")
            if isinstance(ready.get(k), int) and isinstance(shutdown.get(k), int)
        }
    unknown_op4 = None
    if shutdown is not None and isinstance(shutdown.get("unknown_op4"), int):
        unknown_op4 = int(shutdown["unknown_op4"])
    elif ready is not None and isinstance(ready.get("unknown_op4"), int):
        unknown_op4 = int(ready["unknown_op4"])

    return {
        "armed": armed,
        "ready": ready,
        "shutdown": shutdown,
        "delta_ready_to_shutdown": delta,
        "unknown_op4": unknown_op4,
        "top_forms": top_by_phase.get(last_top_phase, []),
        "unique_first_pcs": sorted(unique_pcs),
    }
