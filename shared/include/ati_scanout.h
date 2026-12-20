/*
 * ati_scanout.h - pure host presentation helpers for the native Rage128 path.
 *
 * The real ATY,Rage128Pk NDRV is allowed to change QuickDraw's live PixMap
 * independently of the VModes entry that originally sized the SDL window.
 * These helpers deliberately know nothing about SDL or guest memory: the
 * caller validates the mapped BAR extent and snapshots it, then this unit
 * validates the measured PixMap shape and converts that immutable snapshot.
 * Keeping this seam pure makes the byte order and scaling contract testable
 * without booting a ROM (see SheepShaver/src/machine/test_ati_scanout.cpp).
 */
#ifndef ATI_SCANOUT_H
#define ATI_SCANOUT_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__aarch64__) && defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
#include <arm_neon.h>
#define ATI_SCANOUT_NEON_LE 1
#else
#define ATI_SCANOUT_NEON_LE 0
#endif

struct AtiScanoutDescriptor {
	int width;
	int height;
	int row_bytes;
	int pixel_type;
	int pixel_size;
	int component_count;
	int component_size;
};

inline bool ati_scanout_is_measured_rgb555(const AtiScanoutDescriptor &d)
{
	return d.width > 0 && d.height > 0 && d.row_bytes >= d.width * 2 &&
	       d.pixel_type == 16 && d.pixel_size == 16 &&
	       d.component_count == 3 && d.component_size == 5;
}

inline bool ati_scanout_is_measured_xrgb8888(const AtiScanoutDescriptor &d)
{
	return d.width > 0 && d.height > 0 && d.row_bytes >= d.width * 4 &&
	       d.pixel_type == 16 && d.pixel_size == 32 &&
	       d.component_count == 3 && d.component_size == 8;
}

// A bootstrap PixMap can match this format before the native driver owns it.
inline bool ati_scanout_accept_xrgb8888(const AtiScanoutDescriptor &d,
                                       bool native_active, bool restored_driver)
{
	return (native_active || restored_driver) && ati_scanout_is_measured_xrgb8888(d);
}

inline bool ati_scanout_is_measured_indexed8(const AtiScanoutDescriptor &d)
{
	return d.width > 0 && d.height > 0 && d.row_bytes >= d.width &&
	       d.pixel_type == 0 && d.pixel_size == 8 &&
	       d.component_count == 1 && d.component_size == 8;
}

/* Classic direct-16 pixels in the measured PixMap are big-endian xRGB1555.
 * The staging SDL_Surface is described by R/G/B/A masks ff000000/00ff0000/
 * 0000ff00/000000ff, so return its native numeric RRGGBBAA word. */
inline uint32_t ati_rgb555_be_to_surface_rgba8888(const uint8_t *p)
{
	const uint16_t pixel = (uint16_t)((uint16_t)p[0] << 8) | p[1];
	uint32_t r = (pixel >> 10) & 0x1f;
	uint32_t g = (pixel >> 5) & 0x1f;
	uint32_t b = pixel & 0x1f;
	r = (r << 3) | (r >> 2);
	g = (g << 3) | (g >> 2);
	b = (b << 3) | (b >> 2);
	return (r << 24) | (g << 16) | (b << 8) | 0xffu;
}

/* The Finder-reaching NDRV changes the same live PixMap to direct 32-bit
 * xRGB8888.  Exit-time BAR0 reads measured guest words 0x00ffffff,
 * 0x00f0f0d9, and 0x00ebe9d7 at the mechanism site: the high byte is unused
 * and the remaining bytes are red, green, and blue in guest byte order.  The
 * SDL/VNC staging surface instead wants native numeric RRGGBBAA. */
inline uint32_t ati_xrgb8888_be_to_surface_rgba8888(const uint8_t *p)
{
	return ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 8) | 0xffu;
}

/* SDL's streaming texture is SDL_PIXELFORMAT_ARGB8888 (numeric AARRGGBB).
 * This explicit seam keeps the surface correctly described to VNC while
 * avoiding the legacy guest-word byte swap that would exchange red and blue. */
inline uint32_t ati_surface_rgba8888_to_argb8888(uint32_t pixel)
{
	return 0xff000000u | (pixel >> 8);
}

