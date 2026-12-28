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

/* Bytes per pixel for a BITBLT_MULTI between two surfaces of one datatype.
 * RRG 3-173 datatype 12 is packed YUV 4:2:2, two bytes per pixel, and a
 * same-type SRCCOPY moves those bytes without looking at them. It is kept out
 * of ati_r128_gui_bytes_per_pixel() because paints, host data and colour
 * compares would read an RGB or indexed value into it. Type 11 (the other
 * 4:2:2 order) has not been seen from a guest, so it stays refused. */
#define ATI_R128_TYPE_YUV422_YVYU 12u
static inline uint32_t ati_r128_gui_copy_bytes_per_pixel(uint32_t gui)
{
	return ati_r128_gui_dst_type(gui) == ATI_R128_TYPE_YUV422_YVYU
	    ? 2u : ati_r128_gui_bytes_per_pixel(gui);
}

/* CNTL_SCALING (0x96) SETTINGS this engine draws: explicit source and
 * destination pitch/offset plus an explicit scissor (flags 0xb), no brush,
 * colour source from memory, SRCCOPY, conversion temperature 0 (RRG 3-174: red
 * at 6500 K, green and blue at 9300 K), and the write-time resets of compare
 * and write mask (bits 28 and 30). Every bit except the destination datatype is
 * compared, so another ROP, brush, set of optional
 * words or conversion temperature is refused instead of drawn as this one.
 * Destinations are the two seen from a guest: 3 (xRGB1555, "Thousands") and
 * 6 (xRGB8888, "Millions"). */
static inline bool ati_r128_gui_yuv_scale_supported(uint32_t gui)
{
	const uint32_t type = ati_r128_gui_dst_type(gui);
	return (gui & ~0x00000f00u) == 0x52cc30fbu && (type == 3u || type == 6u);
}

/* The eleven CNTL_SCALING body words after SETTINGS. No public document found
 * describes this packet. The fields come from iMovie 2.0.1's packets, matched
 * to registers that are documented. From word 4 on, the known ones follow the
 * address order RRG appendix B.3 gives for SCALE_OFFSET_0, SCALE_PITCH,
 * SCALE_X_INC, SCALE_Y_INC, SCALE_DST_X_Y and SCALE_DST_HEIGHT_WIDTH, whose
 * names also give the halves of words 9 and 10. Words marked "exact" are
 * compared, and any other value is refused:
 *   0  exact 0x100. In the MISC_3D_STATE_CNTL layout (RRG 3-256) that is
 *      SCALE_3D_FN = scaling with SCALE_PIX_REP = 0, "blend pixels".
 *   1  TEX_CNTL: iMovie sends 0 in Millions and 0x100 in Thousands, which is
 *      DITHER_ENABLE in X.Org's r128_reg.h. Allowed only at 15 bpp.
 *   2  exact 0, meaning unknown
 *   3  source datatype, exact 12
 *   4  source byte offset; 5 source pitch in units of eight pixels
 *   6  exact 0, meaning unknown
 *   7,8 source step per destination pixel and row, 16.16
 *   9  destination X (high half) and Y (low half)
 *   10 destination height (high half) and width (low half); BITBLT_MULTI has
 *      these two the other way round */
#define ATI_R128_SCALE_BODY_WORDS 11u
struct AtiR128YuvScale {
	uint32_t src_offset, src_pitch;             /* bytes, pixels */
	uint32_t dst_offset, dst_pitch, dst_type;   /* bytes, pixels, datatype */
	uint32_t clip_left, clip_top, clip_right, clip_bottom; /* half-open */
	uint32_t x_step, y_step;                    /* 16.16 */
	uint32_t dst_x, dst_y, width, height;
};

/* Fill the fields a scaling body carries. The caller has already set the source,
 * destination and destination datatype from SETTINGS. The body names the source a second time and
 * which copy the chip obeys is unknown, so a disagreement is refused. */
static inline bool ati_r128_decode_yuv_scale_body(
    const uint32_t body[ATI_R128_SCALE_BODY_WORDS], struct AtiR128YuvScale *s)
{
	if (body[0] != 0x100u || body[2] != 0u ||
	    (body[1] != 0u && !(body[1] == 0x100u && s->dst_type == 3u)) ||
	    body[3] != ATI_R128_TYPE_YUV422_YVYU || body[6] != 0u ||
	    body[4] != s->src_offset || body[5] > 0x3ffu ||
	    body[5] * 8u != s->src_pitch)
		return false;
	s->x_step = body[7];
	s->y_step = body[8];
	s->dst_x = body[9] >> 16u;
	s->dst_y = body[9] & 0xffffu;
	s->width = body[10] & 0xffffu;
	s->height = body[10] >> 16u;
	return true;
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
