/*
 * nqd_geometry.h - Bounded Native QuickDraw row planning.
 *
 * Copyright (C) 2026 Ken Hawkins
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef NQD_GEOMETRY_H
#define NQD_GEOMETRY_H

#include <stdint.h>
#include <string.h>

struct NQDRowPlan {
	uint32_t first_addr;
	int32_t row_step;
	uint32_t width_bytes;
	int32_t row_count;
};

struct NQDBitBltHookInput {
	bool simple_shape;
	int32_t transfer_mode;
	int32_t route_count;
	uint32_t src_base;
	int32_t src_row_bytes;
	int32_t src_x;
	int32_t src_y;
	int32_t src_depth;
	uint32_t dst_base;
	int32_t dst_row_bytes;
	int32_t dst_x;
	int32_t dst_y;
	int32_t dst_depth;
	int32_t width;
	int32_t height;
	uint32_t ram_base;
	uint32_t ram_size;
	uint32_t framebuffer_base;
	uint32_t framebuffer_size;
};

/*
 * QuickDraw can supply a rectangle left/top before its PixMap bounds origin.
 * PocketShaver commit ab461cfa (Sierra Burkhart, GPL-2.0-or-later), in
 * SheepShaver/src/gfxaccel/nqd_metal_renderer.mm, identified both the signed-
 * offset failure mechanism and negative source X during a same-surface backward
 * scroll:
 * https://github.com/carbjo/PocketShaver/commit/ab461cfa7cf763f9af57db32ce507ccb7e50a182
 *
 * This independently written planner keeps the offset signed until the full
 * guest address is proven representable. In plain terms, a valid negative
 * coordinate may address bytes before base_addr, but it must never wrap into a
 * wild 32-bit pointer. Negative row_bytes retains NewSheep's established
 * bottom-to-top overlap traversal; its magnitude is the physical row stride.
 */
static inline bool NQDMakeRowPlan(uint32_t base_addr, int32_t x, int32_t y,
	int32_t width, int32_t height, int32_t bytes_per_pixel, int32_t row_bytes,
	NQDRowPlan *plan)
{
	// All rectangle components are differences of signed 16-bit QuickDraw
	// coordinates. Keeping that wire bound here also keeps the int64 products
	// below overflow before we can validate their resulting guest addresses.
	if (!plan || x < -65535 || x > 65535 || y < -65535 || y > 65535 ||
		width <= 0 || width > 65535 || height <= 0 || height > 65535 ||
		(bytes_per_pixel != 1 && bytes_per_pixel != 2 && bytes_per_pixel != 4) ||
		row_bytes == 0)
		return false;

	const int64_t stride = row_bytes < 0 ? -(int64_t)row_bytes : (int64_t)row_bytes;
	const int64_t width_bytes = (int64_t)width * bytes_per_pixel;
	const int64_t row_offset = (int64_t)x * bytes_per_pixel;
	const int64_t row_end = row_offset + width_bytes;
	// Enforce per-row pitch bounds alongside the total-span check below so a row
	// span starting inside a scanline (e.g. x=7, width=2 on an 8x4 surface) cannot
	// wrap into the next scanline on row 0 while failing only on the final row.
	// Signed negative relative X within one shifted row ([-stride, 0)) remains
	// admitted for backward scroll and sub-PixMap origins.
	if (width_bytes <= 0 || width_bytes > stride || width_bytes > UINT32_MAX ||
		row_offset < -stride || row_end > stride)
		return false;

	const int64_t first_y = row_bytes < 0 ? (int64_t)y + height - 1 : y;
	const int64_t row_step = row_bytes < 0 ? -stride : stride;
	const int64_t first = (int64_t)base_addr + first_y * stride +
		(int64_t)x * bytes_per_pixel;
	const int64_t last = first + (int64_t)(height - 1) * row_step;
	const int64_t low = first < last ? first : last;
	const int64_t high = first > last ? first : last;

	// The complete first/last row spans must fit the 32-bit guest address space.
	if (low < 0 || high > UINT32_MAX || high + width_bytes > (int64_t)UINT32_MAX + 1)
		return false;

	plan->first_addr = (uint32_t)first;
	plan->row_step = (int32_t)row_step;
	plan->width_bytes = (uint32_t)width_bytes;
	plan->row_count = height;
	return true;
}

