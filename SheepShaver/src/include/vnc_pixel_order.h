/* Pure VNC presentation helper shared with the native scanout unit test. */
#ifndef VNC_PIXEL_ORDER_H
#define VNC_PIXEL_ORDER_H

#include <cstdint>

enum VNCSourceByteOrder {
	VNC_SOURCE_SURFACE_MASKS,
	VNC_SOURCE_BIG_ENDIAN_GUEST_WORDS,
};

struct VNCRgb {
	uint8_t red;
	uint8_t green;
	uint8_t blue;
};

/* The pre-ATI SDL3 surface wraps big-endian guest words, so its decoded outer
 * components have the opposite meaning from the later mask-faithful ATI
 * staging surface. Keeping this decision explicit prevents either boot phase
 * from borrowing the other's channel workaround. */
inline VNCRgb vnc_order_rgb(uint8_t red, uint8_t green, uint8_t blue,
	VNCSourceByteOrder source_byte_order)
{
	return source_byte_order == VNC_SOURCE_BIG_ENDIAN_GUEST_WORDS
		? VNCRgb{blue, green, red}
		: VNCRgb{red, green, blue};
}

#endif