/* #2660: the host staging surface follows the guest's live mode instead of
 * staying at the prefs `screen` size. Converting 640x480 into 800x600 (x1.25)
 * doubles every fourth row and column, and 1024x768 into 800x600 drops about
 * a fifth of them, so 1-pixel text strokes vanish; SiliconSheep then rescales
 * that already-resampled frame a second time. A 1:1 surface removes the first
 * resample entirely (the converters below are the identity at equal extents).
 *
 * Returns true when the caller should recreate the staging surface at
 * guest_width x guest_height. Deliberate limits:
 *  - Host-only. This never requests a guest mode: host-driven DMSetDisplayMode
 *    under the ATI NDRV is a known hang (#331 Round 183), so the guest stays
 *    the only author of its mode and the host merely follows it.
 *  - Bounded to ATI_SCANOUT_FOLLOW_MIN..MAX per axis. Anything outside is not a
 *    display mode the Rage 128 NDRV publishes (its largest is 1600x1200); a
 *    torn or garbage PixMap must not allocate a giant surface, so it keeps the
 *    existing surface and the nearest-scaled fallback. */
#define ATI_SCANOUT_FOLLOW_MIN 320
#define ATI_SCANOUT_FOLLOW_MAX 2048
inline bool ati_scanout_host_should_follow(int guest_width, int guest_height,
	                                       int host_width, int host_height)
{
	if (guest_width < ATI_SCANOUT_FOLLOW_MIN || guest_height < ATI_SCANOUT_FOLLOW_MIN * 3 / 4 ||
	    guest_width > ATI_SCANOUT_FOLLOW_MAX || guest_height > ATI_SCANOUT_FOLLOW_MAX)
		return false;
	return guest_width != host_width || guest_height != host_height;
}

/* Map one axis of an absolute point between two extents, endpoint to endpoint
 * (0 -> 0, from-1 -> to-1), clamping out-of-range input. Shared by the ATI
 * cursor (guest -> host) and absolute pointer (host -> guest) mappings in
 * video_sdl3.cpp. Equal extents are the identity. */
inline int ati_map_display_axis(int value, int from_extent, int to_extent)
{
	if (from_extent <= 1 || to_extent <= 1)
		return value;
	if (value < 0)
		value = 0;
	else if (value >= from_extent)
		value = from_extent - 1;
	return (int)(((int64_t)value * (to_extent - 1) + (from_extent - 1) / 2) /
	             (from_extent - 1));
}

/* #2660: the coordinate space an absolute pointer event arrives in.
 *
 * Technical: host mouse events carry WINDOW points, which
 * SDL_ConvertEventToRenderCoordinates maps into the renderer's logical size
 * (the staging surface). VNC pointer events carry RFB framebuffer pixels, and
 * the VNC framebuffer is always sized from that same staging surface
 * (VNCServerUpdate -> vnc_ensure_server), so they are ALREADY in logical
 * units. Passing them through the window conversion was the identity only
 * while window, logical size and framebuffer were all 800x600. Once the
 * surface follows a 640x480 guest, a hidden (SiliconSheep Console) or
 * not-yet-resized 800x600 window turns every VNC point into 0.8x of itself.
 *
 * Plain: clicks from VNC must not be rescaled for a window they never came
 * from; the golden harness's Continue click at (515,384) landed at (412,307).
 *
 * This does not establish anything about a VNC client that ignores the
 * DesktopSize resize and keeps sending old-geometry points; such a client is
 * wrong regardless of how the server maps them. */
enum AtiPointerSpace {
	ATI_POINTER_WINDOW_POINTS,		/* real host mouse: window coordinates */
	ATI_POINTER_STAGING_PIXELS,		/* VNC: framebuffer == staging surface pixels */
};

inline bool ati_pointer_needs_window_to_render(AtiPointerSpace space)
{
	return space == ATI_POINTER_WINDOW_POINTS;
}

/* Centre-sampled nearest scaling covers both source edges. The usual
 * floor(dst * src / dst_extent) drops the final source row/column when an
 * 800x600 native mode is fitted into the historical 640x480 host window. */
inline int ati_nearest_source_coordinate(int destination, int source_extent,
	                                     int destination_extent)
{
	return (int)(((uint64_t)(2 * destination + 1) * (uint64_t)source_extent) /
	             (uint64_t)(2 * destination_extent));
}

struct AtiDirtyRect {
	int x;
	int y;
	int w;
	int h;
};

struct AtiRowSpan {
	int x0;
	int x1;
};

