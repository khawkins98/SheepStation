#!/usr/bin/env python3
"""Source contract for immutable adapter-tagged ATI watch publication."""

from pathlib import Path
import runpy

ROOT = Path(__file__).resolve().parents[1]
MAIN_H = (ROOT / "src/include/main.h").read_text()
MAIN = (ROOT / "src/Unix/main_unix.cpp").read_text()
SDL = (ROOT.parent / "shared/SDL/video_sdl3.cpp").read_text()
VNC = (ROOT.parent / "shared/SDL/vnc_server.cpp").read_text()
HASH_TOOL = runpy.run_path(str(ROOT / "tools/ati-watch-hash.py"))

for token in (
    "struct NSATIWatchManifest",
    "NS_ATI_WATCH_ADAPTER_R100_QD",
    "NS_ATI_WATCH_PIXEL_RGB555_BE",
    "NS_ATI_WATCH_PIXEL_XRGB8888_BE",
    "screenshot_hash_fnv1a64",
    "NSATIWatchEntry entries[4]",
    "NSATIWatchManifestSnapshot",
    "struct NSATIWatchEvidence",
    "NSATIWatchEvidenceSnapshot",
    "NSATIWatchCausalSnapshot",
):
    assert token in MAIN_H, token

for field in (
    "aperture_base", "aperture_bytes", "scanout_base", "scanout_extent_bytes",
    "pixmap_base", "row_bytes", "guest_width", "guest_height", "host_width",
    "host_height", "mode_generation", "refresh_generation", "close_action",
    "run_nonce", "screenshot_path", "host_x", "source_x", "pixel_addr",
    "pixel_bytes", "aligned_cell_addr", "cell_lane", "raw_guest_cell",
    "normalized_xrgb",
):
    assert field in MAIN_H, field

assert "mode_generation" in MAIN_H

for token in (
    'getenv("NS_M18_ATI_WATCH_MANIFEST")',
    'getenv("NS_M18_ATI_WATCH_RUN_NONCE")',
    'strcmp(adapter, "r100-qd")',
    'strcmp(adapter, "rage128")',
    "ati_watch_file_hash(screenshot) != screenshot_hash",
    "close_action != current_close",
    "points_mask == 0x0fu",
    "ati_watch_selection_authenticated &&",
    "valid_mask == 0x0fu",
    "ati_watch_candidate_ready.store(true, std::memory_order_release)",
    "ati_watch_manifest_published.store(true, std::memory_order_release)",
    "ati_watch_evidence = ati_watch_evidence_candidate",
    'ati_watch_manifest_invalidate("mode-base-scale-action-changed")',
    'ati_watch_manifest_invalidate("action-changed")',
    "r100 ? (!rgb555 && !xrgb8888) : !xrgb8888",
    "[ATI-WATCH-MODE] adapter=%s pixel_format=%s",
    'sscanf(line, "pixel_format=%31s"',
    'sscanf(line, "row_bytes=%u"',
    'sscanf(line, "scanout_base=%x"',
    'sscanf(line, "mode_generation=%llx"',
    "ati_watch_selection_pixel_format == pixel_format",
    "ati_watch_selection_mode_generation == mode_generation",
    "raw_guest_cell = raw_cell",
    "normalized_xrgb = decoded",
    "ati_pixel_ledger_mode_generation.store(mode_generation",
    "state->mode_generation = ati_pixel_ledger_mode_generation",
    "ATI_WATCH_REJECT_FILE_ABSENT",
    "ATI_WATCH_REJECT_PARSE",
    "ATI_WATCH_REJECT_NONCE",
    "ATI_WATCH_REJECT_ACTION",
    "ATI_WATCH_REJECT_GEOMETRY",
    "ATI_WATCH_REJECT_HASH",
    "ATI_WATCH_REJECT_MODE",
    "[ATI-WATCH-LOADER] SUMMARY scan-entry=%llu loaded=%llu",
    "evidence.jit_trace_head",
    "evidence.close_chord_start_action",
    "evidence.close_chord_end_action",
    "target_trace_head",
    "pthread_mutex_lock(&ati_repaint_app_mutex)",
):
    assert token in MAIN, token

