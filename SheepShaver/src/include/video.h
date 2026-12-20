/*
 *  video.h - Video/graphics emulation
 *
 *  SheepShaver (C) 1997-2008 Marc Hellwig and Christian Bauer
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef VIDEO_H
#define VIDEO_H

#include <stdint.h>

extern bool VideoActivated(void);
extern bool VideoSnapshot(int xsize, int ysize, uint8 *p);

extern int16 VideoDoDriverIO(uint32 spaceID, uint32 commandID, uint32 commandContents, uint32 commandCode, uint32 commandKind);
extern bool VideoSetDriverImports(uint32 import_table);
extern void VideoSetLegacyDriverMode(void);
extern bool VideoDriverOwnsVBL(void);
extern void VideoNativeDriverPrepareShutdown(void);
// Pause/reset/resume video, Display Manager, ATI NDRV, and SDL3 scanout state
// across same-PID NewWorld machine restart (ns_newworld_reset_machine only, NOT
// OP_RESET / EmulOpResetGuestServices which also runs on cold boot and OldWorld).
extern void VideoPauseForRestart(void);
extern void VideoResetForRestart(void);
extern void VideoResumeAfterRestart(void);

// System specific and internal functions/data
struct VideoInfo {
	int	viType;				// Screen/Window
	uint32 viRowBytes;		// width of each row in memory
	uint16 viXsize,viYsize;	// Window
	uint32 viAppleMode;		// Screen Color Depth
	uint32 viAppleID;		// Screen DisplayID
};

// Capacity of the VModes[] array defined in video.cpp. The driver emits one
// entry per (resolution, depth) pair plus a trailing end marker, so the
// advertised resolution count must satisfy
//   NS_DISPLAY_MAX_MODES * NS_DISPLAY_MAX_DEPTHS + 1 <= NS_VMODES_CAPACITY.
#define NS_VMODES_CAPACITY 256

extern struct VideoInfo VModes[];	// List of available video modes

// #632/#634: host-driven display-mode change. The native SDL window and the
// SiliconSheep Console publish settled viewport sizes; VideoServiceDynamicMode()
// consumes the request at guest task time (OP_IDLE_TIME) and drives the guest's
// own Display Manager. The dynamic_resize preference defaults OFF
// (prefs_items.cpp: PrefsAddBool("dynamic_resize", false)) -- an ABSENT pref means the
// emulator will NOT follow the window. A new Mac's on-by-default comes from
// SiliconSheep's create_profile() writing the key explicitly, NOT from the built-in
// default. Do not infer this setting from video_mode_list: normalize_newworld_prefs
// never seeds dynamic_resize, so anything inferred describes a policy the emulator is
// not using. A UI doing exactly that shipped in #828 and was fixed in #855.
// NS_DYNAMIC_RESIZE=0/1 is an explicit diagnostic override.
extern bool VideoDynamicModeEnabled(void);
extern void VideoRequestDynamicMode(int width, int height);
// Preserve the actual EmulOp caller world in nested Toolbox calls. This is
// not permission to route generated mode IDs into an ATI-owned display.
extern void VideoServiceDynamicMode(uint32 caller_a5);
// Diagnostic-only ATI mode-contract seam. The RPC arm is kept separate from
// ordinary resize requests so SDL cannot overwrite it with a settled surface
// size; service remains at guest task time and consumes the arm at most once.
extern int VideoArmDiagnosticDMTransaction(void);
extern void VideoNotifyNativeAtiLive(void);
// Alternate delivery context, selected by NS_DM_SEAM=checkload (#632): runs the
// switch from OP_CHECKLOAD (application task time) instead of from inside the
// idle handler, which sits inside WaitNextEvent.
extern void VideoServiceDynamicModeFromCheckLoad(uint32 caller_a5);

// Read-only provenance for NS_M18_ATI_MODE_CENSUS. The snapshot is active only
// while the host's diagnostic resize call is synchronously inside Display
// Manager; an ATI NDRV entry outside that interval is therefore guest-originated.
// No guest memory or mode policy is exposed through this interface.
struct VideoDMProbeSnapshot {
	uint64 sequence;
	uint32 active;
	uint32 device;
	uint32 requested_id;
	uint32 requested_depth;
	uint32 display_state;
	uint32 stub;
	uint32 seam;		// 0 = OP_IDLE_TIME, 1 = OP_CHECKLOAD
};
extern bool VideoGetDMProbeSnapshot(struct VideoDMProbeSnapshot *out);
extern bool VideoNativeDMNestedInterrupts(void);
// CPU-owned exact-End permission, bound to validated kind and current owner.
// Does not license Set, Begin, DisposePtr or unrelated nested callbacks.
extern bool ns_dm_end_call_active;
// Explicit diagnostic collection only; absent controls incur no hook accounting.
extern bool ns_dm_end_irq_active;
extern void VideoNativeDMEndIRQPoll(int depth, uint32 pc, uint32 msr, bool published,
                                   int dec, int ext, bool deferred_depth);
// Separate NK EXT-route observations; selected DEC publication is not EXT proof.
extern void VideoNativeDMEndIRQExtPoll(int depth, uint32 msr, bool pending,
                                      bool route_measured, bool route_resolved,
                                      bool deferred_depth, bool deferred_ee, bool admitted);
extern void VideoNativeDMEndIRQDelivered(int source, int depth, uint32 restart,
                                        uint32 entry, uint32 srr1);
// Host-only confirmation ticket/status. Guest calls run later at the task-time seam.
extern void VideoDisplayResizeCommand(int action, uint32 sequence, int width, int height,
                                     char *reply, size_t capacity);
// True while the current display resize is a manual pick ("Choose another size"), whose guest
// mode must fit inside the existing host window rather than resize it (#29 golden).
extern bool VideoDisplayResizeKeepsHostWindow(void);

// Synchronous provenance for the default-off ATI GetNextResolution iterator.
// The PPC observer samples this only while _Status is executing, so a retained
// row must join the exact host request rather than merely occurring nearby.
struct VideoATIResolutionProbeSnapshot {
	uint64 sequence;
	uint32 active;
	uint32 device;
	uint32 refnum;
	uint32 parameter_block;
	uint32 previous_id;
	uint32 ndrv_entries;
	uint32 exact_identity_entries;
};
extern bool VideoGetATIResolutionProbeSnapshot(
	struct VideoATIResolutionProbeSnapshot *out);
extern void VideoJoinATIResolutionNDRVEntry(uint64 sequence, uint32 refnum,
	bool exact_identity);
extern void VideoSetATIResolutionNDRVIdentity(int16 refnum, uint32 tvector);

struct VideoATIResolutionClientSummary {
	uint32 attempted;
	uint32 complete;
	uint32 modes;
	uint32 calls;
	uint32 joined_calls;
};
extern bool VideoGetATIResolutionClientSummary(
	struct VideoATIResolutionClientSummary *out);

enum {	// viAppleMode
	APPLE_1_BIT = 0x80,
	APPLE_2_BIT,
	APPLE_4_BIT,
	APPLE_8_BIT,
	APPLE_16_BIT,
	APPLE_32_BIT
};

// 1, 2, 4 and 8 bit depths use a color palette
inline bool IsDirectMode(int mode)
{
	return mode == APPLE_16_BIT || mode == APPLE_32_BIT;
}

// Return the depth code that corresponds to the specified bits-per-pixel value
inline int DepthModeForPixelDepth(int depth)
{
	switch (depth) {
	case 1: return APPLE_1_BIT;
	case 2: return APPLE_2_BIT;
	case 4: return APPLE_4_BIT;
	case 8: return APPLE_8_BIT;
	case 15: case 16: return APPLE_16_BIT;
	case 24: case 32: return APPLE_32_BIT;
	default: return APPLE_1_BIT;
	}
}

// Return a bytes-per-row value (assuming enough bytes to fit the bits but no further padding) for the specified depth and pixel width
inline uint32 TrivialBytesPerRow(uint32 width, int mode)
{
	switch (mode) {
	case APPLE_1_BIT: return (width + 7) / 8;
	case APPLE_2_BIT: return (width + 3) / 4;
	case APPLE_4_BIT: return (width + 1) / 2;
	case APPLE_8_BIT: return width;
	case APPLE_16_BIT: return width * 2;
	case APPLE_32_BIT: return width * 4;
	default: return width;
	}
}

enum {	// viAppleID
	APPLE_640x480 = 0x81,
	APPLE_W_640x480,
	APPLE_800x600,
	APPLE_W_800x600,
	APPLE_1024x768,
	APPLE_1152x768,
	APPLE_1152x900,
	APPLE_1280x1024,
	APPLE_1600x1200,
	APPLE_1280x720,
	APPLE_1280x800,
	APPLE_1440x900,
	APPLE_1680x1050,
	APPLE_1920x1080,
	APPLE_1920x1200,
	APPLE_2560x1440,
	APPLE_2560x1600,
	APPLE_CUSTOM,
	APPLE_ID_MIN = APPLE_640x480,
	APPLE_ID_MAX = APPLE_CUSTOM
};

enum {	// Display type
	DIS_INVALID,
	DIS_SCREEN,
	DIS_WINDOW,
	DIS_CHROMAKEY
};

extern bool video_activated;		// Flag: video display activated, mouse and keyboard data valid
extern uint32 screen_base;			// Frame buffer base address
extern int cur_mode;					// Number of current video mode (index in VModes array)
extern int display_type;			// Current display type (see above)
extern rgb_color mac_pal[256];
extern rgb_color mac_gamma[256];
extern uint8 remap_mac_be[256];
extern uint8 MacCursor[68];

enum {
	NS_HW_CURSOR_MAX_DIM = 32
};

// L4 hardware cursor state (inspired by ibraud/SheepRazor SheepRazor/src/include/video.h,
// Isaac Braud, 74d93b1250 / HEAD, Tier 3 GPL-2.0-or-later): holds decoded 16x16 or 32x32
// ARGB32 cursor pixels and an optional invert bitmask for XOR pixels (mask=0, color!=white)
// while keeping MacCursor[68] intact for 16x16 1-bit compatibility and legacy backends.
struct VideoCursorImage {
	uint32 width;
	uint32 height;
	uint32 hot_x;
	uint32 hot_y;
	bool valid;
	bool has_invert;
	uint32 pixels[NS_HW_CURSOR_MAX_DIM * NS_HW_CURSOR_MAX_DIM];	// 0xAARRGGBB; alpha 0 or 255
	uint8 invert_mask[NS_HW_CURSOR_MAX_DIM * 4];			// 1-bit MSB-first per pixel, 4 bytes/row
};
extern VideoCursorImage MacCursorImage;
extern void VideoSnapshotCursorState(VideoCursorImage *out_image, uint8 *out_mac_cursor68);
extern void VideoCommitCursorState(const VideoCursorImage &image, const uint8 *mac_cursor68);

struct VidLocals{
	uint16	saveMode;
	uint32	saveData;
	uint16	savePage;
	uint32	saveBaseAddr;
	uint32	gammaTable;			// Mac address of gamma tble
	uint32	maxGammaTableSize;	// Biggest gamma table allocated
	uint32	saveVidParms;
	bool	luminanceMapping;	// Luminance mapping on/off
	bool	cursorHardware;		// True if using hardware cursor
	int32	cursorX;			// Hardware cursor state
	int32	cursorY;
	uint32	cursorVisible;
	uint32	cursorSet;
	bool	cursorHotFlag;
	uint8	cursorHotX;
	uint8	cursorHotY;
	uint32	vslServiceID;		// VSL interrupt service ID
	bool	interruptsEnabled;	// VBL interrupts on/off
	uint32	regEntryID;			// Mac address of the service owner
};

extern VidLocals *private_data;	// Pointer to driver local variables (there is only one display, so this is ok)

extern bool VideoInit(void);
extern void VideoExit(void);
extern void VideoVBL(void);
extern void VideoInstallAccel(void);
extern void VideoQuitFullScreen(void);

// SDL3 main-thread event loop helpers: when active, thread 0 stays in
// SDLVideoRunMainLoopUntil() pumping Cocoa/SDL events and SDL_RunOnMainThread
// callbacks while emul_func() executes on a dedicated PPC CPU worker thread.
extern bool SDLVideoMainLoopActive(void);
extern void SDLVideoSetMainLoopActive(bool active);
extern void SDLVideoRunMainLoopUntil(bool (*is_done)(void *), void *ctx);
extern void SDLVideoWakeMainLoop(void);
extern void SDLVideoAbortMainLoopFromOffThread(void);

extern void video_set_palette(void);
extern void video_set_gamma(int n_colors);
extern void video_set_cursor(void);
extern bool video_can_change_cursor(void);
// #636: the guest moved the hardware cursor. Mirrors the video_set_cursor() seam so this
// file stays free of backend headers; the SDL backend forwards it to any VNC clients,
// which otherwise see no pointer at all once `hardcursor` takes it out of the framebuffer.
// Coordinates are guest framebuffer pixels.
extern void video_set_cursor_position(int x, int y, bool visible);
extern int16 video_mode_change(VidLocals *csSave, uint32 ParamPtr);
extern bool VideoSwitchToCurrentModeForSnapshot(void);
// Monotonic generation counter incremented whenever display mode, depth,
// stride (rowBytes), or framebuffer base changes (including cold open, snapshot
// mode switch, ATI live PixMap transition, and same-PID Restart). Consumers
// (2D QuickDraw acceleration and Hosted OpenGL) compare cached generations to
// invalidate stale geometry/drawables across switches.
extern uint64_t VideoDisplayModeGeneration(void);
extern uint64_t VideoBumpDisplayModeGeneration(void);
extern void VideoRecordConfirmedModeSwitch(uint32 mode_id, uint32 depth_mode,
                                           uint32 bits, uint32 pixel_size,
                                           uint32 row_bytes, int width, int height,
                                           uint32 base_addr);
extern void VideoRecordModeReopenFailure(int error, bool recovered,
                                         uint32 active_mode_id, uint32 active_depth_mode,
                                         uint32 active_bits, uint32 active_pixel_size,
                                         uint32 active_row_bytes, int active_width,
                                         int active_height, uint32 active_base_addr);
extern void VideoRestoreAtiScanout(void);
extern bool VideoSaveNdrvSnapshotState(uint8 *buf, size_t cap, size_t *out_len);
extern bool VideoLoadNdrvSnapshotState(const uint8 *buf, size_t len);
extern void VideoReconcileNdrvSnapshotAfterRamRestore(void);
extern void video_set_dirty_area(int x, int y, int w, int h);

extern int16 VSLDoInterruptService(uint32 arg1);
extern void NQDMisc(uint32 arg1, uintptr arg2);

// Native QuickDraw acceleration callbacks
extern bool NQD_sync_hook(uint32);
extern bool NQD_bitblt_hook(uint32);
extern bool NQD_fillrect_hook(uint32);
extern bool NQD_unknown_hook(uint32);
extern void NQD_bitblt(uint32);
extern void NQD_invrect(uint32);
extern void NQD_fillrect(uint32);

extern bool keyfile_valid;

#endif
