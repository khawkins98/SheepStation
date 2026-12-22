#pragma once

#include "my_sdl.h"
#include "../include/vnc_pixel_order.h"

// Sentinel placed in SDL event's `which` field to mark VNC-injected input.
// video_sdl3.cpp uses this to pass VNC events through the host-input lockout filter.
// Value 'VNC\0' (0x564E4300) is far outside the range of real SDL device instance IDs.
#ifndef VNC_SYNTHETIC_INPUT_ID
#define VNC_SYNTHETIC_INPUT_ID ((SDL_MouseID)0x564E4300u)
#endif

#ifdef HAVE_LIBVNCSERVER

void VNCServerInitFromPrefs();
void VNCServerShutdown();
// I1 (2026-07-23): tell the VNC server which window its synthetic pointer events belong
// to, so SDL_ConvertEventToRenderCoordinates() (video_sdl3.cpp handle_events()) can map
// VNC's 800x600 window-space coordinates into the guest's letterboxed logical render
// coords instead of silently no-op'ing on a windowID-less event. Call once after the SDL
// window is created (VideoInit).
void VNCServerSetWindow(SDL_Window *window);
void VNCServerUpdate(SDL_Surface *surface, const SDL_Rect &updated_rect,
	VNCSourceByteOrder source_byte_order = VNC_SOURCE_SURFACE_MASKS,
	uint64_t refresh_generation = 0);
void VNCServerProcessEvents();

// #636: push the guest's cursor to VNC clients as CURSOR DATA rather than framebuffer
// pixels.
//
// Why this exists: with `hardcursor` (#431) the video driver advertises a cursor plane, so
// QuickDraw stops compositing the pointer into the framebuffer and hands us a position
// instead -- we then draw it as the HOST cursor. A VNC viewer sees only the framebuffer, so
// the pointer becomes invisible. Measured: parking the pointer over empty desktop changed
// 97 framebuffer pixels with hardcursor OFF and 0 with it ON.
//
// That matters beyond diagnostics, because SiliconSheep displays VMs over noVNC.
//
// Clients that negotiate the cursor pseudo-encoding render these themselves; libvncserver
// composites into the framebuffer for those that do not, so plain viewers still see a
// pointer. Both calls are no-ops when the VNC server is not running, so the default
// soft-cursor path is entirely unaffected.
//
// `image` and `mask` are 1-bit-per-pixel bitmaps, MSB first, (w + 7) / 8 bytes per row --
// the Mac cursor format exactly as `MacCursor` already holds it. A set bit in `mask` means
// "this pixel belongs to the cursor"; a set bit in `image` selects black over white.
void VNCServerSetCursorImage(const uint8 *image, const uint8 *mask,
	int w, int h, int hot_x, int hot_y);
// Position is in guest framebuffer coordinates. `visible` false hides the cursor without
// discarding its image -- which is what cscDrawHardwareCursor asks for mid-shape-change.
void VNCServerSetCursorPosition(int x, int y, bool visible);

// Default-off ordered keyboard-phase observer (SDL3 hardware ADB only).
// Called at the real consumer, not at host submission or a separate RPC ACK.
bool VNCInputPhaseMarker(const SDL_Event &event);
void VNCInputPhaseKey(const SDL_Event &event, bool translated);
void VNCInputPhaseForeign();

#else

// --without-vnc builds omit vnc_server.cpp and libvncserver completely (#3740, #3813).
// Keep inline no-op stubs so SDL2/SDL3 callers compile without sprinkling #ifdefs.
static inline void VNCServerInitFromPrefs() {}
static inline void VNCServerShutdown() {}
static inline void VNCServerSetWindow(SDL_Window *) {}
static inline void VNCServerUpdate(SDL_Surface *, const SDL_Rect &,
	VNCSourceByteOrder = VNC_SOURCE_SURFACE_MASKS, uint64_t = 0) {}
static inline void VNCServerProcessEvents() {}
static inline void VNCServerSetCursorImage(const uint8 *, const uint8 *,
	int, int, int, int) {}
static inline void VNCServerSetCursorPosition(int, int, bool) {}
static inline bool VNCInputPhaseMarker(const SDL_Event &) { return false; }
static inline void VNCInputPhaseKey(const SDL_Event &, bool) {}
static inline void VNCInputPhaseForeign() {}

#endif