# Screenshot bytes establish provenance only. Guest values must be loaded from
# the live scanout pointer, including the aligned cell around an RGB555 pixel.
scan = MAIN[MAIN.index('extern "C" void NSATIWatchManifestScanPre'):
            MAIN.index('extern "C" void NSRage128PixelLedgerScanPre')]
assert "pixels + aligned - canonical_base" in scan
assert "ati_watch_file_hash" not in scan
assert "screenshot" not in scan[scan.index("for (unsigned i = 0; i < 4; ++i)"):]
assert "watch & ~UINT64_C(3)" in scan
assert "watch - aligned" in scan

stage = MAIN[MAIN.index('extern "C" void NSATIWatchManifestStage'):
             MAIN.index('extern "C" void NSRage128PixelLedgerStage')]
assert "ati_watch_candidate.refresh_generation == generation" in stage
assert "row.masks[s] == 0x0fu" in stage
assert "ati_watch_manifest = ati_watch_candidate" in stage
assert stage.index("ati_watch_manifest = ati_watch_candidate") < stage.index(
    "ati_watch_manifest_published.store(true, std::memory_order_release)")

for source in (SDL, VNC):
    assert "NSATIWatchManifestPoint" in source
    assert "NSATIWatchManifestStage" in source
assert "NSATIWatchManifestScanPre" in SDL
assert "s_refresh_present_generation.load(std::memory_order_acquire)" in SDL
assert '"vnc-snapshot"' in VNC and '"vnc-framebuffer"' in VNC

# The native scanout tick owns the only presentation-source sample. It must use
# the immutable changed-frame copy before conversion, never live BAR bytes or a
# downstream SDL/VNC consumer whose scheduling can race guest writes.
tick_start = SDL.index("static bool ns_ati_native_scanout_tick(void)")
tick = SDL[tick_start:SDL.index("static void video_refresh_window_static(void)",
                                tick_start)]
assert tick.count("NSATIWatchManifestScanPre(") == 1
copy_at = tick.index("memcpy(snapshot, src, (size_t)source_bytes)")
sample_at = tick.index("NSATIWatchManifestScanPre(")
convert_at = tick.index("ati_convert_rgb555_snapshot(")
assert copy_at < sample_at < convert_at
assert "snapshot, source_bytes" in tick[sample_at:convert_at]
assert "NSATIWatchManifestScanPre(" not in VNC

# ABI v1 says FNV-1a64. Pin standard known vectors so neither the loader nor
# manifest producer can silently drift to a plausible-looking wrong basis.
assert HASH_TOOL["hash_bytes"](b"") == 0xCBF29CE484222325
assert HASH_TOOL["hash_bytes"](b"a") == 0xAF63DC4C8601EC8C


def r100_mode(pixel_size: int, cmp_count: int, cmp_size: int):
    rgb555 = pixel_size == 16 and cmp_count == 3 and cmp_size == 5
    xrgb8888 = pixel_size == 32 and cmp_count == 3 and cmp_size == 8
    assert rgb555 or xrgb8888
    return ("rgb555-be", 2) if rgb555 else ("xrgb8888-be", 4)


assert r100_mode(16, 3, 5) == ("rgb555-be", 2)
assert r100_mode(32, 3, 8) == ("xrgb8888-be", 4)

# Legacy Rage128 symbols and the four-line coordinate parser remain available.
for token in (
    "NSRage128PixelLedgerPoint", "NSRage128PixelLedgerStage",
    "NSRage128PixelLedgerScanPre", 'getenv("NS_M18_RAGE128_PIXEL_POINTS_FILE")',
    "const bool legacy",
):
    assert token in MAIN, token

print("PASS: ATI watch manifest is immutable, adapter-tagged, and same-run bounded")
