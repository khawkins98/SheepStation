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

bool intersect_region(const OpenGLSpikeCall &call, uint32_t handle, Rect &rect)
{
	uint32_t pointer;
	uint8_t header[10];
	// A nonrectangular region must not be widened to its bounding box.
	if (!read_handle(call, handle, pointer) || !copy_ram(call, pointer, header, sizeof(header)) ||
	    be16(header) != sizeof(header))
		return false;
	intersect(rect, read_rect(header + 2));
	return true;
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
	target = {base, pitch, read_rect(pixels + 6), read_rect(port + 16), {}};
	const int width = target.bounds.right - target.bounds.left;
	const int height = target.bounds.bottom - target.bounds.top;
	const uint64_t available = uint64_t(fb_aperture_base) + fb_aperture_size;
	if (width <= 0 || height <= 0 || uint32_t(width) * 4 > pitch ||
	    uint64_t(base) + uint64_t(height - 1) * pitch + uint32_t(width) * 4 > available)
		return false;
	target.clip = target.port;
	intersect(target.clip, target.bounds);
	return intersect_region(call, be32(port + 24), target.clip) &&
	       intersect_region(call, be32(port + 28), target.clip);
}

}
