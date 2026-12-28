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
#include <string.h>

#include "ati_r128_2d.h"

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
	if (bpp == 4u)
		return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
	if (bpp == 2u)
		return ((uint32_t)p[0] << 8) | (uint32_t)p[1];
	return (uint32_t)p[0];
}

static inline void ati_r128_store_pixel(uint8_t *p, uint32_t bpp, uint32_t v)
{
	if (bpp == 4u) {
		p[0] = (uint8_t)(v >> 24);
		p[1] = (uint8_t)(v >> 16);
		p[2] = (uint8_t)(v >> 8);
		p[3] = (uint8_t)v;
	} else if (bpp == 2u) {
		p[0] = (uint8_t)(v >> 8);
		p[1] = (uint8_t)v;
	} else {
		p[0] = (uint8_t)v;
	}
}

/* Fill `count` consecutive big-endian Mac VRAM pixels at `dst` with `v`.
 * Preserves all 8/16/32 bits of `v` using alignment-safe 64-bit / memset
 * stores so callers never fall back to byte-at-a-time loops on solid fills. */
static inline void ati_r128_fill_span(uint8_t *dst, uint32_t count,
                                      uint32_t bpp, uint32_t v)
{
	if (count == 0u)
		return;
	if (bpp == 1u) {
		const uint8_t b = (uint8_t)(v & 0xffu);
		if (count == 1u) {
			dst[0] = b;
			return;
		}
		if (count <= 16u) {
			const uint64_t pat64 = (uint64_t)b * 0x0101010101010101ull;
			if (count >= 8u) {
				memcpy(dst, &pat64, 8);
				memcpy(dst + count - 8u, &pat64, 8);
				return;
			}
			if (count >= 4u) {
				const uint32_t pat32 = (uint32_t)pat64;
				memcpy(dst, &pat32, 4);
				memcpy(dst + count - 4u, &pat32, 4);
				return;
			}
			/* count is 2 or 3: store endpoints and middle/overlap byte branch-free. */
			dst[0] = b;
			dst[count - 1u] = b;
			dst[1] = b;
			return;
		}
		memset(dst, b, count);
		return;
	}
	if (bpp == 2u) {
		const uint8_t hi = (uint8_t)(v >> 8);
		const uint8_t lo = (uint8_t)v;
		if (hi == lo) {
			memset(dst, hi, (size_t)count * 2u);
			return;
		}
		const uint8_t pat8[8] = { hi, lo, hi, lo, hi, lo, hi, lo };
		uint64_t pat64;
		memcpy(&pat64, pat8, 8);
		uint32_t i = 0u;
		for (; i + 4u <= count; i += 4u, dst += 8u)
			memcpy(dst, &pat64, 8);
		for (; i < count; ++i, dst += 2u) {
			dst[0] = hi;
			dst[1] = lo;
		}
		return;
	}
	const uint8_t b0 = (uint8_t)(v >> 24);
	const uint8_t b1 = (uint8_t)(v >> 16);
	const uint8_t b2 = (uint8_t)(v >> 8);
	const uint8_t b3 = (uint8_t)v;
	if (b0 == b1 && b1 == b2 && b2 == b3) {
		memset(dst, b0, (size_t)count * 4u);
		return;
	}
	const uint8_t pat8[8] = { b0, b1, b2, b3, b0, b1, b2, b3 };
	uint64_t pat64;
	uint32_t pat32;
	memcpy(&pat64, pat8, 8);
	memcpy(&pat32, pat8, 4);
	uint32_t i = 0u;
	for (; i + 2u <= count; i += 2u, dst += 8u)
		memcpy(dst, &pat64, 8);
	if (i < count)
		memcpy(dst, &pat32, 4);
}