static inline bool NQDMakeBitBltPlans(uint32_t src_base, int32_t src_x, int32_t src_y,
	int32_t src_row_bytes, uint32_t dst_base, int32_t dst_x, int32_t dst_y,
	int32_t dst_row_bytes, int32_t width, int32_t height, int32_t bytes_per_pixel,
	NQDRowPlan *src_plan, NQDRowPlan *dst_plan)
{
	// QuickDraw chooses a shared traversal direction for an isomorphic copy.
	// Opposite stride signs cannot preserve that producer contract, so the hook
	// must fall back to guest QuickDraw rather than install the native draw proc.
	if ((src_row_bytes < 0) != (dst_row_bytes < 0))
		return false;
	return NQDMakeRowPlan(src_base, src_x, src_y, width, height, bytes_per_pixel,
			src_row_bytes, src_plan) &&
		NQDMakeRowPlan(dst_base, dst_x, dst_y, width, height, bytes_per_pixel,
			 dst_row_bytes, dst_plan);
}

static inline bool NQDPlanWithinGuestRange(const NQDRowPlan &plan,
	uint32_t range_base, uint32_t range_size)
{
	if (range_size == 0 || plan.row_count <= 0 || plan.width_bytes == 0)
		return false;
	const int64_t last = (int64_t)plan.first_addr +
		(int64_t)(plan.row_count - 1) * plan.row_step;
	const uint64_t low = plan.first_addr < last ? plan.first_addr : (uint32_t)last;
	const uint64_t high = plan.first_addr > last ? plan.first_addr : (uint32_t)last;
	const uint64_t range_end = (uint64_t)range_base + range_size;
	return range_end <= (uint64_t)UINT32_MAX + 1 && low >= range_base &&
		high + plan.width_bytes <= range_end;
}

static inline bool NQDBitBltPlansWithinGuestRange(const NQDRowPlan &src_plan,
	const NQDRowPlan &dst_plan, uint32_t range_base, uint32_t range_size)
{
	return NQDPlanWithinGuestRange(src_plan, range_base, range_size) &&
		NQDPlanWithinGuestRange(dst_plan, range_base, range_size);
}

static inline bool NQDPlanWithinGuestStorage(const NQDRowPlan &plan,
	uint32_t ram_base, uint32_t ram_size,
	uint32_t framebuffer_base, uint32_t framebuffer_size)
{
	// Offscreen PixMaps live in guest RAM, but the shipping SDL framebuffer is a
	// separately reserved mapping (and native video may use BAR0). Requiring RAM
	// alone would silently disable the ordinary RAM->screen acceleration path.
	return NQDPlanWithinGuestRange(plan, ram_base, ram_size) ||
		NQDPlanWithinGuestRange(plan, framebuffer_base, framebuffer_size);
}

static inline bool NQDBitBltPlansWithinGuestStorage(const NQDRowPlan &src_plan,
	const NQDRowPlan &dst_plan, uint32_t ram_base, uint32_t ram_size,
	uint32_t framebuffer_base, uint32_t framebuffer_size)
{
	return NQDPlanWithinGuestStorage(src_plan, ram_base, ram_size,
			framebuffer_base, framebuffer_size) &&
		NQDPlanWithinGuestStorage(dst_plan, ram_base, ram_size,
			framebuffer_base, framebuffer_size);
}

static inline int32_t NQDBytesPerPixelForDepth(int32_t depth)
{
	switch (depth) {
	case 8: return 1;
	case 15:
	case 16: return 2;
	case 24:
	case 32: return 4;
	default: return 0;
	}
}

static inline bool NQDPlanOverlapTraversalSafe(const NQDRowPlan &src_plan,
	const NQDRowPlan &dst_plan)
{
	if (src_plan.row_count <= 0 || src_plan.row_count != dst_plan.row_count ||
		src_plan.width_bytes == 0 || src_plan.width_bytes != dst_plan.width_bytes)
		return false;
	if (src_plan.row_count == 1)
		return true; // single-row overlap is handled atomically by memmove

	const int64_t w = (int64_t)src_plan.width_bytes;
	const int64_t src_last = (int64_t)src_plan.first_addr +
		(int64_t)(src_plan.row_count - 1) * src_plan.row_step;
	const int64_t dst_last = (int64_t)dst_plan.first_addr +
		(int64_t)(dst_plan.row_count - 1) * dst_plan.row_step;
	const int64_t src_low = src_plan.first_addr < src_last ? src_plan.first_addr : src_last;
	const int64_t src_high_end = (src_plan.first_addr > src_last ? src_plan.first_addr : src_last) + w;
	const int64_t dst_low = dst_plan.first_addr < dst_last ? dst_plan.first_addr : dst_last;
	const int64_t dst_high_end = (dst_plan.first_addr > dst_last ? dst_plan.first_addr : dst_last) + w;
	if (dst_high_end <= src_low || src_high_end <= dst_low)
		return true; // non-overlapping spans

	if (src_plan.row_step != dst_plan.row_step || src_plan.row_step == 0)
		return false;
	const int64_t stride = src_plan.row_step > 0
		? (int64_t)src_plan.row_step : -(int64_t)src_plan.row_step;
	const int64_t delta = (int64_t)dst_plan.first_addr - (int64_t)src_plan.first_addr;
	const int64_t dir_delta = src_plan.row_step > 0 ? delta : -delta;
	if (dir_delta <= stride - w)
		return true;
	const int64_t m0 = dir_delta / stride;
	for (int64_t m = m0; m <= m0 + 1; ++m) {
		if (m >= 1 && m < src_plan.row_count) {
			const int64_t diff = dir_delta - m * stride;
			if ((diff < 0 ? -diff : diff) < w)
				return false;
		}
	}
	return true;
}

