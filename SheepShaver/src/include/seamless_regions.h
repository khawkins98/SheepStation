/*
 *  seamless_regions.h - Pure QuickDraw region rasteriser & VM-on-safe
 *  Layer-1 Window/Menu mask collector for opt-in seamless desktop cutout.
 *
 *  Provenance:
 *    - QuickDraw region rasteriser & Layer-1 (0x0A90 / 0x0B5C / 0x0BAA)
 *      algorithm adapted from ibraud/SheepRazor (Isaac Braud,
 *      GPL-2.0-or-later, SheepRazor/src/seamless/seamless.cpp).
 *    - Architectural design references only (Tier 1/2, zero code copied):
 *      mcbridet/Blue (AGPL-3.0) and chromasystemprofessional/Zac-OS-9
 *      (GPL-3.0).
 *    - All guest memory reads route through an injectable SeamlessReadFn
 *      callback (backed in live SheepStation by ui_introspect.cpp /
 *      ns_hle_guest_span_access across discontiguous Coherent Memory VM-on
 *      pages), never raw RAMBaseHost pointer dereferences.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef SEAMLESS_REGIONS_H
#define SEAMLESS_REGIONS_H

#include <cstddef>
#include <cstdint>
#include <vector>

struct SeamlessMaskStats {
	uint32_t layers_visited;
	uint32_t windows_visited;
	uint32_t windows_drawn;
	uint32_t mbar_h;
	uint32_t open_menu_active;
	uint64_t mask_pixels;
	uint32_t refused;
};

typedef void (*SeamlessSpanFn)(void *ctx, int y, int x0, int x1);
typedef bool (*SeamlessReadFn)(void *opaque, uint32_t ea, void *dst, size_t len);

namespace seamless {

// Rasterise a serialized big-endian QuickDraw Region (rgnSize >= 10 && <= 65536)
// clipped to [0, width) x [0, height), invoking span(ctx, y, x0, x1) for each
// covered horizontal span. Returns false on truncated or malformed region data.
bool RasteriseRegion(const uint8_t *rgn, size_t size, int width, int height,
                     SeamlessSpanFn span, void *ctx);

// Apply a binary screen mask (0 = transparent desktop, nonzero = opaque guest UI)
// to an ARGB8888 (0xAARRGGBB) pixel buffer. Outside pixels become 0x00000000;
// inside pixels preserve RGB with alpha forced to 0xff.
void ApplyMaskToARGB32(uint32_t *argb, int pitch_bytes, int width, int height,
                       const uint8_t *mask);

// Apply a sub-rectangle of a full-screen mask to a locked ARGB8888 texture rect.
void ApplyMaskRectToARGB32(uint32_t *dst, int dst_pitch_bytes,
                           const uint8_t *mask, int mask_stride, int mask_height,
                           int rect_x, int rect_y, int rect_w, int rect_h);

// Walk Classic Mac OS Layer Manager (0x0A90), MenuBar (0x0BAA), and MBSaveLoc
// (0x0B5C) through read_fn to build a width x height binary mask (0 or 0xff).
// Fails closed returning false if 0x0A90 is NULL, unreadable, or invalid.
bool CollectMask(int width, int height, SeamlessReadFn read_fn, void *opaque,
                 std::vector<uint8_t> *out_mask, SeamlessMaskStats *out_stats);

// Deterministic 64-bit FNV-1a hash of a collected mask for change detection.
uint64_t HashMask(const std::vector<uint8_t> &mask);

} // namespace seamless

#ifndef SEAMLESS_NO_GUEST
// Live bridge implemented in ui_introspect.cpp. Fails closed (returns false)
// before EmulOpGuestDesktopReady() or when guest memory cannot be read safely.
bool ns_seamless_collect_mask(int width, int height,
                              std::vector<uint8_t> *out_mask,
                              uint64_t *out_version,
                              SeamlessMaskStats *out_stats);
#endif

#endif // SEAMLESS_REGIONS_H
