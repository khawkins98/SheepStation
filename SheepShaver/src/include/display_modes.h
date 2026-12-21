/*
 *  display_modes.h - Advertised guest display resolutions (issue #632).
 *
 *  The guest's resolution list used to be derived from the configured boot
 *  geometry by DISCARDING every catalogue entry that was not strictly smaller
 *  than it, so a VM booted at 640x480 could only ever be made smaller from the
 *  Monitors control panel. This module owns the list policy instead, so the
 *  guest is offered the full catalogue that fits the host display and the
 *  policy itself is unit-testable without an emulator build.
 *
 *  Apple mode IDs must be DISTINCT across advertised entries -- Display Manager
 *  and the driver's cscGetNextResolution/cscSwitchMode path key on them. Only
 *  sizes with a known Apple ID are advertised, plus the configured geometry
 *  (which may be arbitrary) as the single APPLE_CUSTOM entry.
 */

#ifndef DISPLAY_MODES_H
#define DISPLAY_MODES_H

#include <stdint.h>

/* Upper bound on advertised resolutions. VModes[] in video.cpp holds 256
 * entries total and the driver emits one entry per (resolution, depth) pair
 * with up to 6 depths, so the resolution count must stay <= 32. */
#define NS_DISPLAY_MAX_MODES 32

/* Depths advertised per resolution (1/2/4/8/16/32-bit) -- the VModes[] budget
 * divisor. Kept here so the bound above is checkable in one place. */
#define NS_DISPLAY_MAX_DEPTHS 6

/* Native display BAR0 scanout aperture (16 MiB, matching PCI_DISPLAY_BAR0_SIZE
 * in dev_pci_config.h) and classic QuickDraw 14-bit PixMap rowBytes mask
 * (0x3fff = 16383 bytes). Pairs whose rowBytes exceeds 0x3fff (e.g. 4096x32 =
 * 16384) or whose rowBytes * height exceeds 16 MiB (e.g. 3840x2160x32 =
 * 33,177,600) must be filtered before publication while preserving valid lower
 * depths of the same resolution. Dimensions are also bounded by signed 16-bit
 * QuickDraw Rect coordinates (0x7fff). */
#define NS_DISPLAY_BAR0_APERTURE_BYTES (16u * 1024u * 1024u)
#define NS_DISPLAY_MAX_PIXMAP_ROWBYTES 0x3fffu
#define NS_DISPLAY_MAX_DIMENSION       0x7fff

inline uint32_t NSDisplayBytesPerRowForBits(int width, int bits_per_pixel)
{
	if (width <= 0 || width > NS_DISPLAY_MAX_DIMENSION)
		return 0;
	const uint64_t w = (uint64_t)width;
	uint64_t rb = 0;
	switch (bits_per_pixel) {
	case 1:  rb = (w + 7u) / 8u; break;
	case 2:  rb = (w + 3u) / 4u; break;
	case 4:  rb = (w + 1u) / 2u; break;
	case 8:  rb = w; break;
	case 15:
	case 16: rb = w * 2u; break;
	case 24:
	case 32: rb = w * 4u; break;
	default: return 0;
	}
	return rb <= 0xffffffffULL ? (uint32_t)rb : 0;
}

inline bool NSDisplayModePairValid(int width, int height, int bits_per_pixel,
                                   uint32_t row_bytes = 0,
                                   uint32_t aperture_bytes = NS_DISPLAY_BAR0_APERTURE_BYTES)
{
	if (width <= 0 || height <= 0 ||
	    width > NS_DISPLAY_MAX_DIMENSION || height > NS_DISPLAY_MAX_DIMENSION)
		return false;
	const uint32_t min_rb = NSDisplayBytesPerRowForBits(width, bits_per_pixel);
	if (min_rb == 0)
		return false;
	const uint64_t rb = (row_bytes != 0) ? (uint64_t)row_bytes : (uint64_t)min_rb;
	if (rb < (uint64_t)min_rb || rb > (uint64_t)NS_DISPLAY_MAX_PIXMAP_ROWBYTES)
		return false;
	const uint64_t span = rb * (uint64_t)height;
	if (aperture_bytes != 0 && span > (uint64_t)aperture_bytes)
		return false;
	return true;
}

