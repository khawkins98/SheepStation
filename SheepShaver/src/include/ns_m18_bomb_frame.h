#ifndef NS_M18_BOMB_FRAME_H
#define NS_M18_BOMB_FRAME_H

#include <stdint.h>

/* 68020 format-0 exception frame: SR at +0, interrupted PC at +2,
 * format/vector offset at +6. Decode only a readable vector-4 frame;
 * a SysError code or a sampled r24 is not a substitute for this frame. */
struct NsM18BombFrame {
	uint16_t sr;
	uint32_t pc;
	uint16_t format_vector;
};

static inline bool ns_m18_bomb_frame_decode(uint32_t first, uint32_t second,
	bool readable, NsM18BombFrame *out)
{
	if (!out || !readable) return false;
	const uint16_t format_vector = (uint16_t)second;
	if ((format_vector >> 12) != 0 || (format_vector & 0x0fffu) != 0x10u)
		return false;
	out->sr = (uint16_t)(first >> 16);
	out->pc = (first << 16) | (second >> 16);
	out->format_vector = format_vector;
	return true;
}

#endif
