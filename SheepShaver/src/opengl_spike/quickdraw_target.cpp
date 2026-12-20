/*
 * Synchronous 32-bit display scanout for the windowed OpenGL spike.
 * CGrafPort/PixMap field layout follows the QuickDraw ABI used by
 * SheepRazor v0.2.2 (781c3606810c3a98819b356e72b8605e73cb8994),
 * SheepRazor/src/opengl/opengl.cpp. The memory reads and clipping are local.
 */
#include "sysdeps.h"
#include "opengl_spike.h"
#include "quickdraw_target.h"
#include "guest_buffers.h"
#include "machine_profile.h"
#include "video.h"

#include <algorithm>
#include <climits>
#include <cstdio>

namespace opengl_spike {
namespace {

uint32_t be16(const uint8_t *p)
{
	return (uint32_t(p[0]) << 8) | p[1];
}

uint32_t be32(const uint8_t *p)
{
	return (be16(p) << 16) | be16(p + 2);
}

uint32_t apple_mode_depth(uint32_t apple_mode)
{
	switch (apple_mode) {
	case APPLE_1_BIT: return 1;
	case APPLE_2_BIT: return 2;
	case APPLE_4_BIT: return 4;
	case APPLE_8_BIT: return 8;
	case APPLE_16_BIT: return 16;
	case APPLE_32_BIT: return 32;
	default: return 0;
	}
}

bool display_scanout_admitted()
{
	return MachineNativeDisplayEnabled() && !MachineAtiR100IdentityEnabled() &&
	       fb_aperture_mapped && fb_scanout_base && fb_scanout_base >= fb_aperture_base;
}

bool read_handle(const OpenGLSpikeCall &call, uint32_t handle, uint32_t &pointer)
{
	uint8_t raw[4];
	if (!ReadRam(call.msr, handle, raw, sizeof(raw)))
		return false;
	pointer = be32(raw);
	return pointer != 0;
}

Rect read_rect(const uint8_t *p)
{
	return {int16_t(be16(p + 2)), int16_t(be16(p)), int16_t(be16(p + 6)), int16_t(be16(p + 4))};
}

void intersect(Rect &result, const Rect &clip)
{
	result.left = std::max(result.left, clip.left);
	result.top = std::max(result.top, clip.top);
	result.right = std::min(result.right, clip.right);
	result.bottom = std::min(result.bottom, clip.bottom);
}

struct Region {
	Rect bounds;
	std::vector<uint8_t> transitions;
};

bool read_region(const OpenGLSpikeCall &call, uint32_t handle, Region &region)
{
	uint32_t pointer;
	uint8_t header[10];
	if (!read_handle(call, handle, pointer) || !ReadRam(call.msr, pointer, header, sizeof(header)))
		return false;
	const uint32_t size = be16(header);
	if (size < sizeof(header) || (size & 1) || size > 32766 || pointer > UINT32_MAX - sizeof(header))
		return false;
	region.bounds = read_rect(header + 2);
	region.transitions.resize(size - sizeof(header));
	return region.transitions.empty() ||
	       ReadRam(call.msr, pointer + sizeof(header), region.transitions.data(), region.transitions.size());
}

bool read_window_region_bounds(const OpenGLSpikeCall &call, uint32_t guest_port,
                               uint32_t offset, Rect &bounds)
{
	uint32_t pointer;
	uint8_t handle[4], header[10];
	if (guest_port > UINT32_MAX - offset ||
	    !ReadRam(call.msr, guest_port + offset, handle, sizeof(handle)) ||
	    !read_handle(call, be32(handle), pointer) ||
	    !ReadRam(call.msr, pointer, header, sizeof(header)) || be16(header) < sizeof(header))
		return false;
	bounds = read_rect(header + 2);
	return bounds.left < bounds.right && bounds.top < bounds.bottom;
}

bool apply_buffer_rect(const OpenGLSpikeCall &call, uint32_t guest_port, const Rect &port,
                       const BufferRect &buffer, Rect &drawable)
{
	// A classic WindowRecord's structure and content regions are in screen
	// coordinates. Their difference locates the structure in the port's
	// local coordinates, including when a guest has called SetOrigin.
	constexpr uint32_t kStructureRegion = 0x72, kContentRegion = 0x76;
	Rect structure, content;
	if (!read_window_region_bounds(call, guest_port, kStructureRegion, structure) ||
	    !read_window_region_bounds(call, guest_port, kContentRegion, content))
		return false;
	const int64_t left = int64_t(port.left) + structure.left - content.left + buffer.x;
	const int64_t bottom = int64_t(port.bottom) + structure.bottom - content.bottom - buffer.y;
	const int64_t right = left + buffer.width;
	const int64_t top = bottom - buffer.height;
	if (left < INT_MIN || right > INT_MAX || top < INT_MIN || bottom > INT_MAX)
		return false;
	drawable = {int(left), int(top), int(right), int(bottom)};
	return true;
}

bool apply_region(const Region &region, WindowTarget &target)
{
	if (region.transitions.empty())
		return true;
	const int width = target.clip.right - target.clip.left;
	std::vector<uint8_t> toggles(width, 0);
	constexpr int sentinel = 0x7fff;
	size_t pos = 0;
	auto next = [&]() {
		if (pos + 2 > region.transitions.size())
			return -32769;
		const int v = int16_t(be16(region.transitions.data() + pos));
		pos += 2;
		return v;
	};
	int previous_y = region.bounds.top - 1;
	int pending_y = next();
	auto begin_y = [&](int row) {
		if (row < region.bounds.top || row > region.bounds.bottom || row <= previous_y)
			return false;
		previous_y = row;
		int previous_x = region.bounds.left - 1;
		for (int x = next(); x != sentinel; x = next()) {
			if (x <= previous_x || x < region.bounds.left || x > region.bounds.right)
				return false;
			previous_x = x;
			const int index = std::max(0, x - target.clip.left);
			if (index < width)
				toggles[index] ^= 1;
		}
		pending_y = next();
		return true;
	};

	// QuickDraw stores x/y inversion events, not independent scanline
	// polygons. Retain the active row between y transitions and intersect it
	// with the other region in the actual PixMap/port coordinate space.
	for (int y = target.clip.top; y < target.clip.bottom; ++y) {
		while (pending_y <= y)
			if (!begin_y(pending_y))
				return false;
		uint8_t inside = 0;
		uint8_t *row = target.coverage.data() + (y - target.clip.top) * width;
		for (int x = 0; x < width; ++x) {
			inside ^= toggles[x];
			row[x] &= inside;
		}
	}
	while (pending_y != sentinel)
		if (!begin_y(pending_y))
			return false;
	return pos == region.transitions.size();
}

bool fail_with(TargetStatus reason, TargetStatus *out_status)
{
	if (out_status)
		*out_status = reason;
	return false;
}

}

bool ReadActiveDisplayMode(DisplayModeGeometry &mode)
{
	mode = {};
	if (!display_scanout_admitted())
		return false;
	const uint64_t live_gen = VideoDisplayModeGeneration();
	if (live_gen == 0)
		return false;
	if (MachineAtiAperturesEnabled()) {
		mode.screen_base = fb_scanout_base;
		mode.cur_mode = cur_mode >= 0 ? cur_mode : 0;
		mode.mode_generation = live_gen;
		return true;
	}
	if (cur_mode < 0 || cur_mode >= NS_VMODES_CAPACITY ||
	    VModes[cur_mode].viType == DIS_INVALID || screen_base != fb_scanout_base)
		return false;
	const VideoInfo &vm = VModes[cur_mode];
	mode = {
		screen_base,
		cur_mode,
		vm.viXsize,
		vm.viYsize,
		vm.viRowBytes,
		apple_mode_depth(vm.viAppleMode),
		live_gen,
	};
	return mode.valid();
}

bool ReadWindowTarget(const OpenGLSpikeCall &call, uint32_t guest_port, WindowTarget &target,
                      const BufferRect *buffer, bool trace,
                      TargetStatus *out_status,
                      DisplayModeGeometry *out_active_mode)
{
	if (out_active_mode)
		*out_active_mode = {};
	if (!display_scanout_admitted())
		return fail_with(TargetStatus::UnsupportedDisplay, out_status);

	DisplayModeGeometry active_mode;
	if (!ReadActiveDisplayMode(active_mode))
		return fail_with(TargetStatus::InvalidDrawable, out_status);
	if (out_active_mode)
		*out_active_mode = active_mode;

	// Standard Display and SheepStation Display update VModes[cur_mode] synchronously
	// in video_mode_change. Refuse non-32-bit host modes immediately before touching
	// any PixMap fields so an indexed or 16-bit desktop never silently drops frames.
	const bool native_framebuffer = !MachineAtiAperturesEnabled();
	if (native_framebuffer && active_mode.depth != 32)
		return fail_with(TargetStatus::UnsupportedDepth, out_status);

	uint8_t port[32];
	if (!ReadRam(call.msr, guest_port, port, sizeof(port)) ||
	    (be16(port + 6) & 0xc000) != 0xc000)
		return fail_with(TargetStatus::InvalidDrawable, out_status);
	uint32_t pixmap;
	uint8_t pixels[38];
	if (!read_handle(call, be32(port + 2), pixmap) || !ReadRam(call.msr, pixmap, pixels, sizeof(pixels)))
		return fail_with(TargetStatus::InvalidDrawable, out_status);

	// This adapter accepts only the active 32-bit scanout PixMap. The exact
	// base, active mode tuple, and span keep writes inside the mapped framebuffer.
	const uint32_t base = be32(pixels);
	const uint32_t raw_row_bytes = be16(pixels + 4);
	if ((raw_row_bytes & 0x8000) == 0 || base != fb_scanout_base)
		return fail_with(TargetStatus::InvalidDrawable, out_status);

	const Rect raw_bounds = read_rect(pixels + 6);
	Rect bounds = raw_bounds;
	int width = raw_bounds.right - raw_bounds.left;
	int height = raw_bounds.bottom - raw_bounds.top;
	uint32_t pitch = raw_row_bytes & 0x3fff;

	if (native_framebuffer) {
		// In Classic Mac OS Color QuickDraw, CGrafPort->portPixMap is a per-port copy
		// whose bounds.{left,top} track -window_screen_origin via MovePortTo, while
		// rowBytes, bounds.{right,bottom}, and pixelSize are refreshed from gdPMap
		// lazily only when a QuickDraw primitive draws into the port. By contrast,
		// video_mode_change updates VModes[cur_mode] (active_mode) synchronously on
		// every Display Manager resolution or depth change. Once base == fb_scanout_base
		// and active_mode.depth == 32 are verified above, use active_mode's stride and
		// dimensions so an existing WindowPtr can rebind immediately via aglSetDrawable
		// after a mode or 16->32-bit depth switch without reading stale cached stride.
		if (base != active_mode.screen_base ||
		    active_mode.width > 16384 || active_mode.height > 16384 ||
		    raw_bounds.left < -16384 || raw_bounds.left > 16384 ||
		    raw_bounds.top < -16384 || raw_bounds.top > 16384)
			return fail_with(TargetStatus::InvalidDrawable, out_status);
		pitch = active_mode.row_bytes;
		width = int(active_mode.width);
		height = int(active_mode.height);
		bounds = {
			raw_bounds.left,
			raw_bounds.top,
			raw_bounds.left + width,
			raw_bounds.top + height,
		};
	} else {
		const uint32_t pixel_type = be16(pixels + 30);
		const uint32_t pixel_size = be16(pixels + 32);
		const uint32_t cmp_count = be16(pixels + 34);
		const uint32_t cmp_size = be16(pixels + 36);
		if (width > 0 && height > 0) {
			active_mode = {
				base,
				active_mode.cur_mode,
				uint32_t(width),
				uint32_t(height),
				pitch,
				pixel_size,
				active_mode.mode_generation,
			};
			if (out_active_mode)
				*out_active_mode = active_mode;
		}
		if (pixel_size != 32 || pixel_type != 16 || cmp_count != 3 || cmp_size != 8) {
			if (pixel_size != 32 && pixel_size != 0)
				active_mode.depth = pixel_size;
			if (out_active_mode)
				*out_active_mode = active_mode;
			return fail_with(TargetStatus::UnsupportedDepth, out_status);
		}
	}

	if ((base & 3) || (pitch & 3))
		return fail_with(TargetStatus::InvalidDrawable, out_status);

	const Rect port_rect = read_rect(port + 16);
	target = {base, pitch, bounds, port_rect, {}, {}, active_mode};
	if (buffer && !apply_buffer_rect(call, guest_port, port_rect, *buffer, target.drawable))
		return fail_with(TargetStatus::InvalidDrawable, out_status);
	const uint64_t available = uint64_t(fb_aperture_base) + fb_aperture_size;
	if (width <= 0 || height <= 0 || uint32_t(width) * 4 > pitch ||
	    uint64_t(base) + uint64_t(height - 1) * pitch + uint32_t(width) * 4 > available)
		return fail_with(TargetStatus::InvalidDrawable, out_status);
	target.clip = port_rect;
	intersect(target.clip, target.drawable);
	intersect(target.clip, target.bounds);
	Region visible, clip;
	if (!read_region(call, be32(port + 24), visible) || !read_region(call, be32(port + 28), clip))
		return fail_with(TargetStatus::InvalidDrawable, out_status);
	intersect(target.clip, visible.bounds);
	intersect(target.clip, clip.bounds);
	if (trace) {
		const Rect &v = visible.bounds, &c = clip.bounds, &d = target.drawable, &result = target.clip;
		fprintf(stderr, "[OPENGL-STARTUP] window drawable=%d,%d,%d,%d visible=%d,%d,%d,%d "
		                "quickdraw-clip=%d,%d,%d,%d swap-clip=%d,%d,%d,%d\n",
		        d.left, d.top, d.right, d.bottom, v.left, v.top, v.right, v.bottom,
		        c.left, c.top, c.right, c.bottom, result.left, result.top, result.right, result.bottom);
	}
	const int visible_width = target.clip.right - target.clip.left;
	const int visible_height = target.clip.bottom - target.clip.top;
	if (visible_width <= 0 || visible_height <= 0 ||
	    (visible.transitions.empty() && clip.transitions.empty())) {
		if (out_status)
			*out_status = TargetStatus::Ok;
		return true;
	}
	if (visible_width > 1024 || visible_height > 1024)
		return fail_with(TargetStatus::InvalidDrawable, out_status);
	target.coverage.assign(size_t(visible_width) * visible_height, 1);
	if (!apply_region(visible, target) || !apply_region(clip, target))
		return fail_with(TargetStatus::InvalidDrawable, out_status);
	if (VideoDisplayModeGeneration() != active_mode.mode_generation)
		return fail_with(TargetStatus::ModeMismatch, out_status);
	if (out_status)
		*out_status = TargetStatus::Ok;
	return true;
}

}
