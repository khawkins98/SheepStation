/*
 * ati_r128_2d.h - pure decode helpers for the generalised Rage 128 2D engine
 * (#2660). No device state, no guest memory: unit-tested by
 * SheepShaver/src/machine/test_dev_ati_rage128_probe.cpp.
 *
 * Oracle: ATI RRG-G04500-C (Rage 128 register reference) and QEMU
 * hw/display/ati_2d.c / ati.c, which decode DP_GUI_MASTER_CNTL by fields:
 *   bits  3:0  SRC/DST pitch-offset and clipping selects (0 = DEFAULT_*,
 *              default scissor)
 *   bits  7:4  brush type (0xd solid colour, 0xf none)
 *   bits 11:8  destination datatype (2=8, 3=15, 4=16, 6=32 bpp)
 *   bits 13:12 source datatype (3 = colour)
 *   bits 23:16 ROP3 (0xf0 PATCOPY, 0xcc SRCCOPY)
 *   bits 26:24 source (2 = memory, 3 = host data)
 * and DEFAULT_PITCH in units of eight pixels.
 */
#ifndef ATI_R128_2D_H
#define ATI_R128_2D_H

#include <stdint.h>

#define ATI_R128_GUI_BRUSH_SOLID 0xdu
#define ATI_R128_GUI_BRUSH_NONE 0xfu
#define ATI_R128_ROP_PATCOPY 0xf0u
#define ATI_R128_ROP_SRCCOPY 0xccu
#define ATI_R128_SOURCE_MEMORY 2u
#define ATI_R128_SRC_DATATYPE_COLOR 3u

/* Bounds on a DEFAULT_PITCH the generalised engine will draw through, in
 * pixels. They cover every mode the Rage 128 NDRV publishes (640..1600 wide,
 * rounded up to 8) with margin, and keep a torn or hostile pitch from
 * addressing a stride the guest never set up. */
#define ATI_R128_2D_MIN_PITCH_PIXELS 320u
#define ATI_R128_2D_MAX_PITCH_PIXELS 2048u
#define ATI_R128_2D_MAX_HEIGHT 2048u

static inline uint32_t ati_r128_gui_flags(uint32_t gui) { return gui & 0xfu; }
static inline uint32_t ati_r128_gui_brush(uint32_t gui) { return (gui >> 4) & 0xfu; }
static inline uint32_t ati_r128_gui_dst_type(uint32_t gui) { return (gui >> 8) & 0xfu; }
static inline uint32_t ati_r128_gui_src_type(uint32_t gui) { return (gui >> 12) & 0x3u; }
static inline uint32_t ati_r128_gui_rop(uint32_t gui) { return (gui >> 16) & 0xffu; }
static inline uint32_t ati_r128_gui_source(uint32_t gui) { return (gui >> 24) & 0x7u; }

/* Bytes per destination pixel for the datatypes this engine draws; 0 for any
 * other (24 bpp, YUV, ...). 15 and 16 bpp share two bytes. */
static inline uint32_t ati_r128_gui_bytes_per_pixel(uint32_t gui)
{
	switch (ati_r128_gui_dst_type(gui)) {
	case 2u: return 1u;
	case 3u: case 4u: return 2u;
	case 6u: return 4u;
	default: return 0u;
	}
}

/* DEFAULT_OFFSET/DEFAULT_PITCH admission for the generalised engine: the
 * visible-screen base the NDRV always authors (0x8000) and any stride inside
 * the bounds above. Returns the stride in pixels, or 0 to refuse. */
static inline uint32_t ati_r128_default_pitch_pixels(bool offset_valid,
                                                     uint32_t offset,
                                                     bool pitch_valid,
                                                     uint32_t pitch_units)
{
	if (!offset_valid || !pitch_valid || offset != 0x00008000u)
		return 0u;
	/* RRG 3-243: pitch is bits 9:0; bit 16 selects tiling. These
	 * callbacks implement linear pixels only. Reject the tile flag and
	 * unsupported reserved bits before a mask can discard that distinction;
	 * otherwise a tiled draw writes a plausible rectangle in the wrong bytes. */
	if ((pitch_units & ~0x3ffu) != 0u)
		return 0u;
	const uint64_t pixels = (uint64_t)pitch_units * 8u;
	if (pixels < ATI_R128_2D_MIN_PITCH_PIXELS || pixels > ATI_R128_2D_MAX_PITCH_PIXELS)
		return 0u;
	return (uint32_t)pixels;
}

/* DP_CNTL bit 0 = left-to-right, bit 1 = top-to-bottom. When a direction bit
 * is clear the programmed X (or Y) names the rectangle's right (or bottom)
 * edge, inclusive, so the top-left corner is X+1-W (QEMU ati_2d.c). Returns
 * false if that would underflow. */
static inline bool ati_r128_rect_origin(uint32_t dp_cntl, uint32_t x, uint32_t y,
                                        uint32_t width, uint32_t height,
                                        uint32_t *left, uint32_t *top)
{
	uint32_t l = x, t = y;
	if ((dp_cntl & 1u) == 0u) {
		if (x + 1u < width) return false;
		l = x + 1u - width;
	}
	if ((dp_cntl & 2u) == 0u) {
		if (y + 1u < height) return false;
		t = y + 1u - height;
	}
	*left = l;
	*top = t;
	return true;
}

/* DP_BRUSH_FRGD_CLR for a destination depth, or false when the packed value
 * is not a form this engine can store faithfully. Measured at 800x600 (#2660):
 * the Ps driver writes 0xffffffff for white at every depth, so the unused top
 * byte (32 bpp) and the xRGB1555 x bit (15 bpp) are not refused:
 *   32 bpp: 00RRGGBB; the top byte is dropped, as the measured scanout PixMap
 *           stores 00 there and QuickDraw ignores it;
 *   15/16 bpp: one 16-bit value, bare or replicated in both halfwords;
 *   8 bpp: a palette index, bare or replicated in all four bytes. */
static inline bool ati_r128_brush_color(uint32_t bytes_per_pixel, uint32_t raw,
                                        uint32_t *color)
{
	switch (bytes_per_pixel) {
	case 4u:
		*color = raw & 0x00ffffffu;
		return true;
	case 2u:
		if ((raw >> 16) != 0u && (raw >> 16) != (raw & 0xffffu))
			return false;
		*color = raw & 0xffffu;
		return true;
	case 1u:
		if ((raw & 0xffffff00u) != 0u && raw != (raw & 0xffu) * 0x01010101u)
			return false;
		*color = raw & 0xffu;
		return true;
	default:
		return false;
	}
}

#endif