inline void ati_convert_rgb555_row_1to1(const uint8_t * __restrict src,
	                                    uint32_t * __restrict dst,
	                                    int count)
{
	int x = 0;
#if ATI_SCANOUT_NEON_LE
	const uint16x8_t mask1f = vdupq_n_u16(0x001fu);
	const uint8x8_t alpha_ff = vdup_n_u8(0xffu);
	for (; x + 8 <= count; x += 8) {
		const uint8x16_t raw = vld1q_u8(src + (size_t)x * 2u);
		const uint16x8_t px = vreinterpretq_u16_u8(vrev16q_u8(raw));
		const uint8x8_t r5 = vmovn_u16(vandq_u16(vshrq_n_u16(px, 10), mask1f));
		const uint8x8_t g5 = vmovn_u16(vandq_u16(vshrq_n_u16(px, 5), mask1f));
		const uint8x8_t b5 = vmovn_u16(vandq_u16(px, mask1f));
		const uint8x8_t r8 = vorr_u8(vshl_n_u8(r5, 3), vshr_n_u8(r5, 2));
		const uint8x8_t g8 = vorr_u8(vshl_n_u8(g5, 3), vshr_n_u8(g5, 2));
		const uint8x8_t b8 = vorr_u8(vshl_n_u8(b5, 3), vshr_n_u8(b5, 2));
		uint8x8x4_t rgba;
		rgba.val[0] = alpha_ff;
		rgba.val[1] = b8;
		rgba.val[2] = g8;
		rgba.val[3] = r8;
		vst4_u8(reinterpret_cast<uint8_t *>(dst + x), rgba);
	}
#endif
	for (; x < count; ++x)
		dst[x] = ati_rgb555_be_to_surface_rgba8888(src + (size_t)x * 2u);
}

inline void ati_convert_xrgb8888_row_1to1(const uint8_t * __restrict src,
	                                      uint32_t * __restrict dst,
	                                      int count)
{
	int x = 0;
#if ATI_SCANOUT_NEON_LE
	const uint32x4_t alpha_ff = vdupq_n_u32(0x000000ffu);
	for (; x + 8 <= count; x += 8) {
		const uint32x4_t s0 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(src + (size_t)x * 4u)));
		const uint32x4_t s1 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(src + (size_t)(x + 4) * 4u)));
		vst1q_u32(dst + x, vorrq_u32(vshlq_n_u32(s0, 8), alpha_ff));
		vst1q_u32(dst + x + 4, vorrq_u32(vshlq_n_u32(s1, 8), alpha_ff));
	}
	for (; x + 4 <= count; x += 4) {
		const uint32x4_t s0 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(src + (size_t)x * 4u)));
		vst1q_u32(dst + x, vorrq_u32(vshlq_n_u32(s0, 8), alpha_ff));
	}
#endif
	for (; x < count; ++x)
		dst[x] = ati_xrgb8888_be_to_surface_rgba8888(src + (size_t)x * 4u);
}

inline void ati_convert_indexed8_row_1to1(const uint8_t * __restrict src,
	                                      const uint32_t palette[256],
	                                      uint32_t * __restrict dst,
	                                      int count)
{
	int x = 0;
	for (; x + 4 <= count; x += 4) {
		dst[x + 0] = palette[src[x + 0]];
		dst[x + 1] = palette[src[x + 1]];
		dst[x + 2] = palette[src[x + 2]];
		dst[x + 3] = palette[src[x + 3]];
	}
	for (; x < count; ++x)
		dst[x] = palette[src[x]];
}

inline void ati_convert_surface_rgba8888_to_argb8888_row(
	const uint32_t * __restrict src,
	uint32_t * __restrict dst,
	int count)
{
	int x = 0;
#if ATI_SCANOUT_NEON_LE
	const uint32x4_t alpha_hi = vdupq_n_u32(0xff000000u);
	for (; x + 8 <= count; x += 8) {
		const uint32x4_t v0 = vld1q_u32(src + x);
		const uint32x4_t v1 = vld1q_u32(src + x + 4);
		vst1q_u32(dst + x, vorrq_u32(vshrq_n_u32(v0, 8), alpha_hi));
		vst1q_u32(dst + x + 4, vorrq_u32(vshrq_n_u32(v1, 8), alpha_hi));
	}
	for (; x + 4 <= count; x += 4) {
		const uint32x4_t v0 = vld1q_u32(src + x);
		vst1q_u32(dst + x, vorrq_u32(vshrq_n_u32(v0, 8), alpha_hi));
	}
#endif
	for (; x < count; ++x)
		dst[x] = ati_surface_rgba8888_to_argb8888(src[x]);
}

