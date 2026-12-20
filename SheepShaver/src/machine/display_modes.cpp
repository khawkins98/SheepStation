/*
 *  display_modes.cpp - Advertised guest display resolutions (issue #632).
 *
 *  See display_modes.h for the contract. This file is deliberately free of
 *  emulator headers so the policy can be unit-tested standalone.
 */

#include "display_modes.h"

namespace {

/* Sizes with a distinct Apple mode ID. The IDs are the viAppleID values from
 * video.h (APPLE_640x480 = 0x81 ... APPLE_CUSTOM = 0x92) and are duplicated as
 * literals here so this module stays independent of the emulator headers; the
 * unit test pins them against video.h's enum. */
const NSDisplayModeEntry kCatalog[] = {
	{  640,  480, 0x81 },
	{  800,  600, 0x83 },
	{ 1024,  768, 0x85 },
	{ 1152,  768, 0x86 },
	{ 1280,  720, 0x8a },
	{ 1280,  800, 0x8b },
	{ 1152,  900, 0x87 },
	{ 1440,  900, 0x8c },
	{ 1280, 1024, 0x88 },
	{ 1680, 1050, 0x8d },
	{ 1600, 1200, 0x89 },
	{ 1920, 1080, 0x8e },
	{ 1920, 1200, 0x8f },
	{ 2560, 1440, 0x90 },
	{ 2560, 1600, 0x91 },
};
const int kCatalogCount = (int)(sizeof(kCatalog) / sizeof(kCatalog[0]));

const int kAppleCustom = 0x92;

int catalog_id_for(int w, int h)
{
	for (int i = 0; i < kCatalogCount; i++)
		if (kCatalog[i].width == w && kCatalog[i].height == h)
			return kCatalog[i].apple_id;
	return 0;
}

bool fits_host(int w, int h, int host_max_w, int host_max_h)
{
	if (host_max_w > 0 && w > host_max_w) return false;
	if (host_max_h > 0 && h > host_max_h) return false;
	return true;
}

bool is_authentic_catalog_mode(int w, int h)
{
	return (w == 640 && h == 480) ||
	       (w == 800 && h == 600) ||
	       (w == 1024 && h == 768) ||
	       (w == 1152 && h == 768) ||
	       (w == 1152 && h == 900) ||
	       (w == 1280 && h == 1024) ||
	       (w == 1600 && h == 1200);
}

} // namespace

int NSDisplayBuildModeList(int configured_w, int configured_h,
                           int host_max_w, int host_max_h,
                           NSDisplayModeEntry *out, int max_modes,
                           int filter)
{
	if (out == 0 || max_modes <= 0)
		return 0;
	if (max_modes > NS_DISPLAY_MAX_MODES)
		max_modes = NS_DISPLAY_MAX_MODES;

	/* A nonsense configured geometry -- or one where even 1-bit exceeds the
	 * 14-bit PixMap rowBytes limit, signed-16-bit Rect bounds, or 16 MiB BAR0 --
	 * must not produce an empty or unbootable list. Fall back to 640x480.
	 * Geometries like 3840x2160 or 4096x2160 that fit at lower depths (16-bit /
	 * 8-bit) remain valid here and have only their over-limit depths filtered
	 * per-(mode, depth) pair. */
	if (configured_w <= 0 || configured_h <= 0 ||
	    NSDisplayMaxValidBitsForMode(configured_w, configured_h) == 0) {
		configured_w = 640;
		configured_h = 480;
	}

	int count = 0;

	/* The configured geometry always leads, and is always advertised even if
	 * it exceeds the host display: the user asked for it explicitly, and
	 * refusing to boot the requested size would be a worse failure than a
	 * window larger than the screen. */
	int configured_id = catalog_id_for(configured_w, configured_h);
	out[count].width = configured_w;
	out[count].height = configured_h;
	out[count].apple_id = configured_id ? configured_id : kAppleCustom;
	count++;

	/* Then the rest of the catalogue that fits the host, ascending by area.
	 * kCatalog is already in ascending order, so a single pass suffices. */
	for (int i = 0; i < kCatalogCount && count < max_modes; i++) {
		if (kCatalog[i].width == configured_w && kCatalog[i].height == configured_h)
			continue;	/* already emitted as the leading entry */
		if (filter == NS_DISPLAY_FILTER_AUTHENTIC_ONLY && !is_authentic_catalog_mode(kCatalog[i].width, kCatalog[i].height))
			continue;
		if (!fits_host(kCatalog[i].width, kCatalog[i].height, host_max_w, host_max_h))
			continue;
		if (NSDisplayMaxValidBitsForMode(kCatalog[i].width, kCatalog[i].height) == 0)
			continue;
		out[count++] = kCatalog[i];
	}

	return count;
}

