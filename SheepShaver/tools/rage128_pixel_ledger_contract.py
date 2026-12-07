#!/usr/bin/env python3
"""Source-contract checks for the default-off #863 exact pixel ledger."""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
MAIN = (ROOT / "SheepShaver/src/Unix/main_unix.cpp").read_text()
SDL = (ROOT / "shared/SDL/video_sdl3.cpp").read_text()
INTERP = (ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/store_tracedb.h").read_text()
VNC = (ROOT / "shared/SDL/vnc_server.cpp").read_text()
PPC = (ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()


def require(text: str, needle: str, why: str) -> None:
    if needle not in text:
        raise AssertionError(f"missing {why}: {needle}")


def nearest(destination: int, source_extent: int, destination_extent: int) -> int:
    return ((2 * destination + 1) * source_extent) // (2 * destination_extent)


# Asymmetric points and edges make a reversed or corner-sampled transform fail.
assert nearest(270, 800, 640) == 338
assert nearest(60, 600, 480) == 75
assert nearest(273, 800, 640) == 341
assert nearest(159, 600, 480) == 199
assert nearest(639, 800, 640) == 799
assert nearest(0, 800, 640) == 0
assert 0x8000 + 75 * 0xD00 + 338 * 4 == 0x45448
assert 0x8000 + 175 * 0xD00 + 338 * 4 == 0x96848
assert 0x8000 + 199 * 0xD00 + 341 * 4 == 0xAA054
assert 0x8000 + 268 * 0xD00 + 338 * 4 == 0xE2148
require(MAIN, "NS_M18_RAGE128_PIXEL_POINTS_FILE", "run-local screenshot points file")
require(MAIN, "POINTS source=run-screenshot", "point provenance row")
require(MAIN, "ati_pixel_ledger_points_ready.load(std::memory_order_acquire)",
        "pre-takeover and pre-selection suppression")
require(MAIN, "if (valid_mask == 0u)", "zero-coverage generation suppression")
require(MAIN, "if (unchanged)\n\t\treturn;", "already-presented generation suppression")
require(MAIN, "2 * ati_pixel_ledger_host_points[i][0] + 1", "exact x mapping")
require(MAIN, "2 * ati_pixel_ledger_host_points[i][1] + 1", "exact y mapping")
# The writer kinds are the names the source actually passes. This file was written
# expecting "copy32" and "hostdata32", names main never had (the writers are "copy"
# and, since #876, "default-hostdata"), so it failed from the commit that added it
# (#863). Pin the full set both ways so a new accepted writer cannot bypass the
# ledger unnoticed and a renamed one cannot silently drop out.
LEDGER_KINDS = {"paint32", "copy", "default-hostdata", "prim32"}
for kind in sorted(LEDGER_KINDS):
    require(MAIN, f'AtiPixelLedgerWriter pixel_ledger("{kind}"',
            f"accepted {kind} sink seam")
found_kinds = set(re.findall(r'AtiPixelLedgerWriter pixel_ledger\("([^"]+)"', MAIN))
if found_kinds != LEDGER_KINDS:
    raise AssertionError(f"pixel ledger writer set changed: {sorted(found_kinds ^ LEDGER_KINDS)}")
require(MAIN, 'ATI_PIXEL_SOURCE_UNKNOWN ? "UNKNOWN"',
        "unknown-source fail-closed label")
require(MAIN, "verdict-default=UNKNOWN", "non-total coverage verdict")
require(MAIN, "jit=%s:%llu/%llu+%llu interp=%s:%llu/%llu", "epoch heads")
require(MAIN, "alias-bar0=%08x alias-aper1=%08x", "alias control")
require(MAIN, "ns_ati_rage128_probe.pm4_launches", "Rage128 PM4 launch clock")
# #876 added R100 RGB555 beside xRGB8888, so the single-format test became a named
# predicate plus an adapter-keyed reject. Rage128 still admits only xRGB8888.
require(MAIN, "const bool xrgb8888 = pixel_size == 32u && cmp_count == 3u && cmp_size == 8u;",
        "Rage128 live xRGB contract predicate")
require(MAIN, "if (indexed || (r100 ? (!rgb555 && !xrgb8888) : !xrgb8888))",
        "Rage128 live xRGB contract gate")
require(SDL, "NSATIWatchManifestScanPre(refresh_generation", "generic scan-pre seam")
for stage in ("scan-pre", "scan-post", "present-input", "vnc-snapshot", "vnc-framebuffer"):
    require(MAIN + SDL + VNC, f'"{stage}"', f"{stage} exact stage")
require(VNC, "vnc_pending_generation_rect = clipped", "coalesced-generation guard")
require(MAIN, "pipeline=%s causal=UNKNOWN writer-gaps=JIT-opcode/interpreter/3D",
        "fail-closed completeness summary")
require(MAIN, "new_mask = valid_mask & ~row.masks[sid]",
        "same-generation idempotence")
require(MAIN, "row.counted = true", "completed-generation retention")
require(MAIN, "ati_pixel_ledger_watch_offsets[index].load(std::memory_order_acquire) == 0u",
        "pre-takeover generation exclusion")
require(PPC, "row.action_id == action.close_action_id", "authenticated close join")
if "action_id == 6u" in PPC or "read-only action=6" in PPC:
    raise AssertionError("hard-coded action 6 survived authenticated close conversion")
require(INTERP, 'extern "C" bool ppc_interp_tracedb_status', "interpreter status")
print("PASS: Rage128 pixel ledger source contract")