inline int NSDisplayMaxValidBitsForMode(int width, int height,
                                        uint32_t aperture_bytes = NS_DISPLAY_BAR0_APERTURE_BYTES)
{
	const int depths[] = { 32, 16, 8, 4, 2, 1 };
	for (unsigned i = 0; i < sizeof(depths) / sizeof(depths[0]); ++i) {
		if (NSDisplayModePairValid(width, height, depths[i], 0, aperture_bytes))
			return depths[i];
	}
	return 0;
}

struct NSDisplayModeEntry {
	int width;
	int height;
	int apple_id;
};

enum NSDisplayCatalogFilter {
	NS_DISPLAY_FILTER_ALL = 0,
	NS_DISPLAY_FILTER_AUTHENTIC_ONLY = 1,
};

/*
 *  Build the advertised resolution list.
 *
 *  configured_w/h  the prefs "screen win/W/H" geometry. Always advertised and
 *                  always placed FIRST (it is the boot mode; the driver picks
 *                  cur_mode by matching it, and Mac OS treats the leading
 *                  entry as the preferred one).
 *  host_max_w/h    largest usable host desktop; entries larger than this are
 *                  dropped so the guest cannot select a desktop that does not
 *                  fit the physical screen. Pass 0 for "unbounded".
 *  out/max_modes   destination buffer and its capacity.
 *  filter          catalogue filter (NS_DISPLAY_FILTER_ALL or NS_DISPLAY_FILTER_AUTHENTIC_ONLY).
 *
 *  Returns the number of entries written (>= 1 whenever max_modes >= 1).
 *  Entries after the first are ordered ascending by pixel count.
 */
extern int NSDisplayBuildModeList(int configured_w, int configured_h,
                                  int host_max_w, int host_max_h,
                                  NSDisplayModeEntry *out, int max_modes,
                                  int filter = NS_DISPLAY_FILTER_ALL);

/*
 *  Index of the advertised mode that best matches a host window size.
 *
 *  Used by the drag-resize path: the window is a continuum, the guest is not.
 *  Picks the largest mode that fits within w/h; if none fits (the window is
 *  smaller than every advertised mode) picks the smallest mode, so a tiny
 *  window degrades to letterboxed scaling rather than to no mode at all.
 *
 *  Returns -1 only when count <= 0.
 */
extern int NSDisplayNearestMode(const NSDisplayModeEntry *modes, int count,
                                int w, int h);

/*
 *  True when a windowed host frame should lock its aspect ratio to the guest
 *  resolution (resolution locked, Follow Window Size off, or manual size pick).
 *  Disabled in fullscreen, Seamless cutout mode, and free Follow Window Size.
 */
extern bool NSDisplayShouldLockAspect(bool is_fullscreen,
                                      bool seamless_enabled,
                                      bool resolution_locked,
                                      bool dynamic_resize_enabled,
                                      bool keeps_host_window);

/*
 *  Fullscreen <-> windowed guest mode sync state. Tracks pre-fullscreen
 *  windowed dimensions across rapid toggles without overwriting them while a
 *  deferred Display Manager restore is still pending.
 */
struct NSDisplayFullscreenSync {
	int pre_fs_guest_w;
	int pre_fs_guest_h;
	int last_fs_guest_w;
	int last_fs_guest_h;
	bool switched_mode;
	bool restore_pending;
};

extern void NSDisplayFullscreenSyncReset(NSDisplayFullscreenSync *state);
extern bool NSDisplayFullscreenOnEnter(NSDisplayFullscreenSync *state,
                                       bool console_managed,
                                       bool seamless_enabled,
                                       bool dynamic_resize_enabled,
                                       bool resolution_locked,
                                       int guest_w, int guest_h,
                                       int fs_w, int fs_h,
                                       int *out_w, int *out_h);
extern bool NSDisplayFullscreenOnExit(NSDisplayFullscreenSync *state,
                                      bool console_managed,
                                      int *out_w, int *out_h);
extern void NSDisplayFullscreenNoteGuestMode(NSDisplayFullscreenSync *state,
                                             bool is_fullscreen,
                                             int guest_w, int guest_h);

#endif /* DISPLAY_MODES_H */