/* XOR `count` consecutive big-endian Mac VRAM pixels at `dst` with `v`. */
static inline void ati_r128_xor_span(uint8_t *dst, uint32_t count,
                                     uint32_t bpp, uint32_t v)
{
	uint8_t pat8[8];
	if (bpp == 1u) {
		const uint8_t b = (uint8_t)v;
		for (unsigned k = 0u; k < 8u; ++k) pat8[k] = b;
	} else if (bpp == 2u) {
		const uint8_t hi = (uint8_t)(v >> 8);
		const uint8_t lo = (uint8_t)v;
		for (unsigned k = 0u; k < 8u; k += 2u) {
			pat8[k] = hi;
			pat8[k + 1u] = lo;
		}
	} else {
		const uint8_t b0 = (uint8_t)(v >> 24);
		const uint8_t b1 = (uint8_t)(v >> 16);
		const uint8_t b2 = (uint8_t)(v >> 8);
		const uint8_t b3 = (uint8_t)v;
		pat8[0] = pat8[4] = b0;
		pat8[1] = pat8[5] = b1;
		pat8[2] = pat8[6] = b2;
		pat8[3] = pat8[7] = b3;
	}
	uint64_t pat64;
	memcpy(&pat64, pat8, 8);
	const size_t total_bytes = (size_t)count * bpp;
	size_t off = 0u;
	for (; off + 8u <= total_bytes; off += 8u) {
		uint64_t cur;
		memcpy(&cur, dst + off, 8);
		cur ^= pat64;
		memcpy(dst + off, &cur, 8);
	}
	for (; off < total_bytes; ++off)
		dst[off] ^= pat8[off & 7u];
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
	uint8_t *const base = vram + offset + (uint64_t)y * pitch + (uint64_t)x * bpp;
	if (brush->kind == ATI_R128_BRUSH_KIND_SOLID) {
		if (rop == 0xaau)
			return true;	/* D unchanged */
		if (rop == 0xf0u || rop == 0x00u || rop == 0xffu || rop == 0x0fu) {
			const uint32_t fill = rop == 0xf0u ? (brush->fg & mask)
			    : rop == 0x00u ? 0u
			    : rop == 0xffu ? mask
			    : (~brush->fg) & mask;
			const uint64_t total_pixels = (uint64_t)width * height;
			if (x == 0u && width == pitch_pixels && total_pixels <= UINT32_MAX) {
				ati_r128_fill_span(base, (uint32_t)total_pixels, bpp, fill);
				return true;
			}
			for (uint32_t row = 0u; row < height; ++row)
				ati_r128_fill_span(base + (uint64_t)row * pitch, width, bpp, fill);
			return true;
		}
		if (rop == 0x5au || rop == 0x55u) {
			const uint32_t xor_val = (rop == 0x5au ? brush->fg : mask) & mask;
			const uint64_t total_pixels = (uint64_t)width * height;
			if (x == 0u && width == pitch_pixels && total_pixels <= UINT32_MAX) {
				ati_r128_xor_span(base, (uint32_t)total_pixels, bpp, xor_val);
				return true;
			}
			for (uint32_t row = 0u; row < height; ++row)
				ati_r128_xor_span(base + (uint64_t)row * pitch, width, bpp, xor_val);
			return true;
		}
	} else if (rop == 0xf0u) {
		/* PATCOPY with 8x8 mono brush never reads destination pixels. */
		const uint32_t fg = brush->fg & mask;
		const uint32_t bg = brush->bg & mask;
		const bool leave_alone = brush->kind == ATI_R128_BRUSH_MONO_FG_LA;
		for (uint32_t row = 0u; row < height; ++row) {
			const uint32_t py = (y + row + brush->brush_y) & 7u;
			const uint32_t bits = py < 4u ? brush->bitmap0 : brush->bitmap1;
			const uint32_t row_byte = (bits >> (8u * (py & 3u))) & 0xffu;
			uint8_t *pixel = base + (uint64_t)row * pitch;
			if (row_byte == 0x00u) {
				if (!leave_alone)
					ati_r128_fill_span(pixel, width, bpp, bg);
				continue;
			}
			if (row_byte == 0xffu) {
				ati_r128_fill_span(pixel, width, bpp, fg);
				continue;
			}
			for (uint32_t col = 0u; col < width; ++col, pixel += bpp) {
				const uint32_t px = (x + col + brush->brush_x) & 7u;
				const bool set = ((row_byte >> (brush->lsb_first ? px : 7u - px)) &
				                  1u) != 0u;
				if (set)
					ati_r128_store_pixel(pixel, bpp, fg);
				else if (!leave_alone)
					ati_r128_store_pixel(pixel, bpp, bg);
			}
		}
		return true;
	}
	for (uint32_t row = 0u; row < height; ++row) {
		const uint32_t py = (y + row + brush->brush_y) & 7u;
		const uint32_t bits = py < 4u ? brush->bitmap0 : brush->bitmap1;
		const uint32_t row_byte = (bits >> (8u * (py & 3u))) & 0xffu;
		uint8_t *pixel = base + (uint64_t)row * pitch;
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
	if (rop == 0xccu) {
		if (src->type == ATI_R128_SRC_COLOR) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
			/* When swap == bpp / 2 (HOST_BIG_ENDIAN_EN at 16/32 bpp or swap=0
			 * at 8 bpp), the host-endian swap plus big-endian VRAM store is the
			 * identity on the raw LE byte stream of `words` for every depth. */
			if (src->swap == bpp / 2u) {
				const uint8_t *src_bytes = (const uint8_t *)words;
				const size_t copy_bytes = (size_t)(right - left) * bpp;
				for (uint32_t y = top; y < bottom; ++y) {
					const uint64_t index0 =
					    (uint64_t)(y - dst_y) * width + (left - dst_x);
					uint8_t *pixel = vram + offset + (uint64_t)y * pitch +
					    (uint64_t)left * bpp;
					memcpy(pixel, src_bytes + index0 * bpp, copy_bytes);
				}
				return true;
			}
#endif
			for (uint32_t y = top; y < bottom; ++y) {
				uint8_t *pixel = vram + offset + (uint64_t)y * pitch +
				    (uint64_t)left * bpp;
				for (uint32_t x = left; x < right; ++x, pixel += bpp) {
					const uint64_t index =
					    (uint64_t)(y - dst_y) * width + (x - dst_x);
					const uint64_t byte = index * bpp;
					const uint32_t value = ati_r128_host_swap(
					    words[byte / 4u], src->swap);
					const uint32_t s = bpp == 4u ? value
					    : (value >> ((uint32_t)(byte & 3u) * 8u)) & mask;
					ati_r128_store_pixel(pixel, bpp, s & mask);
				}
			}
			return true;
		}
		/* Mono SRCCOPY: expand 32-bit chunks directly without reading VRAM or
		 * running the generic ROP3 bit loop; FG_LA leaves 0-bits untouched. */
		const uint32_t fg = src->fg & mask;
		const uint32_t bg = src->bg & mask;
		const bool leave_alone = src->type == ATI_R128_SRC_MONO_FG_LA;
		for (uint32_t y = top; y < bottom; ++y) {
			uint64_t index = (uint64_t)(y - dst_y) * width + (left - dst_x);
			uint8_t *pixel = vram + offset + (uint64_t)y * pitch +
			    (uint64_t)left * bpp;
			uint32_t rem = right - left;
			while (rem > 0u) {
				const uint32_t bit_in_word = (uint32_t)(index & 31u);
				const uint32_t chunk = (32u - bit_in_word) < rem
				    ? (32u - bit_in_word) : rem;
				const uint32_t value = ati_r128_host_swap(
				    words[index / 32u], src->swap);
				if (value == 0u) {
					if (!leave_alone)
						ati_r128_fill_span(pixel, chunk, bpp, bg);
					pixel += (size_t)chunk * bpp;
					index += chunk;
					rem -= chunk;
					continue;
				}
				if (value == 0xffffffffu) {
					ati_r128_fill_span(pixel, chunk, bpp, fg);
					pixel += (size_t)chunk * bpp;
					index += chunk;
					rem -= chunk;
					continue;
				}
				for (uint32_t k = 0u; k < chunk; ++k, pixel += bpp) {
					const uint32_t bi = bit_in_word + k;
					const uint32_t byte = (value >> ((bi >> 3) * 8u)) & 0xffu;
					const uint32_t bit = bi & 7u;
					const bool set = ((byte >> (src->lsb_first ? bit : 7u - bit)) &
					                  1u) != 0u;
					if (set)
						ati_r128_store_pixel(pixel, bpp, fg);
					else if (!leave_alone)
						ati_r128_store_pixel(pixel, bpp, bg);
				}
				index += chunk;
				rem -= chunk;
			}
		}
		return true;
	}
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

/* RRG-G04500-C 3-178: CLR_CMP_CNTL supports source (FCN_SRC bits 2:0) and
 * destination (FCN_DST bits 10:8) compare, selected by CLR_CMP_SRC bits 25:24
 * (0 = dst, 1 = src, 2 = both). Function 0 = always draw (FALSE/off),
 * 1 = never draw (TRUE/suppress), 4 = draw on equality, 5 = draw on inequality. */
static inline bool ati_r128_cmp_cntl_supported(uint32_t cmp_cntl)
{
	if ((cmp_cntl & ~0x03000707u) != 0u)
		return false;
	const uint32_t src_sel = (cmp_cntl >> 24u) & 3u;
	const uint32_t fcn_src = cmp_cntl & 7u;
	const uint32_t fcn_dst = (cmp_cntl >> 8u) & 7u;
	if (src_sel == 3u)
		return false;
	auto fcn_ok = [](uint32_t fcn) {
		return fcn == 0u || fcn == 1u || fcn == 4u || fcn == 5u;
	};
	if (!fcn_ok(fcn_src) || !fcn_ok(fcn_dst))
		return false;
	if (src_sel == 0u && fcn_src != 0u)
		return false;
	if (src_sel == 1u && fcn_dst != 0u)
		return false;
	return true;
}

static inline bool ati_r128_cmp_allows_pixel(uint32_t cmp_cntl,
                                             uint32_t cmp_src_ref,
                                             uint32_t cmp_dst_ref,
                                             uint32_t cmp_mask,
                                             uint32_t bpp,
                                             uint32_t src_pixel,
                                             uint32_t dst_pixel)
{
	const uint32_t src_sel = (cmp_cntl >> 24u) & 3u;
	const uint32_t fcn_src = cmp_cntl & 7u;
	const uint32_t fcn_dst = (cmp_cntl >> 8u) & 7u;
	const uint32_t eff_mask = cmp_mask & ati_r128_pixel_mask(bpp);
	if ((src_sel == 1u || src_sel == 2u) && fcn_src != 0u) {
		if (fcn_src == 1u)
			return false;
		const bool eq = ((src_pixel ^ cmp_src_ref) & eff_mask) == 0u;
		if ((fcn_src == 4u && !eq) || (fcn_src == 5u && eq))
			return false;
	}
	if ((src_sel == 0u || src_sel == 2u) && fcn_dst != 0u) {
		if (fcn_dst == 1u)
			return false;
		const bool eq = ((dst_pixel ^ cmp_dst_ref) & eff_mask) == 0u;
		if ((fcn_dst == 4u && !eq) || (fcn_dst == 5u && eq))
			return false;
	}
	return true;
}

/* Linear SRCCOPY blit across 8/15/16/32 bpp with full bounds validation and
 * overlap-safe row/direction ordering. */
static inline bool ati_r128_raster_copy(uint8_t *vram, size_t vram_size,
                                        uint64_t src_offset, uint32_t src_pitch,
                                        uint64_t dst_offset, uint32_t dst_pitch,
                                        uint32_t bpp,
                                        uint32_t src_x, uint32_t src_y,
                                        uint32_t dst_x, uint32_t dst_y,
                                        uint32_t width, uint32_t height)
{
	if (vram == NULL ||
	    !ati_r128_raster_extent_ok(vram_size, src_offset, src_pitch, bpp,
	                               src_x, src_y, width, height) ||
	    !ati_r128_raster_extent_ok(vram_size, dst_offset, dst_pitch, bpp,
	                               dst_x, dst_y, width, height))
		return false;
	const uint64_t src_stride = (uint64_t)src_pitch * bpp;
	const uint64_t dst_stride = (uint64_t)dst_pitch * bpp;
	const uint64_t src_start = src_offset + (uint64_t)src_y * src_stride +
	    (uint64_t)src_x * bpp;
	const uint64_t dst_start = dst_offset + (uint64_t)dst_y * dst_stride +
	    (uint64_t)dst_x * bpp;
	const size_t row_bytes = (size_t)width * bpp;
	if (dst_start > src_start) {
		for (uint32_t row = height; row > 0u; --row) {
			const uint32_t r = row - 1u;
			memmove(vram + dst_start + (uint64_t)r * dst_stride,
			        vram + src_start + (uint64_t)r * src_stride,
			        row_bytes);
		}
	} else {
		for (uint32_t r = 0u; r < height; ++r) {
			memmove(vram + dst_start + (uint64_t)r * dst_stride,
			        vram + src_start + (uint64_t)r * src_stride,
			        row_bytes);
		}
	}
	return true;
}

/* Linear color-key transparent SRCCOPY blit (TRANS_BITBLT 0x9c) with overlap-safe
 * pixel traversal and write-mask support. */
static inline bool ati_r128_raster_trans_copy(uint8_t *vram, size_t vram_size,
                                              uint64_t src_offset, uint32_t src_pitch,
                                              uint64_t dst_offset, uint32_t dst_pitch,
                                              uint32_t bpp,
                                              uint32_t src_x, uint32_t src_y,
                                              uint32_t dst_x, uint32_t dst_y,
                                              uint32_t width, uint32_t height,
                                              uint32_t cmp_cntl,
                                              uint32_t cmp_src_ref,
                                              uint32_t cmp_dst_ref,
                                              uint32_t cmp_mask,
                                              uint32_t write_mask)
{
	if (vram == NULL || !ati_r128_cmp_cntl_supported(cmp_cntl) ||
	    !ati_r128_raster_extent_ok(vram_size, src_offset, src_pitch, bpp,
	                               src_x, src_y, width, height) ||
	    !ati_r128_raster_extent_ok(vram_size, dst_offset, dst_pitch, bpp,
	                               dst_x, dst_y, width, height))
		return false;
	const uint64_t src_stride = (uint64_t)src_pitch * bpp;
	const uint64_t dst_stride = (uint64_t)dst_pitch * bpp;
	const uint64_t src_start = src_offset + (uint64_t)src_y * src_stride +
	    (uint64_t)src_x * bpp;
	const uint64_t dst_start = dst_offset + (uint64_t)dst_y * dst_stride +
	    (uint64_t)dst_x * bpp;
	const uint32_t bpp_mask = ati_r128_pixel_mask(bpp);
	const uint32_t wmask = write_mask & bpp_mask;
	const bool reverse = dst_start > src_start;
	for (uint32_t yi = 0u; yi < height; ++yi) {
		const uint32_t r = reverse ? (height - 1u - yi) : yi;
		uint8_t *src_row = vram + src_start + (uint64_t)r * src_stride;
		uint8_t *dst_row = vram + dst_start + (uint64_t)r * dst_stride;
		for (uint32_t xi = 0u; xi < width; ++xi) {
			const uint32_t c = reverse ? (width - 1u - xi) : xi;
			const uint32_t sv = ati_r128_load_pixel(src_row + (size_t)c * bpp, bpp);
			uint8_t *dp = dst_row + (size_t)c * bpp;
			const uint32_t dv = ati_r128_load_pixel(dp, bpp);
			if (!ati_r128_cmp_allows_pixel(cmp_cntl, cmp_src_ref, cmp_dst_ref,
			                               cmp_mask, bpp, sv, dv))
				continue;
			ati_r128_store_pixel(dp, bpp, (dv & ~wmask) | (sv & wmask));
		}
	}
	return true;
}

/* Source step limit. RRG 3-160/161 gives the scaler's increments bits 19:4, four
 * integer and twelve fraction bits (documented for the secondary scaler; assumed
 * the same here), so a step of 16.0 or more has reserved bits set. That register
 * also reserves bits 3:0, but they are used here: iMovie's X step, 0x11f98, sets
 * bit 3. Dropping it would move the last of 640 columns by 0.08 source pixel. */
#define ATI_R128_SCALE_MAX_STEP 0x000fffffu

enum AtiR128ScaleResult {
	ATI_R128_SCALE_DONE = 0,   /* drawn, or entirely clipped away */
	ATI_R128_SCALE_GEOMETRY,   /* size, step, coordinate or row overrun */
	ATI_R128_SCALE_BOUNDS,     /* a surface leaves VRAM */
	ATI_R128_SCALE_OVERLAP     /* source and destination share bytes */
};

/* BT.601 video range, 8.8 fixed point: black is Y=16 and white Y=235. RRG 3-174
 * offers two conversion temperatures but no coefficients, so the card's own
 * matrix is unknown and this standard one is an assumption. iMovie's test clip
 * shows red as Y=62, U=90, V=240; BT.601 red is Y=81 with the same U and V, so
 * its preview is probably dark before it gets here (inferred, not measured). */
static inline uint32_t ati_r128_yuv_to_rgb888(int32_t y, int32_t u, int32_t v)
{
	const int32_t c = 298 * (y - 16) + 128;
	const int32_t rgb[3] = {
		c + 409 * (v - 128),
		c - 100 * (u - 128) - 208 * (v - 128),
		c + 516 * (u - 128)
	};
	uint32_t out = 0u;
	for (unsigned i = 0u; i < 3u; ++i) {
		/* Clamp before shifting: a negative value must not wrap to white. */
		const uint32_t e = rgb[i] <= 0 ? 0u
		    : rgb[i] >= 0xff00 ? 0xffu : (uint32_t)rgb[i] >> 8;
		out = (out << 8) | e;
	}
	return out;
}

/* Scale packed YUV 4:2:2 (bytes U Y0 V Y1) to an RGB surface of datatype 3
 * (xRGB1555) or 6 (xRGB8888, stored 00RRGGBB).
 *
 * Every field is guest-supplied. All checks run before the first store, so a
 * refused operation changes no pixel, and the 2048 x 2048 size limit bounds the
 * work of one packet even when the scissor hides all of it.
 *
 * Sampling is a 2 x 2 linear blend. The packet selects "blend pixels", and its
 * steps are (source size - 1) / destination size, which keeps the right and
 * lower neighbours inside the source; a nearest sampler would not need the
 * minus one. The chip's exact filter is unknown: 8 fraction bits, blending
 * before colour conversion and one chroma sample held for both pixels of a
 * pair are choices made here. At 15 bpp the guest asks for dithering; the
 * pattern is not documented, so this truncates and smooth areas can band. */
static inline enum AtiR128ScaleResult ati_r128_raster_scale_yuv(
    uint8_t *vram, size_t vram_size, const struct AtiR128YuvScale *s)
{
	const uint32_t bpp = s->dst_type == 6u ? 4u
	    : s->dst_type == 3u ? 2u : 0u;
	/* RRG 3-139: coordinates are signed 14-bit; only nonnegative ones are
	 * drawn, as in the other 2D lanes. */
	if (vram == NULL || bpp == 0u ||
	    ((s->dst_x | s->dst_y) & ~0x1fffu) != 0u ||
	    s->width == 0u || s->height == 0u ||
	    s->width > ATI_R128_2D_MAX_PITCH_PIXELS ||
	    s->height > ATI_R128_2D_MAX_HEIGHT ||
	    s->x_step == 0u || s->x_step > ATI_R128_SCALE_MAX_STEP ||
	    s->y_step == 0u || s->y_step > ATI_R128_SCALE_MAX_STEP)
		return ATI_R128_SCALE_GEOMETRY;
	/* Last source column and row the blend can weight, rounded up to include
	 * the second tap. These cannot overflow: 2047 * 0xfffff < 2^31. The packet
	 * carries no source size, so the stride is the only column limit: beyond
	 * it a read would silently continue on the next row. */
	const uint32_t last_x = ((s->width - 1u) * s->x_step + 0xffffu) >> 16;
	const uint32_t last_y = ((s->height - 1u) * s->y_step + 0xffffu) >> 16;
	const uint32_t src_columns = (last_x | 1u) + 1u; /* whole U Y V Y pairs */
	if (src_columns > s->src_pitch)
		return ATI_R128_SCALE_GEOMETRY;
	if (!ati_r128_raster_extent_ok(vram_size, s->src_offset, s->src_pitch, 2u,
	                               0u, 0u, src_columns, last_y + 1u))
		return ATI_R128_SCALE_BOUNDS;
	const uint32_t left = s->dst_x > s->clip_left ? s->dst_x : s->clip_left;
	const uint32_t top = s->dst_y > s->clip_top ? s->dst_y : s->clip_top;
	const uint32_t right = s->dst_x + s->width < s->clip_right
	    ? s->dst_x + s->width : s->clip_right;
	const uint32_t bottom = s->dst_y + s->height < s->clip_bottom
	    ? s->dst_y + s->height : s->clip_bottom;
	if (left >= right || top >= bottom)
		return ATI_R128_SCALE_DONE;
	if (!ati_r128_raster_extent_ok(vram_size, s->dst_offset, s->dst_pitch, bpp,
	                               left, top, right - left, bottom - top))
		return ATI_R128_SCALE_BOUNDS;
	/* A scale has no copy direction that keeps unread source pixels intact.
	 * Compare whole byte ranges: this also refuses interleaved but disjoint
	 * rectangles on one surface, which no guest has been seen to use. */
	const uint64_t src_stride = (uint64_t)s->src_pitch * 2u;
	const uint64_t dst_stride = (uint64_t)s->dst_pitch * bpp;
	const uint64_t src_begin = s->src_offset;
	const uint64_t src_end = src_begin + last_y * src_stride +
	    (uint64_t)src_columns * 2u;
	const uint64_t dst_begin = s->dst_offset + top * dst_stride +
	    (uint64_t)left * bpp;
	const uint64_t dst_end = s->dst_offset + (bottom - 1u) * dst_stride +
	    (uint64_t)right * bpp;
	if (src_begin < dst_end && dst_begin < src_end)
		return ATI_R128_SCALE_OVERLAP;
	for (uint32_t y = top; y < bottom; ++y) {
		/* Steps count from the unclipped origin, so clipping hides pixels
		 * without moving the picture. */
		const uint32_t v_pos = (y - s->dst_y) * s->y_step;
		const uint32_t y0 = v_pos >> 16;
		const uint32_t y1 = y0 < last_y ? y0 + 1u : last_y;
		const uint32_t fy = (v_pos >> 8) & 0xffu;
		const uint8_t *row0 = vram + src_begin + y0 * src_stride;
		const uint8_t *row1 = vram + src_begin + y1 * src_stride;
		uint8_t *out = vram + dst_begin + (y - top) * dst_stride;
		uint32_t u_pos = (left - s->dst_x) * s->x_step;
		for (uint32_t x = left; x < right; ++x, u_pos += s->x_step, out += bpp) {
			const uint32_t x0 = u_pos >> 16;
			const uint32_t x1 = x0 < last_x ? x0 + 1u : last_x;
			const uint32_t fx = (u_pos >> 8) & 0xffu;
			/* Byte positions of Y, U and V for each column. */
			const uint32_t a[3] = {x0 * 2u + 1u, (x0 & ~1u) * 2u,
			                       (x0 & ~1u) * 2u + 2u};
			const uint32_t b[3] = {x1 * 2u + 1u, (x1 & ~1u) * 2u,
			                       (x1 & ~1u) * 2u + 2u};
			int32_t yuv[3];
			for (unsigned i = 0u; i < 3u; ++i) {
				const uint32_t t = row0[a[i]] * (256u - fx) + row0[b[i]] * fx;
				const uint32_t l = row1[a[i]] * (256u - fx) + row1[b[i]] * fx;
				yuv[i] = (int32_t)((t * (256u - fy) + l * fy + 0x8000u) >> 16);
			}
			const uint32_t rgb = ati_r128_yuv_to_rgb888(yuv[0], yuv[1], yuv[2]);
			const uint32_t r = rgb >> 16, g = (rgb >> 8) & 0xffu, bl = rgb & 0xffu;
			ati_r128_store_pixel(out, bpp, s->dst_type == 6u ? rgb
			    : (r >> 3) << 10 | (g >> 3) << 5 | bl >> 3);
		}
	}
	return ATI_R128_SCALE_DONE;
}

#endif
