#!/usr/bin/env python3
"""Focused source contract for Ps default-HOSTDATA writer telemetry."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MAIN = (ROOT / "SheepShaver/src/Unix/ati_pm4_runtime.cpp").read_text()

start = MAIN.index("static bool ati_pm4_default_hostdata(")
end = MAIN.index("static bool ati_pm4_copy32(", start)
sink = MAIN[start:end]

visible = sink.index('AtiR100VisibleWriterProbe writer_probe(')
ledger = sink.index('AtiPixelLedgerWriter pixel_ledger("default-hostdata"')
unknown = sink.index("ATI_PIXEL_SOURCE_UNKNOWN", ledger)
first_write = sink.index("memcpy(vram + dst_offset", ledger)
readback = sink.index("measured.mismatched_bytes", first_write)
accepted = sink.index("const bool accepted", readback)
publish = sink.index("pixel_ledger.accepted();", accepted)

assert '"pm4-default-hostdata", dst_offset' in sink[visible:ledger]
assert visible < ledger < unknown < first_write < readback < accepted < publish
assert "if (accepted)\n\t\tpixel_ledger.accepted();" in sink[publish - 32:publish + 64]

print("PASS: Rage128Ps default HOSTDATA writer telemetry is fail-closed")