inline void ati_build_sx_lut(int source_width, int destination_width,
	                         int *stack_lut, int stack_cap,
	                         std::vector<int> &heap_lut,
	                         const int *&out_lut)
{
	int *lut = stack_lut;
	if (destination_width > stack_cap) {
		heap_lut.resize((size_t)destination_width);
		lut = heap_lut.data();
	}
	for (int x = 0; x < destination_width; ++x)
		lut[x] = ati_nearest_source_coordinate(x, source_width, destination_width);
	out_lut = lut;
}

inline void ati_convert_rgb555_snapshot(const uint8_t *source,
	                                    const AtiScanoutDescriptor &d,
	                                    uint32_t *destination,
	                                    int destination_width,
	                                    int destination_height,
	                                    int destination_pitch_bytes)
{
	if (d.width == destination_width && d.height == destination_height) {
		for (int y = 0; y < destination_height; ++y) {
			const uint8_t *source_row = source + (size_t)y * (size_t)d.row_bytes;
			uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
			                                         (size_t)y * (size_t)destination_pitch_bytes);
			ati_convert_rgb555_row_1to1(source_row, destination_row, destination_width);
		}
		return;
	}
	int stack_lut[2048];
	std::vector<int> heap_lut;
	const int *sx_lut = NULL;
	ati_build_sx_lut(d.width, destination_width, stack_lut, 2048, heap_lut, sx_lut);
	for (int y = 0; y < destination_height; ++y) {
		const int sy = ati_nearest_source_coordinate(y, d.height, destination_height);
		const uint8_t *source_row = source + (size_t)sy * (size_t)d.row_bytes;
		uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
		                                         (size_t)y * (size_t)destination_pitch_bytes);
		for (int x = 0; x < destination_width; ++x)
			destination_row[x] = ati_rgb555_be_to_surface_rgba8888(source_row + (size_t)sx_lut[x] * 2u);
	}
}

inline void ati_convert_xrgb8888_snapshot(const uint8_t *source,
	                                      const AtiScanoutDescriptor &d,
	                                      uint32_t *destination,
	                                      int destination_width,
	                                      int destination_height,
	                                      int destination_pitch_bytes)
{
	if (d.width == destination_width && d.height == destination_height) {
		for (int y = 0; y < destination_height; ++y) {
			const uint8_t *source_row = source + (size_t)y * (size_t)d.row_bytes;
			uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
			                                         (size_t)y * (size_t)destination_pitch_bytes);
			ati_convert_xrgb8888_row_1to1(source_row, destination_row, destination_width);
		}
		return;
	}
	int stack_lut[2048];
	std::vector<int> heap_lut;
	const int *sx_lut = NULL;
	ati_build_sx_lut(d.width, destination_width, stack_lut, 2048, heap_lut, sx_lut);
	for (int y = 0; y < destination_height; ++y) {
		const int sy = ati_nearest_source_coordinate(y, d.height, destination_height);
		const uint8_t *source_row = source + (size_t)sy * (size_t)d.row_bytes;
		uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
		                                         (size_t)y * (size_t)destination_pitch_bytes);
		for (int x = 0; x < destination_width; ++x)
			destination_row[x] = ati_xrgb8888_be_to_surface_rgba8888(source_row + (size_t)sx_lut[x] * 4u);
	}
}

inline void ati_convert_indexed8_snapshot(const uint8_t *source,
	                                      const AtiScanoutDescriptor &d,
	                                      const uint32_t palette[256],
	                                      uint32_t *destination,
	                                      int destination_width,
	                                      int destination_height,
	                                      int destination_pitch_bytes)
{
	if (d.width == destination_width && d.height == destination_height) {
		for (int y = 0; y < destination_height; ++y) {
			const uint8_t *source_row = source + (size_t)y * (size_t)d.row_bytes;
			uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
			                                         (size_t)y * (size_t)destination_pitch_bytes);
			ati_convert_indexed8_row_1to1(source_row, palette, destination_row, destination_width);
		}
		return;
	}
	int stack_lut[2048];
	std::vector<int> heap_lut;
	const int *sx_lut = NULL;
	ati_build_sx_lut(d.width, destination_width, stack_lut, 2048, heap_lut, sx_lut);
	for (int y = 0; y < destination_height; ++y) {
		const int sy = ati_nearest_source_coordinate(y, d.height, destination_height);
		const uint8_t *source_row = source + (size_t)sy * (size_t)d.row_bytes;
		uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
		                                         (size_t)y * (size_t)destination_pitch_bytes);
		for (int x = 0; x < destination_width; ++x)
			destination_row[x] = palette[source_row[sx_lut[x]]];
	}
}

