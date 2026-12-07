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

inline void ati_convert_rgb555_snapshot(const uint8_t *source,
	                                    const AtiScanoutDescriptor &d,
	                                    uint32_t *destination,
	                                    int destination_width,
	                                    int destination_height,
	                                    int destination_pitch_bytes)
{
	for (int y = 0; y < destination_height; ++y) {
		const int sy = ati_nearest_source_coordinate(y, d.height,
		                                               destination_height);
		const uint8_t *source_row = source + (size_t)sy * d.row_bytes;
		uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
		                                           (size_t)y * destination_pitch_bytes);
		for (int x = 0; x < destination_width; ++x) {
			const int sx = ati_nearest_source_coordinate(x, d.width,
			                                               destination_width);
			destination_row[x] = ati_rgb555_be_to_surface_rgba8888(source_row + sx * 2);
		}
	}
}


inline void ati_convert_xrgb8888_snapshot(const uint8_t *source,
	                                      const AtiScanoutDescriptor &d,
	                                      uint32_t *destination,
	                                      int destination_width,
	                                      int destination_height,
	                                      int destination_pitch_bytes)
{
	for (int y = 0; y < destination_height; ++y) {
		const int sy = ati_nearest_source_coordinate(y, d.height,
		                                               destination_height);
		const uint8_t *source_row = source + (size_t)sy * d.row_bytes;
		uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
		                                           (size_t)y * destination_pitch_bytes);
		for (int x = 0; x < destination_width; ++x) {
			const int sx = ati_nearest_source_coordinate(x, d.width,
			                                               destination_width);
			destination_row[x] =
			    ati_xrgb8888_be_to_surface_rgba8888(source_row + sx * 4);
		}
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
	for (int y = 0; y < destination_height; ++y) {
		const int sy = ati_nearest_source_coordinate(y, d.height,
		                                               destination_height);
		const uint8_t *source_row = source + (size_t)sy * d.row_bytes;
		uint32_t *destination_row = (uint32_t *)((uint8_t *)destination +
		                                           (size_t)y * destination_pitch_bytes);
		for (int x = 0; x < destination_width; ++x) {
			const int sx = ati_nearest_source_coordinate(x, d.width,
			                                               destination_width);
			destination_row[x] = palette[source_row[sx]];
		}
	}
}

#endif
