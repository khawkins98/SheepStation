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

struct WindowTarget {
	uint32_t base;
	uint32_t pitch;
	Rect bounds;
	Rect drawable;
	Rect clip;
	// Empty for rectangular clipping, otherwise one byte per pixel in clip.
	std::vector<uint8_t> coverage;
};

bool ReadWindowTarget(const OpenGLSpikeCall &call, uint32_t guest_port, WindowTarget &target,
                      const BufferRect *buffer = nullptr, bool trace = false);

}

#endif