/* Locate the first row whose visible pixels differ between live BAR0 and the
 * previous immutable snapshot. Returns -1 when every visible pixel matches. */
inline int ati_find_first_dirty_row(const uint8_t *src,
	                                const uint8_t *snapshot,
	                                int width,
	                                int height,
	                                int row_bytes,
	                                int bytes_per_pixel)
{
	const size_t visible_bytes = (size_t)width * (size_t)bytes_per_pixel;
	for (int y = 0; y < height; ++y) {
		const size_t off = (size_t)y * (size_t)row_bytes;
		if (std::memcmp(snapshot + off, src + off, visible_bytes) != 0)
			return y;
	}
	return -1;
}

/* Return true and the half-open byte range [out_first, out_last) enclosing all
 * differences between a[0..n) and b[0..n), or false if identical. Scanning from
 * both ends avoids a redundant full-row compare when the whole row changed. */
inline bool ati_row_find_diff_bytes(const uint8_t *a,
	                                const uint8_t *b,
	                                size_t n,
	                                size_t *out_first,
	                                size_t *out_last)
{
	size_t first = 0;
#if ATI_SCANOUT_NEON_LE
	while (first + 64u <= n) {
		const uint8x16_t e0 = vceqq_u8(vld1q_u8(a + first), vld1q_u8(b + first));
		const uint8x16_t e1 = vceqq_u8(vld1q_u8(a + first + 16u), vld1q_u8(b + first + 16u));
		const uint8x16_t e2 = vceqq_u8(vld1q_u8(a + first + 32u), vld1q_u8(b + first + 32u));
		const uint8x16_t e3 = vceqq_u8(vld1q_u8(a + first + 48u), vld1q_u8(b + first + 48u));
		const uint8x16_t all = vandq_u8(vandq_u8(e0, e1), vandq_u8(e2, e3));
		if (vminvq_u8(all) != 0xffu)
			break;
		first += 64u;
	}
	while (first + 16u <= n) {
		const uint8x16_t eq = vceqq_u8(vld1q_u8(a + first), vld1q_u8(b + first));
		if (vminvq_u8(eq) != 0xffu)
			break;
		first += 16u;
	}
#else
	while (first + 8u <= n) {
		uint64_t wa, wb;
		std::memcpy(&wa, a + first, 8u);
		std::memcpy(&wb, b + first, 8u);
		if (wa != wb)
			break;
		first += 8u;
	}
#endif
	while (first < n && a[first] == b[first])
		++first;
	if (first == n)
		return false;

	size_t last = n;
#if ATI_SCANOUT_NEON_LE
	while (last >= first + 16u) {
		const uint8x16_t eq = vceqq_u8(vld1q_u8(a + last - 16u), vld1q_u8(b + last - 16u));
		if (vminvq_u8(eq) != 0xffu)
			break;
		last -= 16u;
	}
#else
	while (last >= first + 8u) {
		uint64_t wa, wb;
		std::memcpy(&wa, a + last - 8u, 8u);
		std::memcpy(&wb, b + last - 8u, 8u);
		if (wa != wb)
			break;
		last -= 8u;
	}
#endif
	while (last > first && a[last - 1u] == b[last - 1u])
		--last;
	if (last <= first)
		last = first + 1u;

	*out_first = first;
	*out_last = last;
	return true;
}

/* Diff live BAR0 against snapshot starting at start_y, copying only changed
 * pixel spans into snapshot before any watch/conversion step reads snapshot.
 * Unchanged rows/margins stay untouched in both snapshot and staging surface,
 * preserving the snapshot-before-convert monotonicity invariant even under
 * concurrent guest VRAM writes. */
