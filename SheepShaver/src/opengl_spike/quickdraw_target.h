#ifndef SHEEPSTATION_OPENGL_QUICKDRAW_TARGET_H
#define SHEEPSTATION_OPENGL_QUICKDRAW_TARGET_H

#include <stdint.h>
#include <vector>

struct OpenGLSpikeCall;

namespace opengl_spike {

struct Rect {
	int left;
	int top;
	int right;
	int bottom;
};

struct BufferRect {
	int32_t x = 0, y = 0, width = 0, height = 0;
};

// Active display mode and framebuffer geometry observed when an AGL drawable is
// bound or presented. Tracking the full tuple prevents a small window whose own
// portRect stays constant (e.g. 128x128) from continuing to present silently
// after the underlying display switches resolution, stride, or pixel depth.
struct DisplayModeGeometry {
	uint32_t screen_base = 0;
	int cur_mode = -1;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t row_bytes = 0;
	uint32_t depth = 0;
	uint64_t mode_generation = 0;

	bool valid() const
	{
		return screen_base != 0 && cur_mode >= 0 && width > 0 && height > 0 &&
		       row_bytes > 0 && depth > 0 && mode_generation > 0;
	}

	bool operator==(const DisplayModeGeometry &other) const
	{
		return screen_base == other.screen_base &&
		       cur_mode == other.cur_mode &&
		       width == other.width &&
		       height == other.height &&
		       row_bytes == other.row_bytes &&
		       depth == other.depth &&
		       mode_generation == other.mode_generation;
	}

	bool operator!=(const DisplayModeGeometry &other) const
	{
		return !(*this == other);
	}
};

enum class TargetStatus {
	Ok = 0,
	UnsupportedDisplay,
	UnsupportedDepth,
	ModeMismatch,
	InvalidDrawable,
};

struct WindowTarget {
	uint32_t base;
	uint32_t pitch;
	Rect bounds;
	Rect drawable;
	Rect clip;
	// Empty for rectangular clipping, otherwise one byte per pixel in clip.
	std::vector<uint8_t> coverage;
	DisplayModeGeometry mode;
};

bool ReadActiveDisplayMode(DisplayModeGeometry &mode);

bool ReadWindowTarget(const OpenGLSpikeCall &call, uint32_t guest_port, WindowTarget &target,
                      const BufferRect *buffer = nullptr, bool trace = false,
                      TargetStatus *out_status = nullptr,
                      DisplayModeGeometry *out_active_mode = nullptr);

}

#endif
