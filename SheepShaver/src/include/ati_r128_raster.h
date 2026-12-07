/*
 * ati_r128_raster.h - pure raster helpers for the generalised Rage 128 2D
 * engine (#2660): ROP3, 8x8 mono pattern brushes and HOST_DATA expansion on a
 * caller-owned VRAM buffer. No device state; unit-tested by
 * SheepShaver/src/machine/test_dev_ati_rage128_probe.cpp.
 *
 * Oracles and their limits:
 *   - ROP3 is the standard ternary raster operation (P=0xf0, S=0xcc, D=0xaa),
 *     applied bitwise to the destination pixel value, as the engine does. At
 *     8 bpp that is the palette index; QEMU ati_2d.c implements only SRCCOPY,
 *     PATCOPY, BLACKNESS and WHITENESS, so other ROPs follow the definition.
 *   - HOST_DATA is one continuous pixel stream: a scanline does NOT start on a
 *     dword boundary (QEMU ati_host_data_flush() wraps col at dst.width). Mono
 *     bytes are consumed from the least significant byte of each dword, each
 *     byte MSB first unless GUI_MASTER_CNTL bit 14 (BYTE_PIX_ORDER) is set.
 *     Measured on #2660: the Ps driver's 16-pixel-wide Control Strip triangle
 *     arrives as packed 2-byte rows (ff e0 7f c0 3f 80 ...), which only a
 *     continuous stream draws as a triangle.
 *   - 8x8 mono brush: rows are bytes of BRUSH_DATA0 (rows 0-3) and DATA1
 *     (rows 4-7), low byte first, indexed by SCREEN coordinates plus the
 *     BRUSH_Y_X offset ((y << 8) | x), as X.Org r128_accel.c programs it
 *     (HARDWARE_PATTERN_SCREEN_ORIGIN). The zero-offset case is the one the
 *     existing AtiPM4MonoInvert sink already draws.
 *   - Pixels are stored big-endian (classic Mac VRAM order the native PixMap
 *     scans out): 8 bpp index byte, 16 bpp xRGB1555, 32 bpp 00RRGGBB.
 *
 * Every function validates the whole destination extent before its first
 * write, so a refusal leaves VRAM untouched (no half-drawn rectangle).
 */
#ifndef ATI_R128_RASTER_H
#define ATI_R128_RASTER_H

#include <stddef.h>
#include <stdint.h>

/* Brush kinds this engine draws (GUI_MASTER_CNTL bits 7:4). */
#define ATI_R128_BRUSH_MONO_FG_BG 0x0u
#define ATI_R128_BRUSH_MONO_FG_LA 0x1u
#define ATI_R128_BRUSH_KIND_SOLID 0xdu
/* Source datatypes (GUI_MASTER_CNTL bits 13:12). */
#define ATI_R128_SRC_MONO_FG_BG 0u
#define ATI_R128_SRC_MONO_FG_LA 1u
#define ATI_R128_SRC_COLOR 3u

static inline uint32_t ati_r128_rop3(uint32_t rop, uint32_t p, uint32_t s,
                                     uint32_t d)
{
	uint32_t r = 0u;
	for (uint32_t i = 0u; i < 8u; ++i) {
		if (((rop >> i) & 1u) == 0u)
			continue;
		r |= ((i & 4u) ? p : ~p) & ((i & 2u) ? s : ~s) & ((i & 1u) ? d : ~d);
	}
	return r;
}

/* A ROP reads the pattern (source) iff its result differs between P (S) set
 * and clear for some D and the other operand. */
static inline bool ati_r128_rop_uses_pattern(uint32_t rop)
{
	return ((rop >> 4) & 0x0fu) != (rop & 0x0fu);
}

static inline bool ati_r128_rop_uses_source(uint32_t rop)
{
	return ((rop >> 2) & 0x33u) != (rop & 0x33u);
}

static inline uint32_t ati_r128_pixel_mask(uint32_t bytes_per_pixel)
{
	return bytes_per_pixel == 4u ? 0xffffffffu
	    : bytes_per_pixel == 2u ? 0xffffu : 0xffu;
}

static inline uint32_t ati_r128_load_pixel(const uint8_t *p, uint32_t bpp)
{
	uint32_t v = 0u;
	for (uint32_t i = 0u; i < bpp; ++i)
		v = (v << 8) | p[i];
	return v;
}

static inline void ati_r128_store_pixel(uint8_t *p, uint32_t bpp, uint32_t v)
{
	for (uint32_t i = 0u; i < bpp; ++i)
		p[i] = (uint8_t)(v >> ((bpp - 1u - i) * 8u));
}

/* RRG-G04500-C 3-178: destination compare functions describe the pixels to
 * suppress, hence function 4 draws on equality and 5 draws on inequality.
 * Source compare, combined/HILITE compare and reserved functions are outside
 * this solid-brush path. Refuse them before touching any framebuffer byte. */
