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

#include <atomic>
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
	// 1 when MBState ($0172) reads as button-down. Sampled through the same
	// reader as the mask so a presenter sees both from one collection; kept out
	// of the mask (and so out of HashMask) because a press is not a mask change.
	// 0 when the byte is unreadable or collection refuses.
	uint32_t mouse_down;
};

// Diagnostic census of one ApplyMaskRectWithBaselineToARGB32 call: how many
// pixels OUTSIDE the mask were kept opaque, and their bounding box in frame
// coordinates (right/bottom exclusive; all zero when pixels == 0).
struct SeamlessRevealStats {
	uint64_t pixels;
	int left;
	int top;
	int right;
	int bottom;
};

// Identity of one converted frame: a mirror taken at one mode or gamma says
// nothing about a frame at another.
struct SeamlessRevealFrame {
	int w;
	int h;
	uint64_t gamma_gen;
	uint64_t mode_gen;
};

struct SeamlessRevealInputs {
	// Seamless is on and windowed and this frame will reach the masking step.
	bool mirror_possible;
	// The mask was collected and matches the surface, so mouse_down is real.
	bool frame_ok;
	bool mouse_down;
	SeamlessRevealFrame frame;
};

struct SeamlessRevealStep {
	bool froze;            // this present starts a hold: stamp eligibility now
	bool released;         // this present ends a hold
	bool force_full_rect;  // repaint the whole frame on this present
};

// Arm / freeze / release decision for the drag-outline reveal (#171), kept
// free of SDL and guest state so it can be unit-tested. The caller owns the
// pixel buffer; this owns only what the buffer currently means.
//
// Invariants the caller relies on:
//   - A hold starts only on a down seen after an up seen (prev_down starts
//     true, and a frame with no usable mask counts as "still down"), and only
//     when the mirror is a whole frame of the same mode, size and gamma.
//   - While holding, the mirror is never updated (AfterConvert returns false).
//   - Any end of a hold asks for a full repaint and invalidates the mirror.
//
// All methods run on the presenting thread. `holding` alone may be READ from
// another thread (the redraw tick), which is why it is the one atomic here
// rather than a plain flag with a second, synchronised copy.
struct SeamlessRevealHold {
	bool mirror_valid = false;
	SeamlessRevealFrame mirror = { 0, 0, 0, 0 };
	bool prev_down = true;
	std::atomic<bool> holding{false};

	// Seamless turned off or on, or the window went away: forget everything.
	void Reset();

	// The mirror is a whole frame with this identity.
	bool MirrorCurrent(const SeamlessRevealFrame &frame) const;

	// Call once per present, before the nothing-dirty early return.
	SeamlessRevealStep BeforePresent(const SeamlessRevealInputs &in);

	// Call after a rect of `frame` was converted, before masking. Returns
	// true when the caller must copy that rect into its buffer; *adopt is set
	// when the buffer must first be sized to frame.w * frame.h (a whole frame
	// re-bases the mirror). A partial rect the mirror cannot absorb, or one
	// outside the frame, invalidates the mirror and returns false.
	bool AfterConvert(const SeamlessRevealFrame &frame, bool rect_is_full_frame,
	                  bool rect_in_frame, bool *adopt);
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

// Drag/grow outline reveal (#171). Mac OS draws a window's drag or grow outline
// straight onto the screen in the Window Manager port, outside every window's
// strucRgn, so the plain mask hides it wherever it is over the host desktop.
// These helpers let a presenter keep such pixels without any Window Manager
// knowledge, by comparing against the frame as it stood when the button went down.
//
// `baseline` is a tightly packed mask_stride x mask_height ARGB8888 frame:
// RGB is the guest frame at button-down and the alpha byte is an eligibility
// flag (nonzero = this pixel has been outside the mask for the whole hold).
//
// Deliberate bounds, do not widen without revisiting the callers:
//   - Only pixels whose RGB CHANGED since the baseline are revealed. Nothing
//     is revealed for being "near" a window, and no desktop pattern appears.
//   - Only eligible pixels are revealed. Anything that was inside the mask at
//     any point of the hold (a window that closes or collapses, a menu that
//     opens then closes) stays transparent as before, so guest repaints of
//     ground a window or menu has just vacated cannot show through.
//   - This does not identify outlines. Any other guest drawing on
//     never-masked ground during a hold is revealed the same way.
//   - The mask itself is never modified: callers hit-test against it.
//
// Where the mask is set the result is identical to ApplyMaskRectToARGB32, and
// with a null baseline the whole call is identical to it. `out_stats`, when
// non-null, is always written (zeroed on refusal or a null baseline); passing
// null skips the census entirely.
void ApplyMaskRectWithBaselineToARGB32(uint32_t *dst, int dst_pitch_bytes,
                                       const uint8_t *mask, int mask_stride,
                                       int mask_height, const uint32_t *baseline,
                                       int rect_x, int rect_y, int rect_w, int rect_h,
                                       SeamlessRevealStats *out_stats);

// Stamp eligibility into a freshly captured baseline of `pixels` pixels:
// alpha 0xff where the mask is clear, 0 where it is set. RGB is preserved.
void InitRevealBaseline(uint32_t *baseline, const uint8_t *mask, size_t pixels);

// Withdraw eligibility wherever the mask is now set. Sticky: a pixel never
// becomes eligible again within the same baseline.
void ExcludeMaskFromRevealBaseline(uint32_t *baseline, const uint8_t *mask,
                                   size_t pixels);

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