inline bool ati_snapshot_diff_and_copy_rows(const uint8_t *src,
	                                        uint8_t *snapshot,
	                                        int width,
	                                        int height,
	                                        int row_bytes,
	                                        int bytes_per_pixel,
	                                        int start_y,
	                                        AtiRowSpan *row_spans,
	                                        AtiDirtyRect *out_src_dirty)
{
	if (start_y < 0)
		start_y = 0;
	for (int y = 0; y < start_y && y < height; ++y)
		row_spans[y] = {0, 0};

	const size_t bpp = (size_t)bytes_per_pixel;
	const size_t visible_bytes = (size_t)width * bpp;
	int min_x = width, max_x = 0, min_y = height, max_y = 0;

	for (int y = start_y; y < height; ++y) {
		const size_t off = (size_t)y * (size_t)row_bytes;
		const uint8_t *srow = src + off;
		uint8_t *drow = snapshot + off;
		size_t first_byte = 0, last_byte = 0;
		if (!ati_row_find_diff_bytes(srow, drow, visible_bytes, &first_byte, &last_byte)) {
			row_spans[y] = {0, 0};
			continue;
		}
		const int x0 = (int)(first_byte / bpp);
		int x1 = (int)((last_byte + bpp - 1u) / bpp);
		if (x1 > width)
			x1 = width;
		const size_t copy_off = (size_t)x0 * bpp;
		const size_t copy_len = (size_t)(x1 - x0) * bpp;
		std::memcpy(drow + copy_off, srow + copy_off, copy_len);
		row_spans[y] = {x0, x1};
		if (x0 < min_x) min_x = x0;
		if (x1 > max_x) max_x = x1;
		if (y < min_y) min_y = y;
		max_y = y + 1;
	}

	if (max_y > min_y && max_x > min_x) {
		*out_src_dirty = {min_x, min_y, max_x - min_x, max_y - min_y};
		return true;
	}
	*out_src_dirty = {0, 0, 0, 0};
	return false;
}

inline AtiDirtyRect ati_convert_rgb555_dirty_spans(const uint8_t *source,
	                                               const AtiScanoutDescriptor &d,
	                                               const AtiRowSpan *row_spans,
	                                               const AtiDirtyRect &src_dirty,
	                                               uint32_t *destination,
	                                               int destination_width,
	                                               int destination_height,
	                                               int destination_pitch_bytes)
{
	if (src_dirty.w <= 0 || src_dirty.h <= 0)
		return {0, 0, 0, 0};
	if (d.width == destination_width && d.height == destination_height) {
		const int y_end = src_dirty.y + src_dirty.h;
		for (int y = src_dirty.y; y < y_end; ++y) {
			const AtiRowSpan span = row_spans[y];
			if (span.x0 >= span.x1)
				continue;
			const uint8_t *source_row = source + (size_t)y * (size_t)d.row_bytes +
			                            (size_t)span.x0 * 2u;
			uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
			                                         (size_t)y * (size_t)destination_pitch_bytes) +
			                            span.x0;
			ati_convert_rgb555_row_1to1(source_row, destination_row, span.x1 - span.x0);
		}
		return src_dirty;
	}
	int stack_lut[2048];
	std::vector<int> heap_lut;
	const int *sx_lut = NULL;
	ati_build_sx_lut(d.width, destination_width, stack_lut, 2048, heap_lut, sx_lut);
	int dst_y0 = destination_height, dst_y1 = 0;
	for (int y = 0; y < destination_height; ++y) {
		const int sy = ati_nearest_source_coordinate(y, d.height, destination_height);
		if (row_spans[sy].x0 >= row_spans[sy].x1)
			continue;
		const uint8_t *source_row = source + (size_t)sy * (size_t)d.row_bytes;
		uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
		                                         (size_t)y * (size_t)destination_pitch_bytes);
		for (int x = 0; x < destination_width; ++x)
			destination_row[x] = ati_rgb555_be_to_surface_rgba8888(source_row + (size_t)sx_lut[x] * 2u);
		if (y < dst_y0) dst_y0 = y;
		dst_y1 = y + 1;
	}
	if (dst_y1 <= dst_y0)
		return {0, 0, 0, 0};
	return {0, dst_y0, destination_width, dst_y1 - dst_y0};
}