static inline bool ati_r128_dst_compare_supported(uint32_t control)
{
	/* GUI bit 28 clears the functions, but leaves CLR_CMP_SRC selected.
	 * An inactive source/both selector is harmless; an active one is not. */
	return control == 0u || control == 0x01000000u || control == 0x02000000u ||
	       control == 0x100u ||
	       control == 0x400u || control == 0x500u;
}

/* True when [x, x+width) x [y, y+height) at `offset`/`pitch_pixels` lies
 * inside the buffer and the stride. */
static inline bool ati_r128_raster_extent_ok(size_t vram_size, uint64_t offset,
                                             uint32_t pitch_pixels,
                                             uint32_t bpp, uint32_t x,
                                             uint32_t y, uint32_t width,
                                             uint32_t height)
{
	if (width == 0u || height == 0u || pitch_pixels == 0u ||
	    (bpp != 1u && bpp != 2u && bpp != 4u) ||
	    (uint64_t)x + width > pitch_pixels)
		return false;
	const uint64_t pitch = (uint64_t)pitch_pixels * bpp;
	const uint64_t end = offset + ((uint64_t)y + height - 1u) * pitch +
	    ((uint64_t)x + width) * bpp;
	return end <= vram_size;
}

struct AtiR128Brush {
	uint32_t kind;          /* ATI_R128_BRUSH_* */
	uint32_t fg, bg;        /* logical pixel values for the destination depth */
	uint32_t bitmap0, bitmap1;
	uint32_t brush_x, brush_y;  /* BRUSH_Y_X offsets, 0..7 */
	bool lsb_first;         /* GUI_MASTER_CNTL bit 14 */
};

/* PAINT one rectangle with a solid or 8x8 mono brush through `rop`, which
 * must not read the source. Returns false (VRAM untouched) on any refusal. */
static inline bool ati_r128_raster_paint(uint8_t *vram, size_t vram_size,
                                         uint64_t offset, uint32_t pitch_pixels,
                                         uint32_t bpp, uint32_t x, uint32_t y,
                                         uint32_t width, uint32_t height,
                                         const AtiR128Brush *brush, uint32_t rop)
{
	if (vram == NULL || brush == NULL || ati_r128_rop_uses_source(rop) ||
	    (brush->kind != ATI_R128_BRUSH_KIND_SOLID &&
	     brush->kind != ATI_R128_BRUSH_MONO_FG_BG &&
	     brush->kind != ATI_R128_BRUSH_MONO_FG_LA) ||
	    brush->brush_x > 7u || brush->brush_y > 7u ||
	    !ati_r128_raster_extent_ok(vram_size, offset, pitch_pixels, bpp, x, y,
	                               width, height))
		return false;
	const uint32_t mask = ati_r128_pixel_mask(bpp);
	const uint64_t pitch = (uint64_t)pitch_pixels * bpp;
	for (uint32_t row = 0u; row < height; ++row) {
		const uint32_t py = (y + row + brush->brush_y) & 7u;
		const uint32_t bits = py < 4u ? brush->bitmap0 : brush->bitmap1;
		const uint32_t row_byte = (bits >> (8u * (py & 3u))) & 0xffu;
		uint8_t *pixel = vram + offset + (uint64_t)(y + row) * pitch +
		    (uint64_t)x * bpp;
		for (uint32_t col = 0u; col < width; ++col, pixel += bpp) {
			uint32_t pat = brush->fg;
			if (brush->kind != ATI_R128_BRUSH_KIND_SOLID) {
				const uint32_t px = (x + col + brush->brush_x) & 7u;
				const bool set = ((row_byte >> (brush->lsb_first ? px : 7u - px)) &
				                  1u) != 0u;
				if (!set && brush->kind == ATI_R128_BRUSH_MONO_FG_LA)
					continue;
				pat = set ? brush->fg : brush->bg;
			}
			const uint32_t dst = ati_r128_load_pixel(pixel, bpp);
			ati_r128_store_pixel(pixel, bpp,
			                     ati_r128_rop3(rop, pat, 0u, dst) & mask);
		}
	}
	return true;
}

/* DP_DATATYPE HOST_BIG_ENDIAN swap applied to each CP dword before the
 * engine consumes it: 0 none, 1 bytes within halfwords, 2 whole dword. */
static inline uint32_t ati_r128_host_swap(uint32_t value, uint32_t mode)
{
	if (mode == 1u)
		return ((value & 0x00ff00ffu) << 8) | ((value & 0xff00ff00u) >> 8);
	if (mode == 2u)
		return (value << 24) | ((value & 0x0000ff00u) << 8) |
		       ((value >> 8) & 0x0000ff00u) | (value >> 24);
	return value;
}

/* Dwords a HOST_DATA blit of width x height consumes: the continuous stream
 * rounded up once, at the end. 0 for an unsupported source type. */
static inline uint64_t ati_r128_hostdata_words(uint32_t src_type, uint32_t bpp,
                                               uint32_t width, uint32_t height)
{
	const uint64_t pixels = (uint64_t)width * height;
	if (src_type == ATI_R128_SRC_COLOR)
		return (pixels * bpp + 3u) / 4u;
	if (src_type == ATI_R128_SRC_MONO_FG_BG || src_type == ATI_R128_SRC_MONO_FG_LA)
		return (pixels + 31u) / 32u;
	return 0u;
}

