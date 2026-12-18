#ifndef SHEEPSTATION_OPENGL_QUICKDRAW_TARGET_H
#define SHEEPSTATION_OPENGL_QUICKDRAW_TARGET_H

#include <stdint.h>

struct OpenGLSpikeCall;

namespace opengl_spike {

struct Rect {
	int left;
	int top;
	int right;
	int bottom;
};

struct WindowTarget {
	uint32_t base;
	uint32_t pitch;
	Rect bounds;
	Rect port;
	Rect clip;
};

bool ReadWindowTarget(const OpenGLSpikeCall &call, uint32_t guest_port, WindowTarget &target);

}

#endif