inline AtiDirtyRect ati_convert_xrgb8888_dirty_spans(const uint8_t *source,
	                                                 const AtiScanoutDescriptor &d,
	                                                 const AtiRowSpan *row_spans,
	                                                 const AtiDirtyRect &src_dirty,
	                                                 uint32_t *destination,
	                                                 int destination_width,
	                                                 int destination_height,
	                                                 int destination_pitch_bytes)
{
	if (src_dirty.w <= 0 || src_dirty.h <= 0)
		return {0, 0, 0, 0};
	if (d.width == destination_width && d.height == destination_height) {
		const int y_end = src_dirty.y + src_dirty.h;
		for (int y = src_dirty.y; y < y_end; ++y) {
			const AtiRowSpan span = row_spans[y];
			if (span.x0 >= span.x1)
				continue;
			const uint8_t *source_row = source + (size_t)y * (size_t)d.row_bytes +
			                            (size_t)span.x0 * 4u;
			uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
			                                         (size_t)y * (size_t)destination_pitch_bytes) +
			                            span.x0;
			ati_convert_xrgb8888_row_1to1(source_row, destination_row, span.x1 - span.x0);
		}
		return src_dirty;
	}
	int stack_lut[2048];
	std::vector<int> heap_lut;
	const int *sx_lut = NULL;
	ati_build_sx_lut(d.width, destination_width, stack_lut, 2048, heap_lut, sx_lut);
	int dst_y0 = destination_height, dst_y1 = 0;
	for (int y = 0; y < destination_height; ++y) {
		const int sy = ati_nearest_source_coordinate(y, d.height, destination_height);
		if (row_spans[sy].x0 >= row_spans[sy].x1)
			continue;
		const uint8_t *source_row = source + (size_t)sy * (size_t)d.row_bytes;
		uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
		                                         (size_t)y * (size_t)destination_pitch_bytes);
		for (int x = 0; x < destination_width; ++x)
			destination_row[x] = ati_xrgb8888_be_to_surface_rgba8888(source_row + (size_t)sx_lut[x] * 4u);
		if (y < dst_y0) dst_y0 = y;
		dst_y1 = y + 1;
	}
	if (dst_y1 <= dst_y0)
		return {0, 0, 0, 0};
	return {0, dst_y0, destination_width, dst_y1 - dst_y0};
}

inline AtiDirtyRect ati_convert_indexed8_dirty_spans(const uint8_t *source,
	                                                 const AtiScanoutDescriptor &d,
	                                                 const uint32_t palette[256],
	                                                 const AtiRowSpan *row_spans,
	                                                 const AtiDirtyRect &src_dirty,
	                                                 uint32_t *destination,
	                                                 int destination_width,
	                                                 int destination_height,
	                                                 int destination_pitch_bytes)
{
	if (src_dirty.w <= 0 || src_dirty.h <= 0)
		return {0, 0, 0, 0};
	if (d.width == destination_width && d.height == destination_height) {
		const int y_end = src_dirty.y + src_dirty.h;
		for (int y = src_dirty.y; y < y_end; ++y) {
			const AtiRowSpan span = row_spans[y];
			if (span.x0 >= span.x1)
				continue;
			const uint8_t *source_row = source + (size_t)y * (size_t)d.row_bytes +
			                            (size_t)span.x0;
			uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
			                                         (size_t)y * (size_t)destination_pitch_bytes) +
			                            span.x0;
			ati_convert_indexed8_row_1to1(source_row, palette, destination_row, span.x1 - span.x0);
		}
		return src_dirty;
	}
	int stack_lut[2048];
	std::vector<int> heap_lut;
	const int *sx_lut = NULL;
	ati_build_sx_lut(d.width, destination_width, stack_lut, 2048, heap_lut, sx_lut);
	int dst_y0 = destination_height, dst_y1 = 0;
	for (int y = 0; y < destination_height; ++y) {
		const int sy = ati_nearest_source_coordinate(y, d.height, destination_height);
		if (row_spans[sy].x0 >= row_spans[sy].x1)
			continue;
		const uint8_t *source_row = source + (size_t)sy * (size_t)d.row_bytes;
		uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
		                                         (size_t)y * (size_t)destination_pitch_bytes);
		for (int x = 0; x < destination_width; ++x)
			destination_row[x] = palette[source_row[sx_lut[x]]];
		if (y < dst_y0) dst_y0 = y;
		dst_y1 = y + 1;
	}
	if (dst_y1 <= dst_y0)
		return {0, 0, 0, 0};
	return {0, dst_y0, destination_width, dst_y1 - dst_y0};
}

#endif