static inline bool NQDPlanBitBltHook(const NQDBitBltHookInput &in,
	NQDRowPlan *src_plan, NQDRowPlan *dst_plan)
{
	const int32_t bpp = NQDBytesPerPixelForDepth(in.src_depth);
	if (!in.simple_shape || in.transfer_mode != 0 || in.route_count <= 0 ||
		bpp == 0 || in.src_depth != in.dst_depth)
		return false;
	return NQDMakeBitBltPlans(in.src_base, in.src_x, in.src_y, in.src_row_bytes,
			in.dst_base, in.dst_x, in.dst_y, in.dst_row_bytes,
			in.width, in.height, bpp, src_plan, dst_plan) &&
		NQDPlanOverlapTraversalSafe(*src_plan, *dst_plan) &&
		NQDBitBltPlansWithinGuestStorage(*src_plan, *dst_plan,
			in.ram_base, in.ram_size, in.framebuffer_base, in.framebuffer_size);
}

/*
 * Fill and invert write one destination span (#2170, split from #1967/#1759).
 * WHY (technical): NQD_fillrect/NQD_invrect used to write through
 * Mac2HostAddr(base + y*rowBytes + x*bpp) with no bound, so a guest parameter
 * block naming a base outside RAM and the framebuffer -- or signed coordinates
 * that wrap -- made the host write anywhere in the NATMEM reservation. Plain
 * terms: a bad QuickDraw fill must fall back to the guest's own QuickDraw, not
 * scribble host memory. This is parity with NQDPlanBitBltHook's destination
 * check, which already guarded the same framebuffer path for blits.
 * What it does NOT establish: that the span is the pixmap the guest meant (a
 * wrong base that still lands in RAM is admitted, exactly as for bitblt), or
 * any translation of a guest logical address under VM on -- RAM here is the
 * flat [RAMBase, RAMBase+RAMSize) range, as for bitblt.
 */
struct NQDFillRectInput {
	uint32_t dst_base;
	int32_t dst_row_bytes;
	int32_t dst_x;
	int32_t dst_y;
	int32_t dst_depth;
	int32_t width;
	int32_t height;
	uint32_t ram_base;
	uint32_t ram_size;
	uint32_t framebuffer_base;
	uint32_t framebuffer_size;
};

static inline bool NQDPlanFillRect(const NQDFillRectInput &in, NQDRowPlan *plan)
{
	const int32_t bpp = NQDBytesPerPixelForDepth(in.dst_depth);
	if (bpp == 0)
		return false;
	return NQDMakeRowPlan(in.dst_base, in.dst_x, in.dst_y, in.width, in.height,
			bpp, in.dst_row_bytes, plan) &&
		NQDPlanWithinGuestStorage(*plan, in.ram_base, in.ram_size,
			in.framebuffer_base, in.framebuffer_size);
}

static inline bool NQDCopyPlannedRows(uint8_t *src, uint8_t *dst,
	const NQDRowPlan &src_plan, const NQDRowPlan &dst_plan)
{
	if (!src || !dst || src_plan.width_bytes != dst_plan.width_bytes ||
		src_plan.row_count != dst_plan.row_count || src_plan.row_count <= 0)
		return false;
	for (int32_t row = 0; row < src_plan.row_count; row++) {
		memmove(dst, src, src_plan.width_bytes);
		src += src_plan.row_step;
		dst += dst_plan.row_step;
	}
	return true;
}

// Minimum pixel area for bounded 32-bit QuickDraw 2D host admission (64 px =
// 256 bytes at 32 bpp). Shared between gfxaccel.cpp and standalone unit tests
// so threshold contracts (63 decline, 64/65 admit) cannot drift.
static const uint64_t kNQDMinAccelPixels = 64u;

enum NQDDeclineClass {
	NQD_DECLINE_NONE = 0,
	NQD_DECLINE_DEPTH,
	NQD_DECLINE_SHAPE,
	NQD_DECLINE_TRANSFER,
	NQD_DECLINE_GEOMETRY,
	NQD_DECLINE_SMALL
};

enum NQDShapeDeclineOp {
	NQD_SHAPE_OP_FILLRECT = 0,
	NQD_SHAPE_OP_BITBLT = 1,
	NQD_SHAPE_OP_OTHER = 2
};