/* The NUMBER the measured Ps driver authors for the same blit: every row
 * rounded up to whole dwords (Control Strip triangle: 16x6 mono -> 6, menu
 * icon 18x13 at 8 bpp -> 65). The data itself is still continuous; the
 * surplus trailing dwords are never consumed (QEMU ignores HOST_DATA writes
 * once the blit's last row is complete). */
static inline uint64_t ati_r128_hostdata_row_padded_words(uint32_t src_type,
                                                          uint32_t bpp,
                                                          uint32_t width,
                                                          uint32_t height)
{
	const uint64_t bits = src_type == ATI_R128_SRC_COLOR
	    ? (uint64_t)width * bpp * 8u : (uint64_t)width;
	if (src_type != ATI_R128_SRC_COLOR && src_type != ATI_R128_SRC_MONO_FG_BG &&
	    src_type != ATI_R128_SRC_MONO_FG_LA)
		return 0u;
	return ((bits + 31u) / 32u) * height;
}

struct AtiR128HostSource {
	uint32_t type;      /* ATI_R128_SRC_* */
	uint32_t fg, bg;    /* mono expansion colours (logical pixel values) */
	bool lsb_first;     /* GUI_MASTER_CNTL bit 14 */
	uint32_t swap;      /* ati_r128_host_swap mode */
};

/* HOSTDATA_BLT of width x height at (dst_x, dst_y), drawn only inside the
 * clip [clip_left, clip_right) x [clip_top, clip_bottom), through `rop`, which
 * must not read the pattern. `word_count` must cover the continuous stream. */
static inline bool ati_r128_raster_hostdata(uint8_t *vram, size_t vram_size,
                                            uint64_t offset,
                                            uint32_t pitch_pixels, uint32_t bpp,
                                            uint32_t dst_x, uint32_t dst_y,
                                            uint32_t width, uint32_t height,
                                            uint32_t clip_left, uint32_t clip_top,
                                            uint32_t clip_right,
                                            uint32_t clip_bottom,
                                            const uint32_t *words,
                                            uint64_t word_count,
                                            const AtiR128HostSource *src,
                                            uint32_t rop)
{
	if (vram == NULL || words == NULL || src == NULL ||
	    ati_r128_rop_uses_pattern(rop) || src->swap > 2u)
		return false;
	const uint64_t needed = ati_r128_hostdata_words(src->type, bpp, width, height);
	if (needed == 0u || word_count < needed)
		return false;
	const uint64_t right64 = (uint64_t)dst_x + width;
	const uint64_t bottom64 = (uint64_t)dst_y + height;
	const uint32_t left = dst_x > clip_left ? dst_x : clip_left;
	const uint32_t top = dst_y > clip_top ? dst_y : clip_top;
	const uint32_t right = right64 < clip_right ? (uint32_t)right64 : clip_right;
	const uint32_t bottom = bottom64 < clip_bottom ? (uint32_t)bottom64 : clip_bottom;
	if (left >= right || top >= bottom)
		return true;	/* wholly clipped: nothing visible, nothing to do */
	if (!ati_r128_raster_extent_ok(vram_size, offset, pitch_pixels, bpp, left,
	                               top, right - left, bottom - top))
		return false;
	const uint32_t mask = ati_r128_pixel_mask(bpp);
	const uint64_t pitch = (uint64_t)pitch_pixels * bpp;
	for (uint32_t y = top; y < bottom; ++y) {
		uint8_t *pixel = vram + offset + (uint64_t)y * pitch + (uint64_t)left * bpp;
		for (uint32_t x = left; x < right; ++x, pixel += bpp) {
			const uint64_t index = (uint64_t)(y - dst_y) * width + (x - dst_x);
			uint32_t s;
			if (src->type == ATI_R128_SRC_COLOR) {
				const uint64_t byte = index * bpp;
				const uint32_t value = ati_r128_host_swap(
				    words[byte / 4u], src->swap);
				s = bpp == 4u ? value
				    : (value >> ((uint32_t)(byte & 3u) * 8u)) & mask;
			} else {
				const uint32_t value = ati_r128_host_swap(
				    words[index / 32u], src->swap);
				const uint32_t byte = (value >> (((uint32_t)(index / 8u) & 3u) * 8u)) &
				    0xffu;
				const uint32_t bit = (uint32_t)(index & 7u);
				const bool set = ((byte >> (src->lsb_first ? bit : 7u - bit)) & 1u) != 0u;
				if (!set && src->type == ATI_R128_SRC_MONO_FG_LA)
					continue;
				s = set ? src->fg : src->bg;
			}
			const uint32_t dst = ati_r128_load_pixel(pixel, bpp);
			ati_r128_store_pixel(pixel, bpp, ati_r128_rop3(rop, 0u, s, dst) & mask);
		}
	}
	return true;
}

#endif
