/*
 * Synchronous 32-bit ATI scanout for the windowed OpenGL spike.
 * CGrafPort/PixMap field layout follows the QuickDraw ABI used by
 * SheepRazor v0.2.2 (781c3606810c3a98819b356e72b8605e73cb8994),
 * SheepRazor/src/opengl/opengl.cpp. The memory reads and clipping are local.
 */
#include "sysdeps.h"
#include "opengl_spike.h"
#include "quickdraw_target.h"
#include "guest_xlate.h"
#include "machine_profile.h"

#include <algorithm>
#include <cstring>

namespace opengl_spike {
namespace {

bool copy_ram(const OpenGLSpikeCall &call, uint32_t ea, uint8_t *dst, uint32_t size)
{
	if (!ea || uint64_t(ea) + size > (uint64_t(1) << 32))
		return false;
	while (size) {
		const uint32_t chunk = std::min(size, 4096u - (ea & 4095u));
		uint8_t *host = nullptr;
		if (guest_xlate_data(ea, chunk, false, call.msr, &host, nullptr, nullptr) != GUEST_XLATE_OK)
			return false;
		memcpy(dst, host, chunk);
		ea += chunk;
		dst += chunk;
		size -= chunk;
	}
	return true;
}

uint32_t be16(const uint8_t *p)
{
	return (uint32_t(p[0]) << 8) | p[1];
}

uint32_t be32(const uint8_t *p)
{
	return (be16(p) << 16) | be16(p + 2);
}

bool read_handle(const OpenGLSpikeCall &call, uint32_t handle, uint32_t &pointer)
{
	uint8_t raw[4];
	if (!copy_ram(call, handle, raw, sizeof(raw)))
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
	if (!read_handle(call, handle, pointer) || !copy_ram(call, pointer, header, sizeof(header)))
		return false;
	const uint32_t size = be16(header);
	if (size < sizeof(header) || (size & 1) || size > 32766 || pointer > UINT32_MAX - sizeof(header))
		return false;
	region.bounds = read_rect(header + 2);
	region.transitions.resize(size - sizeof(header));
	return region.transitions.empty() ||
	       copy_ram(call, pointer + sizeof(header), region.transitions.data(), region.transitions.size());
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

}

bool ReadWindowTarget(const OpenGLSpikeCall &call, uint32_t guest_port, WindowTarget &target)
{
	if (!MachineAtiAperturesEnabled() || !fb_aperture_mapped ||
	    !fb_scanout_base || fb_scanout_base < fb_aperture_base)
		return false;
	uint8_t port[32];
	if (!copy_ram(call, guest_port, port, sizeof(port)) ||
	    (be16(port + 6) & 0xc000) != 0xc000)
		return false;
	uint32_t pixmap;
	uint8_t pixels[38];
	if (!read_handle(call, be32(port + 2), pixmap) || !copy_ram(call, pixmap, pixels, sizeof(pixels)))
		return false;

	// This adapter is limited to the ATI device's currently admitted 32-bit
	// scanout pixmap. The raw BAR mapping is never used for ordinary guest RAM.
	const uint32_t base = be32(pixels);
	const uint32_t pitch = be16(pixels + 4) & 0x3fff;
	if (base != fb_scanout_base || (base & 3) || (pitch & 3) ||
	    be16(pixels + 30) != 16 || be16(pixels + 32) != 32 ||
	    be16(pixels + 34) != 3 || be16(pixels + 36) != 8)
		return false;
	target = {base, pitch, read_rect(pixels + 6), read_rect(port + 16), {}, {}};
	const int width = target.bounds.right - target.bounds.left;
	const int height = target.bounds.bottom - target.bounds.top;
	const uint64_t available = uint64_t(fb_aperture_base) + fb_aperture_size;
	if (width <= 0 || height <= 0 || uint32_t(width) * 4 > pitch ||
	    uint64_t(base) + uint64_t(height - 1) * pitch + uint32_t(width) * 4 > available)
		return false;
	target.clip = target.port;
	intersect(target.clip, target.bounds);
	Region visible, clip;
	if (!read_region(call, be32(port + 24), visible) || !read_region(call, be32(port + 28), clip))
		return false;
	intersect(target.clip, visible.bounds);
	intersect(target.clip, clip.bounds);
	const int visible_width = target.clip.right - target.clip.left;
	const int visible_height = target.clip.bottom - target.clip.top;
	if (visible_width <= 0 || visible_height <= 0 ||
	    (visible.transitions.empty() && clip.transitions.empty()))
		return true;
	if (visible_width > 1024 || visible_height > 1024)
		return false;
	target.coverage.assign(size_t(visible_width) * visible_height, 1);
	return apply_region(visible, target) && apply_region(clip, target);
}

}