struct NQDShapeDeclineBucket {
	uint64_t count;
	uint64_t pixels;
	uint64_t time_ns;
};

struct NQDShapeDeclineProfile {
	NQDShapeDeclineBucket fillrect;
	NQDShapeDeclineBucket bitblt;
	NQDShapeDeclineBucket other;
};

static inline void NQDRecordShapeDecline(NQDShapeDeclineProfile *prof,
	NQDShapeDeclineOp op, uint64_t pixels, uint64_t elapsed_ns)
{
	if (!prof)
		return;
	NQDShapeDeclineBucket *bucket = &prof->other;
	if (op == NQD_SHAPE_OP_FILLRECT)
		bucket = &prof->fillrect;
	else if (op == NQD_SHAPE_OP_BITBLT)
		bucket = &prof->bitblt;
	bucket->count++;
	bucket->pixels += pixels;
	bucket->time_ns += elapsed_ns;
}

static inline uint64_t NQDShapeDeclineTotalCount(const NQDShapeDeclineProfile &prof)
{
	return prof.fillrect.count + prof.bitblt.count + prof.other.count;
}

static inline uint64_t NQDShapeDeclineTotalPixels(const NQDShapeDeclineProfile &prof)
{
	return prof.fillrect.pixels + prof.bitblt.pixels + prof.other.pixels;
}

static inline uint64_t NQDShapeDeclineTotalTimeNs(const NQDShapeDeclineProfile &prof)
{
	return prof.fillrect.time_ns + prof.bitblt.time_ns + prof.other.time_ns;
}

static inline NQDDeclineClass NQDClassifyFillRectPolicy(
	uint32_t dst_pixel_type, uint32_t dst_pixel_size,
	uint32_t dst_cmp_count, uint32_t dst_cmp_size,
	uint32_t solid_pat, uint32_t transfer_mode, uint32_t pen_mode,
	int32_t width, int32_t height, uint64_t *out_pixels,
	uint64_t min_pixels = kNQDMinAccelPixels)
{
	const uint64_t pixels = (width > 0 && height > 0)
		? (uint64_t)(uint32_t)width * (uint64_t)(uint32_t)height : 0u;
	if (out_pixels)
		*out_pixels = pixels;
	if (dst_pixel_size != 32u || dst_pixel_type != 16u ||
	    (dst_cmp_count != 3u && dst_cmp_count != 4u) || dst_cmp_size != 8u)
		return NQD_DECLINE_DEPTH;
	if (solid_pat == 0u)
		return NQD_DECLINE_SHAPE;
	if (transfer_mode != 8u || (pen_mode != 8u && pen_mode != 12u))
		return NQD_DECLINE_TRANSFER;
	if (width <= 0 || height <= 0)
		return NQD_DECLINE_GEOMETRY;
	if (pixels < min_pixels)
		return NQD_DECLINE_SMALL;
	return NQD_DECLINE_NONE;
}

static inline NQDDeclineClass NQDClassifyBitBltPolicy(
	uint32_t src_pixel_type, uint32_t src_pixel_size,
	uint32_t src_cmp_count, uint32_t src_cmp_size,
	uint32_t dst_pixel_type, uint32_t dst_pixel_size,
	uint32_t dst_cmp_count, uint32_t dst_cmp_size,
	bool simple_shape, int32_t route_count, int32_t transfer_mode,
	int32_t src_w, int32_t src_h, int32_t dst_w, int32_t dst_h,
	uint64_t *out_pixels, uint64_t min_pixels = kNQDMinAccelPixels)
{
	const uint64_t pixels = (dst_w > 0 && dst_h > 0)
		? (uint64_t)(uint32_t)dst_w * (uint64_t)(uint32_t)dst_h : 0u;
	if (out_pixels)
		*out_pixels = pixels;
	if (src_pixel_size != 32u || dst_pixel_size != 32u ||
	    src_pixel_type != 16u || dst_pixel_type != 16u ||
	    (src_cmp_count != 3u && src_cmp_count != 4u) ||
	    src_cmp_count != dst_cmp_count ||
	    src_cmp_size != 8u || dst_cmp_size != 8u)
		return NQD_DECLINE_DEPTH;
	if (!simple_shape || route_count <= 0)
		return NQD_DECLINE_SHAPE;
	if (transfer_mode != 0)
		return NQD_DECLINE_TRANSFER;
	if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0)
		return NQD_DECLINE_GEOMETRY;
	if (src_w != dst_w || src_h != dst_h)
		return NQD_DECLINE_TRANSFER;
	if (pixels < min_pixels)
		return NQD_DECLINE_SMALL;
	return NQD_DECLINE_NONE;
}

#endif