int NSDisplayNearestMode(const NSDisplayModeEntry *modes, int count,
                         int w, int h)
{
	if (modes == 0 || count <= 0)
		return -1;

	int best = -1;
	long best_area = -1;
	for (int i = 0; i < count; i++) {
		if (modes[i].width > w || modes[i].height > h)
			continue;
		long area = (long)modes[i].width * (long)modes[i].height;
		if (area > best_area) {
			best_area = area;
			best = i;
		}
	}
	if (best >= 0)
		return best;

	/* Nothing fits -- return the smallest advertised mode. */
	int smallest = 0;
	long smallest_area = (long)modes[0].width * (long)modes[0].height;
	for (int i = 1; i < count; i++) {
		long area = (long)modes[i].width * (long)modes[i].height;
		if (area < smallest_area) {
			smallest_area = area;
			smallest = i;
		}
	}
	return smallest;
}

/*
 * Clean-room windowed aspect-ratio locking and fullscreen/windowed mode sync.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/stand_window_macos.m & product/InstallCore.swift, GPL-2.0-or-later):
 *   - Lock Cocoa contentAspectRatio when windowed and not freely resizable;
 *   - Track separate windowed vs fullscreen guest display modes across toggles.
 * Adapted independently to SDL3 SDL_SetWindowAspectRatio / SDL_GetDisplayBounds,
 * SheepStation's Seamless cutout mode, console_managed() RPC resize flow, and
 * video.cpp's 300-tick Display Manager cooldown.
 */

bool NSDisplayShouldLockAspect(bool is_fullscreen,
                               bool seamless_enabled,
                               bool resolution_locked,
                               bool dynamic_resize_enabled,
                               bool keeps_host_window)
{
	return !is_fullscreen && !seamless_enabled &&
	       (resolution_locked || !dynamic_resize_enabled || keeps_host_window);
}

void NSDisplayFullscreenSyncReset(NSDisplayFullscreenSync *state)
{
	if (!state)
		return;
	state->pre_fs_guest_w = 0;
	state->pre_fs_guest_h = 0;
	state->last_fs_guest_w = 0;
	state->last_fs_guest_h = 0;
	state->switched_mode = false;
	state->restore_pending = false;
}

bool NSDisplayFullscreenOnEnter(NSDisplayFullscreenSync *state,
                                bool console_managed,
                                bool seamless_enabled,
                                bool dynamic_resize_enabled,
                                bool resolution_locked,
                                int guest_w, int guest_h,
                                int fs_w, int fs_h,
                                int *out_w, int *out_h)
{
	if (!state || !out_w || !out_h)
		return false;
	if (console_managed || seamless_enabled || !dynamic_resize_enabled || resolution_locked)
		return false;
	if (fs_w <= 0 || fs_h <= 0)
		return false;
	if (state->switched_mode)
		return false;

	if (!state->restore_pending) {
		if (guest_w <= 0 || guest_h <= 0)
			return false;
		state->pre_fs_guest_w = guest_w;
		state->pre_fs_guest_h = guest_h;
	} else if (state->pre_fs_guest_w <= 0 || state->pre_fs_guest_h <= 0) {
		return false;
	}

	state->switched_mode = true;
	state->restore_pending = false;
	state->last_fs_guest_w = fs_w;
	state->last_fs_guest_h = fs_h;
	*out_w = fs_w;
	*out_h = fs_h;
	return true;
}

bool NSDisplayFullscreenOnExit(NSDisplayFullscreenSync *state,
                               bool console_managed,
                               int *out_w, int *out_h)
{
	if (!state || !out_w || !out_h)
		return false;
	if (console_managed || !state->switched_mode)
		return false;
	state->switched_mode = false;
	if (state->pre_fs_guest_w <= 0 || state->pre_fs_guest_h <= 0)
		return false;
	state->restore_pending = true;
	*out_w = state->pre_fs_guest_w;
	*out_h = state->pre_fs_guest_h;
	return true;
}

void NSDisplayFullscreenNoteGuestMode(NSDisplayFullscreenSync *state,
                                      bool is_fullscreen,
                                      int guest_w, int guest_h)
{
	if (!state || guest_w <= 0 || guest_h <= 0)
		return;
	if (is_fullscreen) {
		if (state->switched_mode) {
			state->last_fs_guest_w = guest_w;
			state->last_fs_guest_h = guest_h;
		}
		return;
	}
	if (state->restore_pending) {
		if ((guest_w == state->pre_fs_guest_w && guest_h == state->pre_fs_guest_h) ||
		    (guest_w != state->last_fs_guest_w || guest_h != state->last_fs_guest_h)) {
			state->restore_pending = false;
		}
	}
}
