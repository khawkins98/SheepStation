#!/usr/bin/env python3
"""Static coverage contract for bounded Rage128 primitive reject telemetry."""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src" / "Unix" / "ati_pm4_runtime.cpp"
HEADER = ROOT / "src" / "include" / "dev_ati_rage128_probe.h"
text = SOURCE.read_text(encoding="utf-8")
header = HEADER.read_text(encoding="utf-8")

# #894 split the primitive callback in two: ati_pm4_prim32() is now a host-backend
# dispatcher (Metal, deferred queue) that returns true or the CPU sink's result, and
# the staged reject paths live in ati_pm4_prim32_cpu(). This file was written against
# a pre-split tree and failed from the commit that added it (#863), so it windows
# BOTH functions now: the dispatcher must not add an unnamed failure either.
cpu_start = text.index("static bool ati_pm4_prim32_cpu(")
cpu_end = text.index("\n}\n", cpu_start)
body = text[cpu_start:cpu_end]
dispatch_start = text.index("static bool ati_pm4_prim32(")
dispatch_end = text.index("static void nw_ati_cursor_edge", dispatch_start)
dispatch = text[dispatch_start:dispatch_end]

# Every callback failure must name its stage. A raw false return recreates the
# black-screen ambiguity this contract exists to prevent.
assert re.search(r"^\treturn false;$", body, re.MULTILINE) is None
assert re.search(r"\breturn false;", dispatch) is None, "dispatcher raw false"

families = {
    "precondition": "ATI_PRIM_REJECT_PRECONDITION",
    "context": "ATI_PRIM_REJECT_CONTEXT",
    "topology": "ATI_PRIM_REJECT_TOPOLOGY",
    "scissor": "ATI_PRIM_REJECT_SCISSOR",
    "destination format": "ATI_PRIM_REJECT_DST_FORMAT",
    "vertex format": "ATI_PRIM_REJECT_VC_FORMAT",
    "vertex shape": "ATI_PRIM_REJECT_VERTEX_SHAPE",
    "destination surface": "ATI_PRIM_REJECT_DST_SURFACE",
    "depth state": "ATI_PRIM_REJECT_Z_STATE",
    "blend state": "ATI_PRIM_REJECT_BLEND_STATE",
    "texture state": "ATI_PRIM_REJECT_TEXTURE_STATE",
    "texture mode": "ATI_PRIM_REJECT_TEXTURE_MODE",
    "0x85 vertex validation": "ATI_PRIM_REJECT_VERTEX_85",
    "0x87 vertex validation": "ATI_PRIM_REJECT_VERTEX_87",
}
for family, token in families.items():
    # Long reject calls wrap after the open parenthesis (TEXTURE_MODE does).
    assert re.search(rf"ati_pm4_prim_reject\(\s*{token}\b", body), family

# The table above must cover the whole reason enum, so a new reason cannot ship
# without a named stage here.
enum_start = text.index("enum AtiPrimRejectReason")
enum_body = text[enum_start:text.index("};", enum_start)]
declared = set(re.findall(r"\b(ATI_PRIM_REJECT_[A-Z0-9_]+)\b", enum_body))
declared.discard("ATI_PRIM_REJECT_COUNT")
assert declared == set(families.values()), sorted(declared ^ set(families.values()))

# Reject telemetry must never wrap into a false zero. The original atomic CAS
# counter was replaced by a mutex-held ledger whose counters saturate at
# UINT64_MAX inside AtiRage128PrimSinkReject(); check the saturation where it now
# lives, and that the sink still routes through it under the ledger mutex.
reject_start = header.index("static inline bool AtiRage128PrimSinkReject(")
reject_body = header[reject_start:header.index("\n}\n", reject_start)]
for counter in ("ledger->rejected", "ledger->reason[reason]",
                "ledger->mutation[reason][mutation & 3u]", "ledger->calls"):
    assert f"if ({counter} != UINT64_MAX)" in reject_body, counter

for contract in (
    "AtiRage128PrimSinkReject(&ati_prim_sink_ledger, reason, mutation, &first)",
    "pthread_mutex_lock(&ati_prim_sink_ledger_mutex)",
    "[ATI-PRIM-REJECT]",
    "count & (count - 1u)",
    "tuple.context_valid",
    "tuple.tex_offset_valid",
):
    assert contract in text, contract

print(f"PASS: Rage128 primitive reject contract ({len(families)} families)")
