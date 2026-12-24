/*
 *  video_sdl3.cpp - Video/graphics emulation, SDL 3.x specific stuff
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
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

/*
 *  NOTES:
 *    The Ctrl key works like a qualifier for special actions:
 *      Ctrl-Tab = suspend DGA mode (TODO)
 *      Ctrl-Esc = emergency quit
 *      Ctrl-F1 = mount floppy
 *      Ctrl-F5 = grab mouse (in windowed mode)
 *
 *  FIXMEs and TODOs:
 *  - Windows requires an extra mouse event to update the actual cursor image?
 *  - Ctr-Tab for suspend/resume but how? SDL does not support that for non-Linux
 *  - Ctrl-Fn doesn't generate SDL_KEYDOWN events (SDL bug?)
 *  - Mouse acceleration, there is no API in SDL yet for that
 *  - Gamma tables support is likely to be broken here
 *  - Events processing is bound to the general emulation thread as SDL requires
 *    to PumpEvents() within the same thread as the one that called SetVideoMode().
 *    Besides, there can't seem to be a way to call SetVideoMode() from a child thread.
 *  - Backport hw cursor acceleration to Basilisk II?
 *  - Factor out code
 */

#include "sysdeps.h"

#include "my_sdl.h"
#if SDL_VERSION_ATLEAST(3, 0, 0)

#include <errno.h>
#include <algorithm>
#include <vector>
#include <string>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <utility>
#include <math.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach/mach.h>
#endif

#ifdef SDL_PLATFORM_MACOS
#include "utils_macosx.h"
#ifdef SHEEPSHAVER
#include <dispatch/dispatch.h>
#include "seamless_regions.h"
#endif
#endif

#ifdef WIN32
#include <malloc.h> /* alloca() */
#endif

#include <cpu_emulation.h>
#include "main.h"
#if defined(SHEEPSHAVER) && defined(__aarch64__) && defined(USE_AARCH64_JIT)
#include "cpu/jit/aarch64/ppc-jit.h"
#endif
#ifdef SHEEPSHAVER
#include "dev_pmu.h"
#include "rpc.h"
#include "rpc_server.h"
#include "console_frame.h"
#include "vm_sleep.h"
#include "guest_settings_bridge.h"
#endif
#include "drop_uri.h"
#include "sdl3_managed_controls.h"
#include "adb.h"
#if defined(SHEEPSHAVER) && !defined(WIN32)
#include "native_pointer_trace.h"
extern void NsNativePointerTraceDrain(void);
#endif
#include "motion_accumulator.h"
#include "edge_release.h"
#include "adb_keycodes.h"	// #570: Apple Extended Keyboard II left/right modifier codes
#include "macos_util.h"
#include "prefs.h"
#include "user_strings.h"
#include "video.h"
#include "native_window_fit_echo.h"
#include "video_defs.h"
#ifdef SHEEPSHAVER
#include "display_modes.h"	// #632: advertised resolution policy
// The catalogue in display_modes.cpp carries the Apple mode IDs as literals so
// it can be unit-tested without the emulator headers. Pin them here, where
// video.h's enum IS visible, so the two can never drift apart silently.
static_assert(APPLE_640x480 == 0x81 && APPLE_800x600 == 0x83 &&
              APPLE_1024x768 == 0x85 && APPLE_1152x768 == 0x86 &&
              APPLE_1152x900 == 0x87 && APPLE_1280x1024 == 0x88 &&
              APPLE_1600x1200 == 0x89 && APPLE_1280x720 == 0x8a &&
              APPLE_1280x800 == 0x8b && APPLE_1440x900 == 0x8c &&
              APPLE_1680x1050 == 0x8d && APPLE_1920x1080 == 0x8e &&
              APPLE_1920x1200 == 0x8f && APPLE_2560x1440 == 0x90 &&
              APPLE_2560x1600 == 0x91 && APPLE_CUSTOM == 0x92,
              "display_modes.cpp catalogue IDs must match video.h viAppleID enum");
static_assert(NS_DISPLAY_MAX_MODES * NS_DISPLAY_MAX_DEPTHS + 1 <= NS_VMODES_CAPACITY,
              "advertised modes x depths must fit VModes[] with room for the end marker");
static_assert(NS_DISPLAY_MAX_PIXMAP_ROWBYTES == 0x3fffu &&
              NS_DISPLAY_BAR0_APERTURE_BYTES == 0x01000000u &&
              NS_DISPLAY_MAX_DIMENSION == 0x7fff,
              "add_mode standalone BAR0/rowBytes literals must match display_modes.h");
#endif
#include "video_blit.h"
#include "input_lockout.h"	// #3335: shared SDL3 host-input lockout predicate & state
#include "vm_alloc.h"
#include "cdrom.h"
#ifdef SHEEPSHAVER
#include "machine_profile.h"   // ns_m11_fb, fb_aperture_base (M11 framebuffer aperture)
#endif
// SDL-independent and target-neutral: the pointer-space and axis mapping
// helpers below are used outside the SHEEPSHAVER block too.
#include "../include/ati_scanout.h"
#include "../include/sdl3_gamma_lut.h"

#define DEBUG 0
#include "debug.h"

#define CODE_INVALID -1
#define CODE_HOTKEY  -2

// Supported video modes
using std::vector;
static vector<VIDEO_MODE> VideoModes;

// Display types
#ifdef SHEEPSHAVER
enum {
	DISPLAY_WINDOW = DIS_WINDOW,					// windowed display
	DISPLAY_SCREEN = DIS_SCREEN,					// fullscreen display
	DISPLAY_CHROMAKEY = DIS_CHROMAKEY
};
extern int display_type;							// See enum above
#else
enum {
	DISPLAY_WINDOW,									// windowed display
	DISPLAY_SCREEN,									// fullscreen display
	DISPLAY_CHROMAKEY
};
static int display_type = DISPLAY_WINDOW;			// See enum above
#endif

// Constants
#if defined(SDL_PLATFORM_MACOS) || defined(WIN32)
const char KEYCODE_FILE_NAME[] = "keycodes";
const char KEYCODE_FILE_NAME2[] = "BasiliskII_keycodes";
#else
const char KEYCODE_FILE_NAME[] = DATADIR "/keycodes";
const char KEYCODE_FILE_NAME2[] = DATADIR "/BasiliskII_keycodes";
#endif


// Global variables
uint32 frame_skip;									// Prefs items (non-static for C2.0 RPC)
static int16 mouse_wheel_mode;
static int16 mouse_wheel_lines;
static bool mouse_wheel_reverse;

static uint8 *the_buffer = NULL;					// Mac frame buffer (where MacOS draws into)
static uint8 *the_buffer_copy = NULL;				// Copy of Mac frame buffer (for refreshed modes)
static uint32 the_buffer_size;						// Size of allocated the_buffer

static bool redraw_thread_active = false;			// Flag: Redraw thread installed
#ifndef USE_CPU_EMUL_SERVICES
static volatile bool redraw_thread_cancel;			// Flag: Cancel Redraw thread
static SDL_Thread *redraw_thread = NULL;			// Redraw thread
static std::atomic<bool> thread_stop_req{false};
static std::atomic<bool> thread_stop_ack{false};		// Acknowledge for thread_stop_req
#endif

#ifdef ENABLE_VOSF
static bool use_vosf = false;						// Flag: VOSF enabled
#else
static const bool use_vosf = false;					// VOSF not possible
#endif

static std::atomic<bool> ctrl_down{false};			// Read by the SDL event filter
static std::atomic<bool> opt_down{false};
static std::atomic<bool> cmd_down{false};
static bool quit_full_screen = false;				// Flag: DGA close requested from redraw thread
static bool emerg_quit = false;						// Flag: Ctrl-Esc pressed, emergency quit requested from MacOS thread
static bool emul_suspended = false;					// Flag: Emulator suspended

static bool classic_mode = false;					// Flag: Classic Mac video mode

static bool use_keycodes = false;					// Flag: Use keycodes rather than keysyms
static int keycode_table[256];						// X keycode -> Mac keycode translation table

// SDL variables
SDL_Window * sdl_window = NULL;				        // Wraps an OS-native window
static SDL_Surface * host_surface = NULL;			// Surface in host-OS display format
static SDL_Surface * guest_surface = NULL;			// Surface in guest-OS display format
static SDL_Renderer * sdl_renderer = NULL;			// Handle to SDL2 renderer
static SDL_ThreadID sdl_renderer_thread_id = 0;		// Thread ID where the SDL_renderer was created, and SDL_renderer ops should run (for compatibility w/ d3d9)
static SDL_Texture * sdl_texture = NULL;			// Handle to a GPU texture, with which to draw guest_surface to
static SDL_Texture * sdl_cursor_texture = NULL;		// Non-destructive ATI cursor-plane overlay
static SDL_Rect sdl_update_video_rect = {0,0,0,0};  // Union of all rects to update, when updating sdl_texture
static SDL_Mutex * sdl_update_video_mutex = NULL;   // Mutex to protect sdl_update_video_rect

// Stage 1A L5: opt-in double-buffered CVPixelBufferRef / IOSurface Metal texture path
// and A/B frame-upload metrics (gated by NS_SDL3_IOSURFACE_FRAME / NS_L5_FRAME_METRICS).
// Adapted from ibraud/SheepRazor (Isaac Braud, GPL-2.0-or-later) CVPixelBufferRef Metal frame upload.
#ifdef SHEEPSHAVER
static SDL_Texture *s_last_backlight_texture = NULL;
static SDL_Texture *s_last_backlight_cursor_texture = NULL;
#endif
struct L5FrameSlot {
	void *pixel_buffer = NULL;
	SDL_Texture *texture = NULL;
	SDL_Rect pending_rect = {0, 0, 0, 0};
	int width = 0;
	int height = 0;
};
static L5FrameSlot s_l5_slots[2];
static int s_l5_active_slot = 0;
static bool s_l5_iosurface_active = false;
static std::once_flag s_l5_env_once;
static std::atomic<bool> s_l5_iosurface_requested{false};
static std::atomic<bool> s_l5_metrics_enabled{false};
static std::atomic<bool> s_l5_metrics_emitted{false};
static std::atomic<bool> s_l5_mode_printed{false};
static std::atomic<bool> s_l5_metrics_mode_iosurface{false};
static std::atomic<uint64_t> s_l5_frames{0};
static std::atomic<uint64_t> s_l5_dirty_pixels{0};
static std::atomic<uint64_t> s_l5_lock_ns_total{0};
static std::atomic<bool> s_l5_fault_baseline_taken{false};
static std::atomic<uint64_t> s_l5_fault_start_page{0};
static std::atomic<uint64_t> s_l5_fault_start_cow{0};

static bool l5_sample_task_faults(uint64_t &page_faults, uint64_t &cow_faults)
{
#ifdef __APPLE__
	task_events_info_data_t info = {};
	mach_msg_type_number_t count = TASK_EVENTS_INFO_COUNT;
	if (task_info(mach_task_self(), TASK_EVENTS_INFO,
	              reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
		page_faults = static_cast<uint64_t>(static_cast<uint32_t>(info.faults));
		cow_faults = static_cast<uint64_t>(static_cast<uint32_t>(info.cow_faults));
		return true;
	}
#endif
	page_faults = 0;
	cow_faults = 0;
	return false;
}

static void l5_emit_frame_metrics_once(void)
{
	if (!s_l5_metrics_enabled.load(std::memory_order_acquire)) {
		return;
	}
	if (s_l5_metrics_emitted.exchange(true, std::memory_order_acq_rel)) {
		return;
	}
	uint64_t cow_delta = 0;
	uint64_t page_delta = 0;
	if (s_l5_fault_baseline_taken.load(std::memory_order_acquire)) {
		uint64_t end_page = 0;
		uint64_t end_cow = 0;
		if (l5_sample_task_faults(end_page, end_cow)) {
			const uint64_t start_page = s_l5_fault_start_page.load(std::memory_order_acquire);
			const uint64_t start_cow = s_l5_fault_start_cow.load(std::memory_order_acquire);
			page_delta = (end_page >= start_page) ? (end_page - start_page) : 0;
			cow_delta = (end_cow >= start_cow) ? (end_cow - start_cow) : 0;
		}
	}
	const char *mode = s_l5_metrics_mode_iosurface.load(std::memory_order_acquire)
	    ? "iosurface" : "sdl_lock";
	const uint64_t frames = s_l5_frames.load(std::memory_order_acquire);
	const uint64_t dirty_pixels = s_l5_dirty_pixels.load(std::memory_order_acquire);
	const uint64_t lock_us_total = s_l5_lock_ns_total.load(std::memory_order_acquire) / 1000ULL;
	fprintf(stderr,
	        "[L5-FRAME-METRICS] mode=%s frames=%llu dirty_pixels=%llu lock_us_total=%llu cow_faults=%llu page_faults=%llu\n",
	        mode,
	        static_cast<unsigned long long>(frames),
	        static_cast<unsigned long long>(dirty_pixels),
	        static_cast<unsigned long long>(lock_us_total),
	        static_cast<unsigned long long>(cow_delta),
	        static_cast<unsigned long long>(page_delta));
	fflush(stderr);
}

static void l5_init_from_env(void)
{
	std::call_once(s_l5_env_once, []() {
		const char *iosurf_env = getenv("NS_SDL3_IOSURFACE_FRAME");
		const bool req = (iosurf_env != NULL && strcmp(iosurf_env, "1") == 0);
		s_l5_iosurface_requested.store(req, std::memory_order_release);

		const char *metrics_env = getenv("NS_L5_FRAME_METRICS");
		const bool metrics = (metrics_env != NULL && strcmp(metrics_env, "1") == 0);
		s_l5_metrics_enabled.store(metrics, std::memory_order_release);
		if (metrics) {
			std::atexit(l5_emit_frame_metrics_once);
		}
	});
}

static void l5_destroy_slot_resources(L5FrameSlot &slot)
{
	// Destroy SDL_Texture before releasing the CVPixelBufferRef it wraps.
	if (slot.texture) {
		SDL_DestroyTexture(slot.texture);
		slot.texture = NULL;
	}
	if (slot.pixel_buffer) {
#if defined(__APPLE__) && defined(SDL_PLATFORM_MACOS)
		ns_frame_buffer_release_osx(slot.pixel_buffer);
#endif
		slot.pixel_buffer = NULL;
	}
	slot.pending_rect = {0, 0, 0, 0};
	slot.width = 0;
	slot.height = 0;
}

static bool l5_create_double_buffer_slots(SDL_Renderer *renderer, int width, int height,
                                          bool scale_nearest, L5FrameSlot out_slots[2])
{
#if defined(__APPLE__) && defined(SDL_PLATFORM_MACOS)
	if (!s_l5_iosurface_requested.load(std::memory_order_acquire) ||
	    !renderer || width <= 0 || height <= 0) {
		return false;
	}
	// SDL_CreateTextureWithProperties ignores the Metal pixelbuffer property on
	// non-Metal renderers (software/dummy/opengl); require Metal explicitly.
	const char *rname = SDL_GetRendererName(renderer);
	if (!rname || SDL_strcasecmp(rname, "metal") != 0) {
		return false;
	}
	L5FrameSlot tmp[2] = {};
	for (int i = 0; i < 2; ++i) {
		void *pb = ns_frame_buffer_create_osx(width, height);
		if (!pb) {
			l5_destroy_slot_resources(tmp[0]);
			return false;
		}
		SDL_PropertiesID props = SDL_CreateProperties();
		if (!props) {
			ns_frame_buffer_release_osx(pb);
			l5_destroy_slot_resources(tmp[0]);
			return false;
		}
		SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ARGB8888);
		SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
		SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
		SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
		SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER, pb);
		SDL_Texture *tex = SDL_CreateTextureWithProperties(renderer, props);
		SDL_DestroyProperties(props);
		if (!tex) {
			ns_frame_buffer_release_osx(pb);
			l5_destroy_slot_resources(tmp[0]);
			return false;
		}
		SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE);
		if (scale_nearest) {
			SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
		}
		tmp[i].pixel_buffer = pb;
		tmp[i].texture = tex;
		tmp[i].pending_rect = {0, 0, width, height};
		tmp[i].width = width;
		tmp[i].height = height;
	}
	out_slots[0] = tmp[0];
	out_slots[1] = tmp[1];
	return true;
#else
	(void)renderer;
	(void)width;
	(void)height;
	(void)scale_nearest;
	(void)out_slots;
	return false;
#endif
}

struct L5TeardownBundle {
	SDL_Texture *cursor_tex;
	SDL_Texture *plain_tex;
	L5FrameSlot slots[2];
	bool was_l5;
};

static void l5_destroy_bundle_inline(L5TeardownBundle *b)
{
	if (!b)
		return;
	if (b->cursor_tex)
		SDL_DestroyTexture(b->cursor_tex);
	if (b->was_l5) {
		l5_destroy_slot_resources(b->slots[0]);
		l5_destroy_slot_resources(b->slots[1]);
	} else if (b->plain_tex) {
		SDL_DestroyTexture(b->plain_tex);
	}
}

static void SDLCALL l5_destroy_bundle_on_main(void *userdata)
{
	L5TeardownBundle *b = static_cast<L5TeardownBundle *>(userdata);
	l5_destroy_bundle_inline(b);
	delete b;
}
static int last_cursor_x = 0;
static int last_cursor_y = 0;
static int last_cursor_w = 16;
static int last_cursor_h = 16;
static int last_cursor_hot_x = 1;
static int last_cursor_hot_y = 1;
static bool last_cursor_visible = false;

/*
 * Native ATI scanout preserves the legacy SDL/VNC surface size and scales a
 * validated guest PixMap into it. Keep absolute input and the hardware-cursor
 * anchor in the same coordinate space; otherwise an 800x600 guest shown at
 * 640x480 misses clicks by up to 160 pixels and draws the cursor off target.
 * These dimensions are published only after the PixMap and BAR bounds pass.
 */
static std::atomic<int> s_ati_guest_width{0};
static std::atomic<int> s_ati_guest_height{0};
/* #2660: the staging surface's own extent, published whenever the ATI tick
 * creates or replaces it. Input (main thread) and cursor (emulation thread)
 * mapping read these instead of dereferencing drv->s/guest_surface, which the
 * redraw thread may swap when the guest changes mode. 0 = not yet published;
 * callers then fall back to the surface they already hold. */
static std::atomic<int> s_ati_host_width{0};
static std::atomic<int> s_ati_host_height{0};
/* Staging surfaces replaced by a mode-follow resize. The redraw thread swaps
 * pointers under sdl_update_video_mutex, but the main thread also reads
 * guest_surface->w/h outside that mutex (window-resize events), so the old
 * surface is freed later, on the renderer thread, by present_sdl_video().
 * In plain terms: never free a surface another thread may be looking at.
 * Guarded by sdl_update_video_mutex. */
static std::vector<SDL_Surface *> s_ati_retired_surfaces;

#if defined(SHEEPSHAVER) && defined(SDL_PLATFORM_MACOS)
static std::atomic<bool> s_seamless_enabled{false};
static std::vector<uint8_t> s_seamless_mask;
static std::vector<uint8_t> s_seamless_collect_buf;
static uint64_t s_seamless_last_version = 0;
static bool s_seamless_last_ok = false;
static int s_seamless_mask_w = 0;
static int s_seamless_mask_h = 0;
static int s_seamless_last_mouse_ignore = -1;
static std::atomic<bool> s_seamless_mouse_ignored{false};
static std::atomic<bool> s_seamless_in_fullscreen{false};
static std::atomic<bool> s_seamless_hover_poll_pending{false};

/* Seamless drag/grow outline reveal (#171).
 *
 * Mac OS draws a window's drag or grow outline straight onto the screen,
 * outside every window's strucRgn, so the seamless mask made it transparent
 * wherever it was over the macOS desktop.
 *
 * While the guest's mouse button is UP, present_sdl_video() mirrors every
 * converted frame (the pixels handed to the texture, before masking) into
 * s_seamless_reveal_baseline. When the button goes DOWN the mirror is frozen,
 * and until release any pixel outside the mask whose RGB differs from the
 * frozen frame is left opaque (seamless::ApplyMaskRectWithBaselineToARGB32).
 * The mirror is kept while up, not captured on the press, because presents
 * are not synchronous with the press: by the first present that sees the
 * button down the guest may already have drawn its first outline, and a
 * baseline holding that outline would hide it and then show its erase as a
 * ghost for the rest of the drag.
 *
 * The per-pixel decision is stateless (current frame against the frozen one),
 * so ordinary dirty-rect presents stay correct during a hold: the guest's XOR
 * erase changes framebuffer bytes, every producer reports any changed byte as
 * dirty (by diff, write fault or explicit rect), and the erased pixel then
 * matches the baseline again and goes back to transparent.
 *
 * Deliberate bounds; later edits must not widen them silently:
 *   - Armed only by an up -> down transition of MBState observed while
 *     seamless is on and windowed. MBState reads 0 ("down") from zeroed low
 *     memory after a restart or snapshot restore, so a button that is already
 *     down, or that never reads "up", never arms it.
 *   - It reveals CHANGED pixels, not outlines: it has no Window Manager
 *     knowledge. Accepted consequence: any guest drawing on ground outside
 *     the mask during a hold becomes opaque until release. Drag Manager
 *     outlines are wanted; a desktop icon highlight, or stray repaints during
 *     a very long hold, are accepted.
 *   - Ground that was inside the mask at any time during the hold is excluded
 *     (the baseline's alpha byte), so a window or menu that closes mid-hold
 *     cannot expose the OS 9 desktop behind it.
 *     A window that closes between the last present and the press present
 *     is not covered: its area was never in a mask this hold saw, so it stays
 *     eligible and the guest's repaint of it shows until release.
 *   - Dropped (back to the plain mask, with a full repaint) on button-up,
 *     seamless off, fullscreen, a failed mask collection, a mode/size change
 *     or a gamma change. Not re-armed until the next press. There is no
 *     palette generation to key on (the generic, bridge-CLUT and ATI indexed
 *     paths each track their own), so an 8-bit palette change mid-hold is
 *     NOT detected and shows the whole desktop until release.
 *   - No timeout. An MBState stuck "down" after arming keeps the hold, and
 *     in refresh-driven mode a present per redraw tick, until it clears.
 *   - Cost per click, drag or not: one full-frame eligibility pass at the
 *     press and one full repaint at the release.
 *   - It never writes to s_seamless_mask: click-through hit-testing
 *     (seamless_update_mouse_ignore_on_main) reads that mask and must not
 *     change during a drag.
 *
 * The arm / freeze / release decision is SeamlessRevealHold
 * (seamless_regions.h), unit-tested in test_seamless_regions.cpp. It and the
 * buffer are used on the SDL main thread only (present_sdl_video,
 * SDLVideoSetSeamless, window teardown) and need no lock; the one exception
 * is its atomic `holding` flag, which the redraw thread reads so it can keep
 * presents coming during a hold (schedule_refresh_present_for_redraw_tick).
 * The buffer is w*h*4 bytes of host heap (about 3 MiB at 1024x768), allocated
 * once seamless is on and windowed, reused across holds and released when
 * seamless is turned off. */
static std::vector<uint32_t> s_seamless_reveal_baseline;
static SeamlessRevealHold s_seamless_reveal;

static void seamless_reveal_reset_on_main(bool release_buffer)
{
	s_seamless_reveal.Reset();
	if (release_buffer)
		std::vector<uint32_t>().swap(s_seamless_reveal_baseline);
}

// NS_SEAMLESS_PROBE=1 (the existing seamless probe gate) adds a change-only,
// capped [SEAMLESS-REVEAL] line. held=1 with n>0 is the in-band witness that
// pixels outside the mask were kept opaque during a hold. After a hold the
// witness is the held=0 line whose rect= is the whole frame: that present
// repainted everything through the plain mask. Its n=0 proves nothing by
// itself, since without a baseline nothing is ever counted.
static bool seamless_reveal_probe_enabled(void)
{
	static int enabled = -1;
	if (enabled < 0) {
		const char *env = getenv("NS_SEAMLESS_PROBE");
		enabled = (env && strcmp(env, "1") == 0) ? 1 : 0;
	}
	return enabled == 1;
}

static void seamless_reveal_probe_log(bool held, const SeamlessRevealStats &st,
                                      const SDL_Rect &rect)
{
	static bool has_last = false;
	static bool last_held = false;
	static SeamlessRevealStats last = {};
	static unsigned lines = 0;
	const bool changed = !has_last || held != last_held ||
	    st.pixels != last.pixels || st.left != last.left || st.top != last.top ||
	    st.right != last.right || st.bottom != last.bottom;
	if (!changed)
		return;
	// A release is always worth a line; cap the per-frame ones.
	const bool release = has_last && last_held && !held;
	has_last = true;
	last_held = held;
	last = st;
	if (!release && lines >= 400)
		return;
	++lines;
	// n and bbox describe the presented rect only (frame coordinates,
	// right/bottom exclusive): a partial present reports its own rect.
	fprintf(stderr, "[SEAMLESS-REVEAL] held=%d n=%llu bbox=%d,%d,%d,%d rect=%d,%d,%d,%d\n",
	        held ? 1 : 0, (unsigned long long)st.pixels,
	        st.left, st.top, st.right, st.bottom,
	        rect.x, rect.y, rect.w, rect.h);
}

static bool resolve_seamless_enabled(void)
{
	const char *env = getenv("NS_SEAMLESS");
	if (env && *env)
		return strcmp(env, "1") == 0;
	return PrefsFindBool("seamless");
}

static void seamless_update_mouse_ignore_on_main(void)
{
	if (!SDL_IsMainThread() || !s_seamless_enabled || !sdl_window || !sdl_renderer)
		return;
	if (is_fullscreen_osx(sdl_window) ||
	    (SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_FULLSCREEN) != 0) {
		if (s_seamless_last_mouse_ignore != 0) {
			s_seamless_last_mouse_ignore = 0;
			s_seamless_mouse_ignored.store(false, std::memory_order_release);
			set_mouse_ignore(sdl_window, 0);
		}
		return;
	}
	if (!s_seamless_last_ok || s_seamless_mask_w <= 0 || s_seamless_mask_h <= 0 ||
	    s_seamless_mask.size() != (size_t)s_seamless_mask_w * (size_t)s_seamless_mask_h) {
		if (s_seamless_last_mouse_ignore != 0) {
			s_seamless_last_mouse_ignore = 0;
			s_seamless_mouse_ignored.store(false, std::memory_order_release);
			set_mouse_ignore(sdl_window, 0);
		}
		return;
	}
	float win_x = 0.0f, win_y = 0.0f;
	if (!ns_macosx_seamless_mouse_local_point(sdl_window, &win_x, &win_y)) {
		float gx = 0.0f, gy = 0.0f;
		int wx = 0, wy = 0;
		SDL_GetGlobalMouseState(&gx, &gy);
		SDL_GetWindowPosition(sdl_window, &wx, &wy);
		win_x = gx - (float)wx;
		win_y = gy - (float)wy;
	}
	float lx = 0.0f, ly = 0.0f;
	if (!SDL_RenderCoordinatesFromWindow(sdl_renderer, win_x, win_y, &lx, &ly))
		return;
	const int mx = (int)lx;
	const int my = (int)ly;
	int ignore = 0;
	if (mx >= 0 && mx < s_seamless_mask_w && my >= 0 && my < s_seamless_mask_h) {
		ignore = (s_seamless_mask[(size_t)my * (size_t)s_seamless_mask_w + (size_t)mx] == 0) ? 1 : 0;
	}
	if (ignore != s_seamless_last_mouse_ignore) {
		s_seamless_last_mouse_ignore = ignore;
		s_seamless_mouse_ignored.store(ignore != 0, std::memory_order_release);
		set_mouse_ignore(sdl_window, ignore);
	}
}

static void seamless_schedule_mouse_ignore_poll_on_main(void)
{
	if (!s_seamless_enabled || s_seamless_in_fullscreen.load(std::memory_order_acquire))
		return;
	if (SDL_IsMainThread()) {
		seamless_update_mouse_ignore_on_main();
		return;
	}
	bool expected = false;
	if (!s_seamless_hover_poll_pending.compare_exchange_strong(
	        expected, true, std::memory_order_acq_rel))
		return;
	if (!SDL_RunOnMainThread([](void *) {
		s_seamless_hover_poll_pending.store(false, std::memory_order_release);
		seamless_update_mouse_ignore_on_main();
	}, NULL, false)) {
		s_seamless_hover_poll_pending.store(false, std::memory_order_release);
	}
}
#endif

static int map_display_axis(int value, int from_extent, int to_extent)
{
	return ati_map_display_axis(value, from_extent, to_extent);
}

static void ati_guest_to_host_point(int &x, int &y, int host_width, int host_height)
{
	const int guest_width = s_ati_guest_width.load(std::memory_order_acquire);
	const int guest_height = s_ati_guest_height.load(std::memory_order_acquire);
	if (guest_width > 0 && guest_height > 0) {
		x = map_display_axis(x, guest_width, host_width);
		y = map_display_axis(y, guest_height, host_height);
	}
}

/* Prefer the published staging extent (see s_ati_host_width) over a caller's
 * possibly stale surface pointer. Once the surface follows the guest (#2660)
 * both extents are equal and the mapping is the identity. */
static void ati_published_host_extent(int &host_width, int &host_height)
{
	const int w = s_ati_host_width.load(std::memory_order_acquire);
	const int h = s_ati_host_height.load(std::memory_order_acquire);
	if (w > 0 && h > 0) {
		host_width = w;
		host_height = h;
	}
}

static void ati_host_to_guest_point(int &x, int &y, int host_width, int host_height)
{
	const int guest_width = s_ati_guest_width.load(std::memory_order_acquire);
	const int guest_height = s_ati_guest_height.load(std::memory_order_acquire);
	if (guest_width > 0 && guest_height > 0) {
		x = map_display_axis(x, host_width, guest_width);
		y = map_display_axis(y, host_height, guest_height);
	}
}

// Provenance (L4): color & 32x32 cursor helpers (inspired by ibraud/SheepRazor
// SheepRazor/src/video.cpp & BasiliskII/src/SDL/video_sdl3.cpp, Isaac Braud,
// 74d93b1250 / HEAD, Tier 3 GPL-2.0-or-later). All helpers operate on a single
// stack-local snapshot taken via VideoSnapshotCursorState() so concurrent writes on
// the CPU/EmulOp thread can never tear across blankness/dimensions/pixels/hotspot.
static bool cursor_image_is_blank(const VideoCursorImage &img, const uint8 *mac_cursor)
{
	if (img.valid && img.width > 0 && img.height > 0 &&
	    img.width <= NS_HW_CURSOR_MAX_DIM && img.height <= NS_HW_CURSOR_MAX_DIM) {
		const uint32 count = img.width * img.height;
		for (uint32 i = 0; i < count; ++i) {
			if (img.pixels[i] != 0)
				return false;
		}
		if (img.has_invert) {
			for (uint32 y = 0; y < img.height; ++y) {
				for (int b = 0; b < 4; ++b) {
					if (img.invert_mask[y * 4 + b] != 0)
						return false;
				}
			}
		}
		return true;
	}
	for (int i = 0; i < 32; ++i)
		if (mac_cursor[4 + i] != 0 || mac_cursor[36 + i] != 0)
			return false;
	return true;
}

static void cursor_image_hotspot(const VideoCursorImage &img, const uint8 *mac_cursor,
                                 bool blank, int &x, int &y)
{
	if (blank) {
		x = 1;
		y = 1;
	} else if (img.valid && img.width > 0 && img.height > 0 &&
	           img.width <= NS_HW_CURSOR_MAX_DIM && img.height <= NS_HW_CURSOR_MAX_DIM) {
		x = (int)std::min(img.hot_x, img.width - 1);
		y = (int)std::min(img.hot_y, img.height - 1);
	} else {
		x = std::min((int)mac_cursor[2], 15);
		y = std::min((int)mac_cursor[3], 15);
	}
}

static void cursor_image_dimensions(const VideoCursorImage &img, bool blank, int &w, int &h)
{
	if (!blank && img.valid &&
	    img.width > 0 && img.height > 0 &&
	    img.width <= NS_HW_CURSOR_MAX_DIM && img.height <= NS_HW_CURSOR_MAX_DIM) {
		w = (int)img.width;
		h = (int)img.height;
	} else {
		w = 16;
		h = 16;
	}
}

static bool mac_cursor_is_blank()
{
	VideoCursorImage img = {};
	uint8 bw_cur[68] = {};
	VideoSnapshotCursorState(&img, bw_cur);
	return cursor_image_is_blank(img, bw_cur);
}

static void mac_cursor_hotspot(int &x, int &y)
{
	VideoCursorImage img = {};
	uint8 bw_cur[68] = {};
	VideoSnapshotCursorState(&img, bw_cur);
	cursor_image_hotspot(img, bw_cur, cursor_image_is_blank(img, bw_cur), x, y);
}

static void mac_cursor_dimensions(int &w, int &h)
{
	VideoCursorImage img = {};
	uint8 bw_cur[68] = {};
	VideoSnapshotCursorState(&img, bw_cur);
	cursor_image_dimensions(img, cursor_image_is_blank(img, bw_cur), w, h);
}
// The legacy SheepShaver NDRV calls VideoVBL() on the renderer-owning thread.
// A ROM-native framebuffer driver does not know that host-only native op, so
// the redraw thread must ask SDL to present its completed dirty rectangle on
// the main thread instead. This is enabled only while the native PCI display
// endpoint owns the machine BAR0 framebuffer.
//
// SDL_RunOnMainThread() callbacks can outlive the driver instance which queued
// them. A lifecycle generation travels as callback userdata so an old callback
// cannot touch a replacement renderer (or globals already destroyed at exit).
static std::atomic<bool> s_refresh_driven_present{false};
// Zero means no callback is queued; otherwise this is the lifecycle generation
// which owns the queued callback.
static std::atomic<uint32_t> s_refresh_present_queued_generation{0};
static std::atomic<uint32_t> s_refresh_present_generation{1};
// SiliconSheep owns the primary embedded Console. Keep the native SDL window
// as a recoverable fallback without presenting a second generic app window.
// Standalone SheepShaver launches leave this true and retain legacy behavior.
static std::atomic<bool> s_native_window_visible{true};
static std::atomic<bool> s_sdl_video_driver_headless{false};
// True only when the window is hidden by NS_SDL_HIDE_WINDOW rather than the Console (#3656),
// so the creation receipt does not claim a SiliconSheep Console arm it is not running.
static std::atomic<bool> s_native_hidden_by_request{false};
// A machine-owned BAR0 is live guest VRAM, not an SDL-owned draw surface.
// Snapshot changed pixels into an owned surface before the main thread reads
// them for texture/VNC presentation.
static bool s_native_bar0_staging = false;
/* Set only after the authentic ATI PixMap passes validation and its immutable
 * BAR snapshot has been converted to the staging surface's RRGGBBAA contract.
 * The texture then needs an explicit RRGGBBAA -> AARRGGBB conversion; the
 * legacy raw guest-32 path still needs its full byte swap. */
static bool s_ati_native_scanout_active = false;
static std::atomic<bool> s_ati_restored_scanout{false};

void VideoRestoreAtiScanout(void)
{
	s_ati_restored_scanout.store(true, std::memory_order_release);
}
// Set under sdl_update_video_mutex when VideoPlatformResetForRestart() restores
// drv->s/host_surface back to VIDEO_MODE_X x VIDEO_MODE_Y while clearing
// s_ati_native_scanout_active, so ati_follow_staging_on_renderer_locked() still
// resyncs sdl_texture before Gen-2 pre-ATI / Extensions-Off frames lock it.
static bool s_ati_texture_resync_needed = false;
// Set by VideoPlatformResetForRestart() on same-PID Restart (#3360) and
// consumed on the 60 Hz redraw thread so ns_ati_native_scanout_tick()'s
// function-local last-mode cache clears on the first Gen-2 tick.
static std::atomic<bool> s_ati_native_scanout_reset_requested{false};
#ifndef USE_CPU_EMUL_SERVICES
static bool s_restart_redraw_paused = false;
#endif

/* #863 diagnostic: follow the two reproducible stale-image rectangles across
 * BAR0 -> scanout snapshot -> SDL staging -> presentation. The historical R100
 * flag/prefix remain stable for existing boot scripts, but this observes the
 * adapter-neutral xRGB presentation contract, not R100 register behaviour.
 * Raw byte hashes are misleading because ATI stores big-endian 00RRGGBB while
 * SDL staging is a native uint32 RRGGBBAA value, so normalize every source.
 * Keep the probe default-off and bounded; it locates the first divergent layer
 * without making repaint behaviour depend on diagnostic timing. */
struct R100ArtifactRect { int x, y, w, h; };
static const R100ArtifactRect s_r100_artifact_rects[2] = {
	{335, 68, 32, 45}, {333, 169, 26, 61},
};
static std::atomic<uint64_t> s_r100_artifact_refresh_generation{0};
static std::atomic<uint64_t> s_r100_artifact_pending_generation{0};

static bool r100_artifact_pipeline_hash_enabled()
{
	static const bool enabled = []() {
		const char *v = getenv("NS_R100_ARTIFACT_PIPELINE_HASH");
		const bool on = v && v[0] && v[0] != '0';
		if (on)
			fprintf(stderr, "[R100-PIPE] ARMED rects=335,68,32x45;333,169,26x61 limit=256\n");
		return on;
	}();
	return enabled;
}

static uint64_t r100_artifact_fnv_word(uint64_t hash, uint32_t rgba)
{
	for (int shift = 24; shift >= 0; shift -= 8) {
		hash ^= (rgba >> shift) & 0xffu;
		hash *= UINT64_C(1099511628211);
	}
	return hash;
}

static uint64_t r100_artifact_hash_surface(const SDL_Surface *surface,
	const R100ArtifactRect &rect)
{
	uint64_t hash = UINT64_C(1469598103934665603);
	if (!surface || !surface->pixels || rect.x < 0 || rect.y < 0 ||
	    rect.x + rect.w > surface->w || rect.y + rect.h > surface->h)
		return 0;
	for (int y = rect.y; y < rect.y + rect.h; ++y) {
		const uint32_t *row = (const uint32_t *)((const uint8_t *)surface->pixels +
			y * surface->pitch);
		for (int x = rect.x; x < rect.x + rect.w; ++x)
			hash = r100_artifact_fnv_word(hash, row[x]);
	}
	return hash;
}

static uint64_t r100_artifact_hash_xrgb(const uint8_t *pixels,
	const AtiScanoutDescriptor &descriptor, int host_width, int host_height,
	const R100ArtifactRect &rect)
{
	uint64_t hash = UINT64_C(1469598103934665603);
	if (!pixels || descriptor.row_bytes <= 0 || rect.x < 0 || rect.y < 0 ||
	    rect.x + rect.w > host_width || rect.y + rect.h > host_height)
		return 0;
	for (int y = rect.y; y < rect.y + rect.h; ++y) {
		const int sy = ati_nearest_source_coordinate(y, descriptor.height, host_height);
		for (int x = rect.x; x < rect.x + rect.w; ++x) {
			const int sx = ati_nearest_source_coordinate(x, descriptor.width, host_width);
			const uint8_t *p = pixels + sy * descriptor.row_bytes + sx * 4;
			const uint32_t rgba = ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) |
			                      ((uint32_t)p[3] << 8) | 0xffu;
			hash = r100_artifact_fnv_word(hash, rgba);
		}
	}
	return hash;
}

static void r100_artifact_log(const char *stage, uint64_t generation, char box,
	uint64_t a, uint64_t b, uint64_t c, const SDL_Rect *dirty,
	bool unchanged, bool converted, std::atomic<uint64_t> &last_a,
	std::atomic<uint64_t> &last_b, std::atomic<uint64_t> &last_c)
{
	static std::atomic<unsigned> lines{0};
	const uint64_t old_a = last_a.exchange(a, std::memory_order_relaxed);
	const uint64_t old_b = last_b.exchange(b, std::memory_order_relaxed);
	const uint64_t old_c = last_c.exchange(c, std::memory_order_relaxed);
	if (old_a == a && old_b == b && old_c == c)
		return;
	if (lines.fetch_add(1, std::memory_order_relaxed) >= 256)
		return;
	fprintf(stderr,
	        "[R100-PIPE] gen=%llu %s box=%c a=%016llx b=%016llx c=%016llx unchanged=%u converted=%u dirty=%d,%d,%dx%d\n",
	        (unsigned long long)generation, stage, box,
	        (unsigned long long)a, (unsigned long long)b, (unsigned long long)c,
	        unchanged ? 1u : 0u, converted ? 1u : 0u,
	        dirty ? dirty->x : 0, dirty ? dirty->y : 0,
	        dirty ? dirty->w : 0, dirty ? dirty->h : 0);
}

static bool ati_frame_lifecycle_env_enabled()
{
	static const bool enabled = []() {
		const char *v = getenv("NS_M18_RAGE128PS_FRAME_LIFECYCLE");
		return v != NULL && *v != '\0' && strcmp(v, "0") != 0;
	}();
	return enabled;
}

static void ati_watch_manifest_surface_stage(const char *stage,
	uint64_t generation, SDL_Surface *surface, const SDL_Rect *valid_rect)
{
	if (!surface || !surface->pixels) return;
	/* NSATIFrameLifecycleFullStage() returns immediately when frame lifecycle
	 * telemetry is disabled or generation == 0; gate the full-frame FNV-1a pass
	 * here so normal 60 Hz scanout/present does not hash 1.44 MB twice per frame
	 * only to discard the digest. */
	if (ati_frame_lifecycle_env_enabled() && generation != 0u) {
		int full_stage = -1;
		if (!strcmp(stage, "scan-post"))
			full_stage = NS_ATI_FRAME_FULL_SCAN_POST;
		else if (!strcmp(stage, "present-input"))
			full_stage = NS_ATI_FRAME_FULL_PRESENT_INPUT;
		if (full_stage >= 0 && surface->format == SDL_PIXELFORMAT_RGBA8888) {
			/* Stage equality is a whole-frame claim. The four points below remain a
			 * cheap locator, but could miss corruption anywhere else in the image. */
			uint64_t hash = NSATIFrameLifecycleHashDimensions(surface->w, surface->h);
			for (int y = 0; y < surface->h; ++y) {
				const uint8 *row = (const uint8 *)surface->pixels + y * surface->pitch;
				for (int x = 0; x < surface->w; ++x) {
					uint32 raw;
					memcpy(&raw, row + x * 4, 4);
					const uint32 rgb = ati_surface_rgba8888_to_argb8888(raw);
					for (int shift = 16; shift >= 0; shift -= 8) {
						hash ^= (uint8)(rgb >> shift);
						hash *= UINT64_C(1099511628211);
					}
				}
			}
			NSATIFrameLifecycleFullStage(generation, (uint32)full_stage,
			    (uint32)surface->w, (uint32)surface->h, hash, true);
		} else if (full_stage >= 0) {
			NSATIFrameLifecycleFullStage(generation, (uint32)full_stage,
			    surface->w > 0 ? (uint32)surface->w : 0u,
			    surface->h > 0 ? (uint32)surface->h : 0u, 0u, false);
		}
	}
	uint32 raw[4] = {}, decoded[4] = {}, valid = 0;
	for (unsigned i = 0; i < 4; ++i) {
		int x, y;
		if (!NSATIWatchManifestPoint(i, &x, &y) || x < 0 || y < 0 ||
		    x >= surface->w || y >= surface->h) continue;
		if (valid_rect && (x < valid_rect->x || y < valid_rect->y ||
		    x >= valid_rect->x + valid_rect->w || y >= valid_rect->y + valid_rect->h))
			continue;
		memcpy(&raw[i], (const uint8 *)surface->pixels + y * surface->pitch + x * 4, 4);
		decoded[i] = ati_surface_rgba8888_to_argb8888(raw[i]) & 0x00ffffffu;
		valid |= 1u << i;
	}
	NSATIWatchManifestStage(generation, stage, valid, raw, decoded);
}
static int screen_depth;							// Depth of current screen
#ifdef SHEEPSHAVER
static SDL_Cursor *sdl_cursor = NULL;				// Copy of Mac cursor
#endif
static SDL_Palette *sdl_palette = NULL;				// Color palette to be used as CLUT and gamma table
static bool sdl_palette_changed = false;			// Flag: Palette changed, redraw thread must set new colors
static bool toggle_fullscreen = false;
static bool did_install_event_filter = false;
static SDL_EventFilter prev_event_filter = NULL;
static void *prev_event_filter_userdata = NULL;

static bool mouse_grabbed = false;
static std::atomic<bool> s_sdl3_mouse_grabbed{false};
static std::atomic<uint64_t> s_sdl3_present_frame_count{0};
// The click that enters relative mode is host UI, not a guest click. Suppress
// its matching release so the guest never sees an unmatched button transition.
static std::atomic<bool> suppress_capture_click_release{false};
// Host Ctrl+F5 grab-toggle hotkey suppresses BOTH key-down and its paired
// key-up so guest ADB never sees an unmatched F5 (0x60) transition.
static std::atomic<bool> suppress_hotkey_f5_release{false};

// NS_INPUT_LOCKOUT: when set (non-empty, non-"0"), the SDL3 window ignores all host
// mouse + keyboard + text + drop input and never grabs/captures the cursor.
// VNC-injected events (tagged with VNC_SYNTHETIC_INPUT_ID) still pass through so
// an automated VNC-driven test cannot be disturbed by the host.
static SDLInputLockout s_input_lockout;
static SDLInputHolds<128> guest_keys;
static SDLInputHolds<3> guest_buttons;
static bool vnc_input_trace = false;
// Manual qualification traces only native events delivered to this emulator.
// It does not install a host-global keyboard or mouse observer.
static bool host_input_trace = false;
#if defined(SHEEPSHAVER) && !defined(WIN32)
static bool native_pointer_trace = false;
static std::atomic<uint64_t> native_pointer_sequence{1};
#endif

// Observer state belongs to this event-dispatch lane, not to the guest or USB
// transport. Sequence association says which native motion preceded a button;
// it does not certify that the guest reached that motion's target.
struct HostPointerTraceMotion {
	uint64 sequence = 0, timestamp = 0;
	uint32 window = 0, device = 0;
	int x = 0, y = 0;
	bool relative = false, dispatched = false, logged = false;
};
static HostPointerTraceMotion host_pointer_trace_motion;

static bool host_pointer_trace_take(bool motion)
{
	if (!host_input_trace)
		return false;
	static unsigned motions = 0, buttons = 0;
	static bool truncated = false;
	unsigned &count = motion ? motions : buttons;
	if (count < (motion ? 64u : 16u)) {
		++count;
		return true;
	}
	if (!truncated) {
		truncated = true;
		fprintf(stderr, "[HOST-POINTER] truncated lane=%s caps=64-motion,16-button; other lane retains its own budget\n",
		        motion ? "motion" : "button");
	}
	return false;
}

static void host_pointer_trace_moved(const SDL_MouseMotionEvent &event,
                                    float raw_x, float raw_y, float raw_dx, float raw_dy,
                                    bool relative, int x, int y, bool dispatched)
{
	if (!host_input_trace || event.which == VNC_SYNTHETIC_INPUT_ID)
		return;
	HostPointerTraceMotion &last = host_pointer_trace_motion;
	++last.sequence;
	last.timestamp = event.timestamp;
	last.window = event.windowID;
	last.device = event.which;
	last.x = x; last.y = y;
	last.relative = relative; last.dispatched = dispatched;
	last.logged = host_pointer_trace_take(true);
	if (!last.logged)
		return;
	fprintf(stderr, "[HOST-POINTER-MOTION] stage=before-handoff native_seq=%llu event_ns=%llu window=%u device=%u grab=%d "
	        "raw=(%.3f,%.3f) raw_delta=(%.3f,%.3f) render=(%.3f,%.3f) render_delta=(%.3f,%.3f) "
	        "handoff=%s value=(%d,%d) handoff_selected=%d\n",
	        (unsigned long long)last.sequence, (unsigned long long)event.timestamp,
	        (unsigned)event.windowID, (unsigned)event.which, relative ? 1 : 0,
	        raw_x, raw_y, raw_dx, raw_dy, event.x, event.y, event.xrel, event.yrel,
	        relative ? "relative-delta" : "guest-target", x, y, dispatched ? 1 : 0);
}

static void host_pointer_trace_button(const SDL_MouseButtonEvent &event,
                                     unsigned guest_button, bool down, bool grabbed,
                                     bool dispatched)
{
	if (event.which == VNC_SYNTHETIC_INPUT_ID || !host_pointer_trace_take(false))
		return;
	int guest_x = 0, guest_y = 0;
	uint32 guest_sequence = 0;
	// This getter copies the existing observation under mouse_lock; it reads no
	// guest memory and releases that lock before HostMouseDown/Up can enter USB.
	const bool guest_valid = ADBGetGuestCursor(&guest_x, &guest_y, &guest_sequence);
	const HostPointerTraceMotion &last = host_pointer_trace_motion;
	const bool same_source = last.sequence && last.window == event.windowID &&
	                         last.device == event.which && last.relative == grabbed;
	const bool age_valid = last.sequence && event.timestamp >= last.timestamp;
	fprintf(stderr, "[HOST-POINTER-BUTTON] stage=before-handoff event_ns=%llu window=%u device=%u grab=%d "
	        "raw=(%.3f,%.3f) down=%d sdl=%u mac=%u handoff_selected=%d "
	        "last_native_seq=%llu last_motion_logged=%d same_source_mode=%d motion_age_valid=%d motion_age_ns=%llu "
	        "last_handoff=%s last_value=(%d,%d) last_dispatched=%d "
	        "guest_valid=%d guest_seq=%u guest=(%d,%d) guest_age=unmeasured\n",
	        (unsigned long long)event.timestamp, (unsigned)event.windowID, (unsigned)event.which,
	        grabbed ? 1 : 0, event.x, event.y, down ? 1 : 0, (unsigned)event.button,
	        guest_button, dispatched ? 1 : 0, (unsigned long long)last.sequence,
	        last.logged ? 1 : 0, same_source ? 1 : 0, age_valid ? 1 : 0,
	        (unsigned long long)(age_valid ? event.timestamp - last.timestamp : 0),
	        !last.sequence ? "unobserved" : (last.relative ? "relative-delta" : "guest-target"),
	        last.x, last.y, last.dispatched ? 1 : 0, guest_valid ? 1 : 0,
	        (unsigned)guest_sequence, guest_x, guest_y);
}

// Mutex to protect SDL events
static SDL_Mutex *sdl_events_lock = NULL;
#define LOCK_EVENTS SDL_LockMutex(sdl_events_lock)
#define UNLOCK_EVENTS SDL_UnlockMutex(sdl_events_lock)

// Mutex to protect palette
static SDL_Mutex *sdl_palette_lock = NULL;
#define LOCK_PALETTE SDL_LockMutex(sdl_palette_lock)
#define UNLOCK_PALETTE SDL_UnlockMutex(sdl_palette_lock)

// Previously set gamma tables
static uint16 last_gamma_red[256];
static uint16 last_gamma_green[256];
static uint16 last_gamma_blue[256];
/*
 * Clean-room presentation gamma LUT applied on texture upload.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/stand_window_macos.m, GPL-2.0-or-later):
 *   - Apply 256-entry RGB gamma LUT at host presentation time without mutating
 *     guest VRAM, refreshing full screen when the LUT generation changes.
 * Adapted independently to SheepStation's SDL3 copy_host_surface_rect_to_argb8888()
 * so both L5 IOSurface and SDL_LockTexture work uniformly with zero identity cost.
 */
static bool s_last_gamma_valid = false;
static Sdl3GammaLut s_gamma_lut = sdl3_gamma_lut_identity();
static uint64_t s_last_presented_gamma_gen = 0;

static void update_window_aspect_ratio_on_main(int guest_w, int guest_h);
#ifdef SHEEPSHAVER
static NSDisplayFullscreenSync s_fullscreen_mode_sync = {};
#endif

// Video refresh function
static void VideoRefreshInit(void);
static void (*video_refresh)(void);


// Prototypes
static int redraw_func(void *arg);
static int present_sdl_video();
static bool console_managed()
{
	static const bool cached = ns_console_is_managed_env(
		getenv("NS_CONSOLE_MANAGED"),
		getenv("NS_SILICONSHEEP_CONSOLE"));
	return cached;
}

static bool native_sdl3_chrome_enabled()
{
	static const bool cached = ns_console_is_native_sdl3_env(
		getenv("NS_CONSOLE_MANAGED"));
	return cached;
}

static std::atomic<bool> s_resolution_locked{false};
static std::atomic<bool> s_sdl3_window_focused{false};
static std::mutex s_chrome_json_mutex;
static std::string s_latest_chrome_json;
static std::atomic<uint32_t> resize_pending_wh(0);	// (w<<16)|h; 0 = nothing pending
static std::atomic<uint64_t> resize_last_event_ms(0);
static std::atomic<uint64_t> s_chrome_resize_suppress_until_ns{0};
// Suppresses motion-only user_input_observed notifications briefly after a
// programmatic RPC ungrab so SDL_SetWindowRelativeMouseMode(false) coordinate
// resync events cannot be mistaken for physical user mouse motion.
static std::atomic<uint64_t> s_suppress_motion_observe_until_ns{0};
static std::atomic<bool> s_reset_last_phys_motion{false};

static void suppress_programmatic_resize_echoes(uint64_t duration_ns = 750ULL * 1000000ULL)
{
	const uint64_t deadline = SDL_GetTicksNS() + duration_ns;
	uint64_t prev = s_chrome_resize_suppress_until_ns.load(std::memory_order_relaxed);
	while (prev < deadline &&
	       !s_chrome_resize_suppress_until_ns.compare_exchange_weak(
	           prev, deadline, std::memory_order_relaxed)) {}
	resize_pending_wh.store(0, std::memory_order_relaxed);
}

#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
extern bool SDLVideoSetSeamless(int want);

static void sdl3_chrome_set_resolution_locked(bool locked)
{
	s_resolution_locked.store(locked, std::memory_order_relaxed);
	ns_guest_settings_set_live_flag(NS_GS_FLAG_RESOLUTION_LOCKED, locked ? 1 : 0);
	if (locked)
		resize_pending_wh.store(0, std::memory_order_relaxed);
	if (SDL_IsMainThread()) {
		update_window_aspect_ratio_on_main(0, 0);
	} else if (SDL_WasInit(SDL_INIT_VIDEO)) {
		SDL_RunOnMainThread([](void *) {
			update_window_aspect_ratio_on_main(0, 0);
		}, NULL, false);
	}
}

static bool sdl3_chrome_set_seamless(bool enabled)
{
	return SDLVideoSetSeamless(enabled ? 1 : 0);
}

static const NSManagedChromeCallbacks s_managed_chrome_callbacks = {
	ns_rpc_emit_menu_action,
	ns_rpc_emit_close_requested,
	sdl3_chrome_set_resolution_locked,
	sdl3_chrome_set_seamless,
};

static const NSManagedChromeCallbacks s_standalone_seamless_callbacks = {
	NULL,
	NULL,
	NULL,
	sdl3_chrome_set_seamless,
};
#endif

static bool sdl_video_driver_is_wayland()
{
	const char *drv_name = SDL_GetCurrentVideoDriver();
	return drv_name && strcmp(drv_name, "wayland") == 0;
}

#ifdef SHEEPSHAVER
static std::mutex s_console_frame_mutex;
static std::atomic<bool> s_console_frame_requested{false};
static ConsoleFrame s_console_frame;
static uint64_t s_console_frame_generation = 1;
static uint64_t s_console_frame_sequence = 0;
static uint32_t s_console_frame_session = 0;
static int s_console_frame_last_w = 0;
static int s_console_frame_last_h = 0;
static uint64_t s_console_frame_sampled_ns = 0;
static constexpr uint64_t CONSOLE_FRAME_MAX_UNCONSUMED_AGE_NS = 2000ULL * 1000000ULL;

bool console_frame_enabled()
{
	static const bool cached = []() {
		const char *owner = getenv("NS_CONSOLE_OWNER_PID");
		return console_managed() && owner && *owner != '\0';
	}();
	return cached;
}

bool take_console_frame(uint32_t session, ConsoleFrame &frame)
{
	std::lock_guard<std::mutex> lock(s_console_frame_mutex);
	if (session != s_console_frame_session) {
		s_console_frame_session = session;
		s_console_frame = {};
		s_console_frame_last_w = 0;
		s_console_frame_last_h = 0;
		s_console_frame_sampled_ns = 0;
	}
	if (!s_console_frame.bgra.empty()) {
		const uint64_t now_ns = SDL_GetTicksNS();
		if (s_console_frame_sampled_ns == 0 ||
		    now_ns - s_console_frame_sampled_ns > CONSOLE_FRAME_MAX_UNCONSUMED_AGE_NS) {
			// Discard any unconsumed frame left by an abandoned/timed-out request
			// so a later capture cannot observe stale pixels from an earlier phase.
			s_console_frame = {};
			s_console_frame_sampled_ns = 0;
		} else {
			frame = std::move(s_console_frame);
			s_console_frame = {};
			s_console_frame_sampled_ns = 0;
			return true;
		}
	}
	// Arm sampling only while a capture is still waiting; never re-arm on
	// consumption, or the redraw thread pre-stages a stale frame for the next call.
	s_console_frame_requested.store(true, std::memory_order_release);
	return false;
}

static void invalidate_console_frame()
{
	std::lock_guard<std::mutex> lock(s_console_frame_mutex);
	s_console_frame = {};
	s_console_frame_last_w = 0;
	s_console_frame_last_h = 0;
	s_console_frame_sampled_ns = 0;
	++s_console_frame_generation;
	if (s_console_frame_generation == 0)
		s_console_frame_generation = 1;
}

// SDL owns this staging surface and its mode under sdl_update_video_mutex.
// Callers taking the non-ATI indexed-surface path must hold LOCK_PALETTE before
// sdl_update_video_mutex (same order as present_sdl_video()).
static void sample_console_frame_locked()
{
	if (!s_console_frame_requested.load(std::memory_order_relaxed))
		return;

	if (s_ati_native_scanout_active && host_surface && host_surface->pixels) {
		const int w = host_surface->w, h = host_surface->h;
		if (w <= 0 || h <= 0 || w > CONSOLE_FRAME_MAX_DIMENSION ||
		    h > CONSOLE_FRAME_MAX_DIMENSION || w * h > CONSOLE_FRAME_MAX_PIXELS ||
		    host_surface->pitch < w * 4 ||
		    host_surface->format != SDL_PIXELFORMAT_RGBA8888)
			return;

		std::lock_guard<std::mutex> lock(s_console_frame_mutex);
		if (!s_console_frame_requested.load(std::memory_order_relaxed))
			return;
		if (s_console_frame_last_w != 0 &&
		    (s_console_frame_last_w != w || s_console_frame_last_h != h)) {
			++s_console_frame_generation;
			if (s_console_frame_generation == 0)
				s_console_frame_generation = 1;
		}
		s_console_frame_last_w = w;
		s_console_frame_last_h = h;
		s_console_frame_requested.store(false, std::memory_order_relaxed);
		s_console_frame.width = w;
		s_console_frame.height = h;
		s_console_frame.generation = s_console_frame_generation;
		s_console_frame.sequence = ++s_console_frame_sequence;
		s_console_frame_sampled_ns = SDL_GetTicksNS();
		s_console_frame.bgra.resize(static_cast<size_t>(w) * h);
		for (int y = 0; y < h; ++y) {
			const auto *row = reinterpret_cast<const uint32_t *>(
			    static_cast<const uint8_t *>(host_surface->pixels) + y * host_surface->pitch);
			auto *dst = s_console_frame.bgra.data() + static_cast<size_t>(y) * w;
			ati_convert_surface_rgba8888_to_argb8888_row(row, dst, w);
		}
		return;
	}

	if (s_ati_native_scanout_active)
		return;

	SDL_Surface *src = guest_surface ? guest_surface : host_surface;
	if (!src)
		return;
	const int w = src->w, h = src->h;
	if (w <= 0 || h <= 0 || w > CONSOLE_FRAME_MAX_DIMENSION ||
	    h > CONSOLE_FRAME_MAX_DIMENSION || w * h > CONSOLE_FRAME_MAX_PIXELS)
		return;

	std::vector<uint32_t> converted_bgra(static_cast<size_t>(w) * h);
	const int dst_pitch = w * 4;
	bool converted = false;

	if (SDL_ISPIXELFORMAT_INDEXED(src->format)) {
		// SDL3 forbids SDL_BlitSurface() while src is locked; caller holds LOCK_PALETTE
		// and sdl_update_video_mutex.
		SDL_Surface *dst = SDL_CreateSurfaceFrom(
		    w, h, SDL_PIXELFORMAT_ARGB8888, converted_bgra.data(), dst_pitch);
		if (dst) {
			converted = SDL_BlitSurface(src, nullptr, dst, nullptr);
			SDL_DestroySurface(dst);
		}
	} else {
		bool surface_locked = false;
		if (SDL_MUSTLOCK(src)) {
			if (!SDL_LockSurface(src))
				return;
			surface_locked = true;
		}
		if (src->pixels) {
			if (src == host_surface && src->format == SDL_PIXELFORMAT_RGBA8888) {
				// Non-ATI 32bpp guest_surface wraps the_buffer (big-endian 0x00RRGGBB words),
				// which matches SDL_PIXELFORMAT_BGRA8888 on little-endian hosts.
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
				const SDL_PixelFormat raw_fmt = SDL_PIXELFORMAT_ARGB8888;
#else
				const SDL_PixelFormat raw_fmt = SDL_PIXELFORMAT_BGRA8888;
#endif
				converted = SDL_ConvertPixels(w, h, raw_fmt, src->pixels, src->pitch,
				    SDL_PIXELFORMAT_ARGB8888, converted_bgra.data(), dst_pitch);
			} else {
				converted = SDL_ConvertPixels(w, h, src->format, src->pixels, src->pitch,
				    SDL_PIXELFORMAT_ARGB8888, converted_bgra.data(), dst_pitch);
			}
		}
		if (surface_locked)
			SDL_UnlockSurface(src);
	}

	if (!converted)
		return;

	for (uint32_t &px : converted_bgra)
		px |= 0xff000000u;

	std::lock_guard<std::mutex> lock(s_console_frame_mutex);
	if (!s_console_frame_requested.load(std::memory_order_relaxed))
		return;
	if (s_console_frame_last_w != 0 &&
	    (s_console_frame_last_w != w || s_console_frame_last_h != h)) {
		++s_console_frame_generation;
		if (s_console_frame_generation == 0)
			s_console_frame_generation = 1;
	}
	s_console_frame_last_w = w;
	s_console_frame_last_h = h;
	s_console_frame_requested.store(false, std::memory_order_relaxed);
	s_console_frame.width = w;
	s_console_frame.height = h;
	s_console_frame.generation = s_console_frame_generation;
	s_console_frame.sequence = ++s_console_frame_sequence;
	s_console_frame_sampled_ns = SDL_GetTicksNS();
	s_console_frame.bgra = std::move(converted_bgra);
}

static void sample_non_ati_console_frame_if_requested()
{
	if (s_ati_native_scanout_active || !console_frame_enabled() ||
	    !s_console_frame_requested.load(std::memory_order_relaxed) ||
	    !sdl_update_video_mutex)
		return;
	// Acquire LOCK_PALETTE before sdl_update_video_mutex, matching present_sdl_video().
	LOCK_PALETTE;
	SDL_LockMutex(sdl_update_video_mutex);
	if (!s_ati_native_scanout_active)
		sample_console_frame_locked();
	SDL_UnlockMutex(sdl_update_video_mutex);
	UNLOCK_PALETTE;
}
#endif
static void schedule_refresh_present();
static void disable_refresh_driven_present();
template <typename Fn>
static bool run_sdl_main_sync(Fn &&fn);
static void apply_mouse_grab_on_main_thread(bool want, const char *source);
static bool request_mouse_grab_on_main_thread(bool want, const char *source);

static bool SDLCALL on_sdl_event_generated(void *userdata, SDL_Event *event);
static void install_sdl_event_filter();
static void uninstall_sdl_event_filter();
static bool is_fullscreen(SDL_Window *);
static bool dynamic_resize_enabled(void);

// From sys_unix.cpp
extern void SysMountFirstFloppy(void);


/*
 *  SDL surface locking glue
 */

#ifdef ENABLE_VOSF
#define SDL_VIDEO_LOCK_VOSF_SURFACE(SURFACE) do {				\
	if (sdl_window && SDL_GetWindowFlags(sdl_window) & (SDL_WINDOW_FULLSCREEN))	\
		the_host_buffer = (uint8 *)(SURFACE)->pixels;			\
} while (0)
#else
#define SDL_VIDEO_LOCK_VOSF_SURFACE(SURFACE)
#endif

#define SDL_VIDEO_LOCK_SURFACE(SURFACE) do {	\
	if (SDL_MUSTLOCK(SURFACE)) {				\
		SDL_LockSurface(SURFACE);				\
		SDL_VIDEO_LOCK_VOSF_SURFACE(SURFACE);	\
	}											\
} while (0)

#define SDL_VIDEO_UNLOCK_SURFACE(SURFACE) do {	\
	if (SDL_MUSTLOCK(SURFACE))					\
		SDL_UnlockSurface(SURFACE);				\
} while (0)


/*
 *  Framebuffer allocation routines
 */

static void *vm_acquire_framebuffer(uint32 size)
{
#if defined(HAVE_MACH_VM) || defined(HAVE_MMAP_VM) && defined(__aarch64__)
	return vm_acquire_reserved(size);
#else
	// always try to reallocate framebuffer at the same address
	static void *fb = VM_MAP_FAILED;
	if (fb != VM_MAP_FAILED) {
		if (vm_acquire_fixed(fb, size) < 0) {
#ifndef SHEEPSHAVER
			printf("FATAL: Could not reallocate framebuffer at previous address\n");
#endif
			fb = VM_MAP_FAILED;
		}
	}
	if (fb == VM_MAP_FAILED)
		fb = vm_acquire(size, VM_MAP_DEFAULT | VM_MAP_32BIT);
	return fb;
#endif
}

static inline void vm_release_framebuffer(void *fb, uint32 size)
{
#if !(defined(HAVE_MACH_VM) || defined(HAVE_MMAP_VM) && defined(__aarch64__))
	vm_release(fb, size);
#endif
}

static inline int get_customized_color_depth(int default_depth)
{
	int display_color_depth = PrefsFindInt32("displaycolordepth");

	D(bug("Get displaycolordepth %d\n", display_color_depth));

	if(0 == display_color_depth)
		return default_depth;
	else{
		switch (display_color_depth) {
		case 8:
			return VIDEO_DEPTH_8BIT;
		case 15: case 16:
			return VIDEO_DEPTH_16BIT;
		case 24: case 32:
			return VIDEO_DEPTH_32BIT;
		default:
			return default_depth;
		}
	}
}

/*
 *  Windows message handler
 */

#ifdef WIN32
#include <dbt.h>
static WNDPROC sdl_window_proc = NULL;				// Window proc used by SDL

extern void SysMediaArrived(void);
extern void SysMediaRemoved(void);
extern HWND GetMainWindowHandle(void);

static LRESULT CALLBACK windows_message_handler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg) {
	case WM_DEVICECHANGE:
		if (wParam == DBT_DEVICEREMOVECOMPLETE) {
			DEV_BROADCAST_HDR *p = (DEV_BROADCAST_HDR *)lParam;
			if (p->dbch_devicetype == DBT_DEVTYP_VOLUME)
				SysMediaRemoved();
		}
		else if (wParam == DBT_DEVICEARRIVAL) {
			DEV_BROADCAST_HDR *p = (DEV_BROADCAST_HDR *)lParam;
			if (p->dbch_devicetype == DBT_DEVTYP_VOLUME)
				SysMediaArrived();
		}
		return 0;

	default:
		if (sdl_window_proc)
			return CallWindowProc(sdl_window_proc, hwnd, msg, wParam, lParam);
	}

	return DefWindowProc(hwnd, msg, wParam, lParam);
}
#endif


/*
 *  SheepShaver glue
 */

#ifdef SHEEPSHAVER
// Color depth modes type
typedef int video_depth;

// 1, 2, 4 and 8 bit depths use a color palette
static inline bool IsDirectMode(VIDEO_MODE const & mode)
{
	return IsDirectMode(mode.viAppleMode);
}

// Abstract base class representing one (possibly virtual) monitor
// ("monitor" = rectangular display with a contiguous frame buffer)
class monitor_desc {
public:
	monitor_desc(const vector<VIDEO_MODE> &available_modes, video_depth default_depth, uint32 default_id) {}
	virtual ~monitor_desc() {}

	// Get current Mac frame buffer base address
	uint32 get_mac_frame_base(void) const {return screen_base;}

	// Set Mac frame buffer base address (called from switch_to_mode())
	void set_mac_frame_base(uint32 base) {screen_base = base;}

	// Get current video mode
	const VIDEO_MODE &get_current_mode(void) const {return VModes[cur_mode];}

	// Called by the video driver to switch the video mode on this display
	// (must call set_mac_frame_base())
	virtual void switch_to_current_mode(void) = 0;

	// Called by the video driver to set the color palette (in indexed modes)
	virtual void set_palette(uint8 *pal, int num) = 0;
	
	// Called by the video driver to set the gamma table
	virtual void set_gamma(uint8 *gamma, int num) = 0;
};

// Vector of pointers to available monitor descriptions, filled by VideoInit()
static vector<monitor_desc *> VideoMonitors;

// Find Apple mode matching best specified dimensions
static int find_apple_resolution(int xsize, int ysize)
{
	if (xsize == 640 && ysize == 480)
		return APPLE_640x480;
	if (xsize == 800 && ysize == 600)
		return APPLE_800x600;
	if (xsize == 1024 && ysize == 768)
		return APPLE_1024x768;
	if (xsize == 1152 && ysize == 768)
		return APPLE_1152x768;
	if (xsize == 1280 && ysize == 720)
		return APPLE_1280x720;
	if (xsize == 1280 && ysize == 800)
		return APPLE_1280x800;
	if (xsize == 1152 && ysize == 900)
		return APPLE_1152x900;
	if (xsize == 1440 && ysize == 900)
		return APPLE_1440x900;
	if (xsize == 1280 && ysize == 1024)
		return APPLE_1280x1024;
	if (xsize == 1680 && ysize == 1050)
		return APPLE_1680x1050;
	if (xsize == 1600 && ysize == 1200)
		return APPLE_1600x1200;
	if (xsize == 1920 && ysize == 1080)
		return APPLE_1920x1080;
	if (xsize == 1920 && ysize == 1200)
		return APPLE_1920x1200;
	if (xsize == 2560 && ysize == 1440)
		return APPLE_2560x1440;
	if (xsize == 2560 && ysize == 1600)
		return APPLE_2560x1600;
	return APPLE_CUSTOM;
}

// Display error alert
static void ErrorAlert(int error)
{
	ErrorAlert(GetString(error));
}
#endif


/*
 *  monitor_desc subclass for SDL display
 */

class SDL_monitor_desc : public monitor_desc {
public:
	SDL_monitor_desc(const vector<VIDEO_MODE> &available_modes, video_depth default_depth, uint32 default_id) : monitor_desc(available_modes, default_depth, default_id) {}
	~SDL_monitor_desc() {}

	virtual void switch_to_current_mode(void);
	virtual void set_palette(uint8 *pal, int num);
	virtual void set_gamma(uint8 *gamma, int num);

	bool video_open(void);
	void video_close(void);
#ifdef SHEEPSHAVER
	bool try_switch_to_mode(int target_mode, int prior_mode,
	                        int *out_active_mode, bool *out_target_opened);
#endif
};


/*
 *  Utility functions
 */

#ifdef SHEEPSHAVER
// Find palette size for given color depth
static int palette_size(int mode)
{
	switch (mode) {
	case VIDEO_DEPTH_1BIT: return 2;
	case VIDEO_DEPTH_2BIT: return 4;
	case VIDEO_DEPTH_4BIT: return 16;
	case VIDEO_DEPTH_8BIT: return 256;
	case VIDEO_DEPTH_16BIT: return 32;
	case VIDEO_DEPTH_32BIT: return 256;
	default: return 0;
	}
}
#endif

// Map video_mode depth ID to numerical depth value
static int mac_depth_of_video_depth(int video_depth)
{
	int depth = -1;
	switch (video_depth) {
	case VIDEO_DEPTH_1BIT:
		depth = 1;
		break;
	case VIDEO_DEPTH_2BIT:
		depth = 2;
		break;
	case VIDEO_DEPTH_4BIT:
		depth = 4;
		break;
	case VIDEO_DEPTH_8BIT:
		depth = 8;
		break;
	case VIDEO_DEPTH_16BIT:
		depth = 16;
		break;
	case VIDEO_DEPTH_32BIT:
		depth = 32;
		break;
	default:
		abort();
	}
	return depth;
}

// Map video_mode depth ID to SDL screen depth
static int sdl_depth_of_video_depth(int video_depth)
{
	return (video_depth <= VIDEO_DEPTH_8BIT) ? 8 : mac_depth_of_video_depth(video_depth);
}

// Get screen dimensions
static void sdl_display_dimensions(int &width, int &height)
{
	SDL_Rect rect = { 0 };
	SDL_DisplayID displayID = SDL_GetPrimaryDisplay();
	if (displayID) SDL_GetDisplayBounds(displayID, &rect);
	width = rect.w;
	height = rect.h;
}

static inline int sdl_display_width(void)
{
	int width, height;
	sdl_display_dimensions(width, height);
	return width;
}

static inline int sdl_display_height(void)
{
	int width, height;
	sdl_display_dimensions(width, height);
	return height;
}

// Check whether specified mode is available
static bool has_mode(int type, int width, int height, int depth)
{
	// Filter out out-of-bounds resolutions
	if (width > sdl_display_width() || height > sdl_display_height())
		return false;

	// Whatever size it is, beyond what we've checked, we'll scale to/from as appropriate.
	return true;
}

// Add mode to list of supported modes
static void add_mode(int type, int width, int height, int resolution_id, int bytes_per_row, int depth)
{
	// Filter out unsupported modes
	if (!has_mode(type, width, height, depth))
		return;

	// Fill in VideoMode entry
	VIDEO_MODE mode;
#ifdef SHEEPSHAVER
	// Refuse (width, height, depth) pairs that exceed the classic 14-bit PixMap
	// rowBytes pitch limit (0x3fff = 16383, e.g. 4096x32 -> 16384) or the 16 MiB
	// native BAR0 aperture (0x01000000, e.g. 3840x2160x32 -> 33,177,600), while
	// preserving valid lower-depth pairs of the same resolution. Kept literal and
	// pinned by static_assert above so test_video_mode_policy.py can compile
	// find_apple_resolution() + add_mode() standalone.
	if (width <= 0 || height <= 0 || width > 0x7fff || height > 0x7fff ||
	    bytes_per_row <= 0 || bytes_per_row > 0x3fff ||
	    (unsigned long long)bytes_per_row * (unsigned long long)height > 0x01000000ULL)
		return;
	// Legacy callers pass table indices, not viAppleID values (e.g. 0x82
	// means 800x600 there but APPLE_W_640x480 to Display Manager). Resolve
	// every geometry here; catalogue modes have the same IDs in this map.
	resolution_id = find_apple_resolution(width, height);
	mode.viType = type;
#endif
	VIDEO_MODE_X = width;
	VIDEO_MODE_Y = height;
	VIDEO_MODE_RESOLUTION = resolution_id;
	VIDEO_MODE_ROW_BYTES = bytes_per_row;
	VIDEO_MODE_DEPTH = (video_depth)depth;
	VideoModes.push_back(mode);
}

// Set Mac frame layout and base address (uses the_buffer/MacFrameBaseMac)
static void set_mac_frame_buffer(SDL_monitor_desc &monitor, int depth, bool native_byte_order)
{
#if !REAL_ADDRESSING && !DIRECT_ADDRESSING
	int layout = FLAYOUT_DIRECT;
	if (depth == VIDEO_DEPTH_16BIT)
		layout = (screen_depth == 15) ? FLAYOUT_HOST_555 : FLAYOUT_HOST_565;
	else if (depth == VIDEO_DEPTH_32BIT)
		layout = (screen_depth == 24) ? FLAYOUT_HOST_888 : FLAYOUT_DIRECT;
	if (native_byte_order)
		MacFrameLayout = layout;
	else
		MacFrameLayout = FLAYOUT_DIRECT;
	monitor.set_mac_frame_base(MacFrameBaseMac);

	// Set variables used by UAE memory banking
	const VIDEO_MODE &mode = monitor.get_current_mode();
	MacFrameBaseHost = the_buffer;
	MacFrameSize = VIDEO_MODE_ROW_BYTES * VIDEO_MODE_Y;
	InitFrameBufferMapping();
#else
	monitor.set_mac_frame_base(Host2MacAddr(the_buffer));
#endif
	D(bug("monitor.mac_frame_base = %08x\n", monitor.get_mac_frame_base()));
}

static std::mutex s_managed_title_mutex;
static std::string s_managed_title;
static bool s_has_managed_title = false;

// Set window name and class
static void set_window_name(const char *status_suffix = NULL) {
	if (!sdl_window) return;
	// Title precedence: managed RPC title > NS_WINDOW_TITLE (env) > `title` pref > built-in name.
	// Managed title is pushed by the supervisor with live "<Mac Name> — <FrontApp>" updates;
	// standalone launches keep NS_WINDOW_TITLE / pref / built-in behavior unchanged.
	std::string s;
	{
		std::lock_guard<std::mutex> lock(s_managed_title_mutex);
		if (s_has_managed_title)
			s = s_managed_title;
	}
	if (s.empty()) {
		const char *title = getenv("NS_WINDOW_TITLE");
		if (title == NULL || *title == '\0')
			title = PrefsFindString("title");
		s = title ? title : GetString(STR_WINDOW_TITLE);
	}
    if (mouse_grabbed)
    {
        s += GetString(STR_WINDOW_TITLE_GRABBED_PRE);
		int hotkey = PrefsFindInt32("hotkey");
		if ((hotkey & 7) == 0)
			hotkey = 1;
		if (hotkey & 1) s += GetString(STR_WINDOW_TITLE_GRABBED1);
        if (hotkey & 2) s += GetString(STR_WINDOW_TITLE_GRABBED2);
        if (hotkey & 4) s += GetString(STR_WINDOW_TITLE_GRABBED4);
        s += GetString(STR_WINDOW_TITLE_GRABBED_POST);
	}
	if (status_suffix)
		s += status_suffix;
	run_sdl_main_sync([s]() {
		if (sdl_window)
			SDL_SetWindowTitle(sdl_window, s.c_str());
	});
}

bool SDLVideoSetManagedTitle(const char *title)
{
	if (!title)
		return false;
	{
		std::lock_guard<std::mutex> lock(s_managed_title_mutex);
		s_managed_title = title;
		s_has_managed_title = true;
	}
	set_window_name();
	return true;
}

// Migrate preferences items (XXX to be handled in MigratePrefs())
static void migrate_screen_prefs(void)
{
#ifdef SHEEPSHAVER
	// Look-up priorities are: "screen", "screenmodes", "windowmodes".
	if (PrefsFindString("screen"))
		return;

	uint32 window_modes = PrefsFindInt32("windowmodes");
	uint32 screen_modes = PrefsFindInt32("screenmodes");
	int width = 0, height = 0;
	if (screen_modes) {
		static const struct {
			int id;
			int width;
			int height;
		}
		modes[] = {
			{  1,	 640,	 480 },
			{  2,	 800,	 600 },
			{  4,	1024,	 768 },
			{ 64,	1152,	 768 },
			{  8,	1152,	 900 },
			{ 16,	1280,	1024 },
			{ 32,	1600,	1200 },
			{ 0, }
		};
		for (int i = 0; modes[i].id != 0; i++) {
			if (screen_modes & modes[i].id) {
				if (width < modes[i].width && height < modes[i].height) {
					width = modes[i].width;
					height = modes[i].height;
				}
			}
		}
	} else {
		if (window_modes & 1)
			width = 640, height = 480;
		if (window_modes & 2)
			width = 800, height = 600;
	}
	if (width && height) {
		char str[32];
		sprintf(str, "%s/%d/%d", screen_modes ? "dga" : "win", width, height);
		PrefsReplaceString("screen", str);
	}
#endif
}


/*
 *  Display "driver" classes
 */

class driver_base {
public:
	driver_base(SDL_monitor_desc &m);
	~driver_base();

	void init(); // One-time init
	void set_video_mode(int flags, int pitch);
	void adapt_to_video_mode();

	void update_palette(void);
	void suspend(void) {}
	void resume(void) {}
	void toggle_mouse_grab(void);
	void mouse_moved(int x, int y) { HostMouseMoved(x, y); }

	void disable_mouse_accel(void);
	void restore_mouse_accel(void);

	void grab_mouse(void);
	void ungrab_mouse(void);

public:
	SDL_monitor_desc &monitor; // Associated video monitor
	const VIDEO_MODE &mode;    // Video mode handled by the driver

	bool init_ok;	// Initialization succeeded (we can't use exceptions because of -fomit-frame-pointer)
	SDL_Surface *s;	// The surface we draw into
	bool owns_buffer; // true only for vm_acquire_framebuffer(), never for machine BAR0
};

#ifdef ENABLE_VOSF
static void update_display_window_vosf(driver_base *drv);
#endif
static void update_display_static(driver_base *drv);

static driver_base *drv = NULL;	// Pointer to currently used driver object

#ifdef ENABLE_VOSF
# include "video_vosf.h"
#endif

driver_base::driver_base(SDL_monitor_desc &m)
	: monitor(m), mode(m.get_current_mode()), init_ok(false), s(NULL), owns_buffer(false)
{
	the_buffer = NULL;
	the_buffer_copy = NULL;
}

static void delete_sdl_video_surfaces()
{
	for (SDL_Surface *old : s_ati_retired_surfaces)
		SDL_DestroySurface(old);
	s_ati_retired_surfaces.clear();

	L5TeardownBundle bundle{};
	bundle.cursor_tex = sdl_cursor_texture;
	bundle.plain_tex = sdl_texture;
	bundle.was_l5 = s_l5_iosurface_active;
	bundle.slots[0] = s_l5_slots[0];
	bundle.slots[1] = s_l5_slots[1];
	sdl_cursor_texture = NULL;
	sdl_texture = NULL;
	s_l5_iosurface_active = false;
	s_l5_active_slot = 0;
	s_l5_slots[0] = {};
	s_l5_slots[1] = {};
#ifdef SHEEPSHAVER
	s_last_backlight_texture = NULL;
	s_last_backlight_cursor_texture = NULL;
#endif
	if (bundle.cursor_tex || bundle.plain_tex || bundle.was_l5 ||
	    bundle.slots[0].pixel_buffer || bundle.slots[1].pixel_buffer) {
		if (!run_sdl_main_sync([&bundle]() {
			l5_destroy_bundle_inline(&bundle);
		})) {
			L5TeardownBundle *async_bundle = new L5TeardownBundle(bundle);
			if (!SDL_RunOnMainThread(l5_destroy_bundle_on_main, async_bundle, false)) {
				// Main-thread dispatch is unavailable only when SDL is tearing down or already
				// exited; keep SDL_DestroyTexture strictly before CVPixelBufferRelease.
				l5_destroy_bundle_inline(async_bundle);
				delete async_bundle;
			}
		}
	}
	
	if (host_surface) {
		if (host_surface == guest_surface) {
			guest_surface = NULL;
		}
		
		SDL_DestroySurface(host_surface);
		host_surface = NULL;
	}
	
	if (guest_surface) {
		SDL_DestroySurface(guest_surface);
		guest_surface = NULL;
	}
}

// Destroy the renderer + window. MUST run on the main thread: SDL_DestroyWindow
// reaches -[NSWindow _doOrderWindow:] via Cocoa_HideWindow, and macOS 26 hard-asserts
// "Must only be used from the main thread" -- an EXC_BREAKPOINT that kills the process
// outright rather than misbehaving quietly.
//
// OBSERVED, not theorised: a user's VM died unattended after ~31 minutes with exactly
// this stack (delete_sdl_video_window -> SDL_DestroyWindow -> SDL_HideWindow ->
// Cocoa_HideWindow -> NSWindow -> WindowManagement), from a non-main thread. The caller
// is the video MODE-CHANGE path below, which recreates the window when the guest changes
// resolution or window flags, and that runs on the emulation thread.
//
// TWO constraints make the obvious implementations wrong:
//
//   wait_complete=TRUE would deadlock. The main thread parks in idle_wait() whenever the
//   guest goes idle (see shared/Unix/timer_unix.cpp), where it is NOT servicing SDL's
//   main-thread callback queue. A blocking dispatch from the redraw thread would wait on
//   a thread that is asleep -- trading a crash for a hang.
//
//   wait_complete=FALSE with the globals nulled inside the callback would corrupt state.
//   The caller RECREATES the window immediately, so a late callback would null the
//   pointer to the NEW window.
//
// So: take ownership of the pointers synchronously on the calling thread (the globals are
// clear the moment this returns, and the caller may safely recreate), then hand the
// orphaned objects to the main thread to destroy asynchronously. Two ordered dispatches
// keep renderer-before-window; SDL runs queued callbacks in order, and on the main thread
// it runs them inline, so this is correct from either side.
static void destroy_renderer_on_main(void *renderer)
{
	if (renderer)
		SDL_DestroyRenderer((SDL_Renderer *)renderer);
}

static void destroy_window_on_main(void *window)
{
	if (window) {
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
		ns_macosx_seamless_status_item_set(NULL, false, NULL, NULL);
		ns_restore_window_opaque((SDL_Window *)window);
		if (native_sdl3_chrome_enabled())
			ns_macosx_remove_managed_chrome((SDL_Window *)window);
#endif
		SDL_DestroyWindow((SDL_Window *)window);
	}
}

// Window/renderer creation and teardown run synchronously on thread 0 via
// run_sdl_main_sync() / delete_sdl_video_window() because AppKit/Cocoa
// asserts main-thread ownership of NSWindow operations (#1129, #3812).

static void delete_sdl_video_window()
{
	// Invalidate queued refresh callbacks before any renderer/window global is
	// destroyed. A callback already executing is on the renderer-owning thread,
	// so it cannot overlap this teardown on that same thread.
	disable_refresh_driven_present();

	SDL_Renderer *orphan_renderer = sdl_renderer;
	SDL_Window   *orphan_window   = sdl_window;
	sdl_renderer = NULL;
	sdl_window   = NULL;
#if defined(SHEEPSHAVER) && defined(SDL_PLATFORM_MACOS)
	s_seamless_last_mouse_ignore = -1;
	s_seamless_mouse_ignored.store(false, std::memory_order_release);
	s_seamless_last_ok = false;
	s_seamless_in_fullscreen.store(false, std::memory_order_release);
	s_seamless_hover_poll_pending.store(false, std::memory_order_release);
	seamless_reveal_reset_on_main(false);
#endif

	// Renderer first: it holds resources belonging to the window.
	if (orphan_renderer &&
	    !SDL_RunOnMainThread(destroy_renderer_on_main, orphan_renderer, false)) {
		fprintf(stderr, "[VIDEO] SDL_RunOnMainThread failed for renderer teardown (%s); "
		        "destroying inline\n", SDL_GetError());
		destroy_renderer_on_main(orphan_renderer);
	}
	if (orphan_window &&
	    !SDL_RunOnMainThread(destroy_window_on_main, orphan_window, false)) {
		// The dispatch itself failed (SDL not initialised / main thread gone). Doing it
		// inline may trip the same assertion, but leaking a window per mode change is a
		// guaranteed defect, so prefer the attempt and SAY SO rather than fail silently.
		fprintf(stderr, "[VIDEO] SDL_RunOnMainThread failed for window teardown (%s); "
		        "destroying inline\n", SDL_GetError());
		destroy_window_on_main(orphan_window);
	}
}

static void shutdown_sdl_video()
{
	disable_refresh_driven_present();
	delete_sdl_video_surfaces();
#ifdef SHEEPSHAVER
	if (console_frame_enabled())
		invalidate_console_frame();
#endif
	delete_sdl_video_window();
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	if (SDL_IsMainThread()) {
		ns_macosx_seamless_status_item_set(NULL, false, NULL, NULL);
		if (native_sdl3_chrome_enabled())
			ns_macosx_remove_managed_chrome(NULL);
	} else {
		SDL_RunOnMainThread([](void *) {
			ns_macosx_seamless_status_item_set(NULL, false, NULL, NULL);
			if (native_sdl3_chrome_enabled())
				ns_macosx_remove_managed_chrome(NULL);
		}, NULL, false);
	}
#endif
}

#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
static void seamless_status_item_sync_on_main(bool visible)
{
	if (!visible || !sdl_window) {
		ns_macosx_seamless_status_item_set(NULL, false, NULL, NULL);
		return;
	}
	std::string title;
	{
		std::lock_guard<std::mutex> lock(s_managed_title_mutex);
		if (s_has_managed_title)
			title = s_managed_title;
	}
	const char *name = !title.empty() ? title.c_str() : SDL_GetWindowTitle(sdl_window);
	const NSManagedChromeCallbacks *cb = native_sdl3_chrome_enabled()
	    ? &s_managed_chrome_callbacks
	    : &s_standalone_seamless_callbacks;
	ns_macosx_seamless_status_item_set(sdl_window, true,
	                                   (name && name[0]) ? name : "SheepStation Machine", cb);
}
#endif

static bool set_window_content_size_on_main(SDL_Window *window, int w, int h)
{
	if (!window || w <= 0 || h <= 0)
		return false;
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	if (ns_macosx_has_managed_chrome(window))
		return ns_macosx_set_window_content_size(window, w, h);
#endif
	return SDL_SetWindowSize(window, w, h);
}

#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
static void ensure_managed_chrome_installed_on_main(SDL_Window *window)
{
	if (!window || !native_sdl3_chrome_enabled() ||
	    !s_native_window_visible.load(std::memory_order_acquire))
		return;
	if (s_seamless_enabled && !is_fullscreen(window))
		return;
	int cw = 0, ch = 0;
	SDL_GetWindowSize(window, &cw, &ch);
	suppress_programmatic_resize_echoes();
	ns_macosx_install_managed_chrome(window, &s_managed_chrome_callbacks);
	// Attaching an NSToolbar can briefly adjust AppKit layout geometry; restore
	// exact guest content dimensions so Mac OS 9 sees zero coordinate shift.
	if (cw > 0 && ch > 0 && !is_fullscreen(window)) {
		int after_w = 0, after_h = 0;
		SDL_GetWindowSize(window, &after_w, &after_h);
		if (after_w != cw || after_h != ch) {
			set_window_content_size_on_main(window, cw, ch);
			SDL_SyncWindow(window);
		}
	}
	std::string cached_json;
	{
		std::lock_guard<std::mutex> lock(s_chrome_json_mutex);
		cached_json = s_latest_chrome_json;
	}
	if (!cached_json.empty())
		ns_macosx_update_managed_chrome(cached_json.c_str());
	ns_macosx_chrome_set_resolution_locked(s_resolution_locked.load(std::memory_order_relaxed));
	ns_macosx_chrome_set_cpu_percent(ns_process_cpu_percent());
	ns_macosx_chrome_set_fullscreen(is_fullscreen(window));
	// Authoritative engine seamless state always overrides stale cached chrome JSON.
	ns_macosx_chrome_set_seamless(s_seamless_enabled.load(std::memory_order_acquire));
}
#endif

static float get_mag_rate()
{
	const char *s = PrefsFindString("mag_rate");
	float m;
	if (s == NULL || sscanf(s, "%f", &m) != 1) return 1;
	return m < 1 ? 1 : m > 4 ? 4 : m;
}

static bool apply_logical_presentation(int width, int height)
{
	// SDL integer presentation never shrinks below 1x. On small windows it
	// crops the menu bar and leaves those guest coordinates unreachable.
	// Use output pixels (not points) so Retina still gets integer multiples.
	int output_width = 0, output_height = 0;
	const bool integer = PrefsFindBool("scale_integer") &&
		SDL_GetRenderOutputSize(sdl_renderer, &output_width, &output_height) &&
		output_width >= width && output_height >= height;
	if (SDL_SetRenderLogicalPresentation(sdl_renderer, width, height,
		integer ? SDL_LOGICAL_PRESENTATION_INTEGER_SCALE : SDL_LOGICAL_PRESENTATION_LETTERBOX))
		return true;

	fprintf(stderr, "ERROR: Unable to set SDL renderer's logical size (to %dx%d): %s\n",
	        width, height, SDL_GetError());
	return false;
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
static void current_guest_dimensions(int *out_w, int *out_h)
{
	int w = s_ati_guest_width.load(std::memory_order_acquire);
	int h = s_ati_guest_height.load(std::memory_order_acquire);
	if (w <= 0 || h <= 0) {
		w = s_ati_host_width.load(std::memory_order_acquire);
		h = s_ati_host_height.load(std::memory_order_acquire);
	}
	if ((w <= 0 || h <= 0) && drv) {
		const VIDEO_MODE &mode = drv->mode;
		w = VIDEO_MODE_X;
		h = VIDEO_MODE_Y;
	}
	if ((w <= 0 || h <= 0) && host_surface) {
		w = host_surface->w;
		h = host_surface->h;
	}
	*out_w = w;
	*out_h = h;
}

static void update_window_aspect_ratio_on_main(int guest_w, int guest_h)
{
	if (!SDL_IsMainThread() || !sdl_window)
		return;
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	const bool seamless_on = s_seamless_enabled.load(std::memory_order_acquire);
#else
	const bool seamless_on = false;
#endif
	const bool fs = is_fullscreen(sdl_window) ||
	                ((SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_FULLSCREEN) != 0);
	const bool res_locked = s_resolution_locked.load(std::memory_order_relaxed);
#ifdef SHEEPSHAVER
	const bool dyn_resize = dynamic_resize_enabled();
	const bool keeps_host = VideoDisplayResizeKeepsHostWindow();
	const bool lock_aspect = NSDisplayShouldLockAspect(
		fs, seamless_on, res_locked, dyn_resize, keeps_host);
#else
	const bool lock_aspect = !fs && !seamless_on && (res_locked || !dynamic_resize_enabled());
#endif
	if (guest_w <= 0 || guest_h <= 0)
		current_guest_dimensions(&guest_w, &guest_h);
	if (lock_aspect && guest_w > 0 && guest_h > 0) {
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
		// Manual tickets preserve the user's frame. SDL enforces a new
		// ratio immediately (900x800 becomes 900x675 for 4:3). Constrain
		// the next Cocoa drag without resizing this window on guest End.
		if (keeps_host && native_sdl3_chrome_enabled()) {
			SDL_SetWindowAspectRatio(sdl_window, 0.0f, 0.0f);
			ns_macosx_set_window_aspect(sdl_window, guest_w, guest_h);
			return;
		}
#endif
		const float aspect = static_cast<float>(guest_w) / static_cast<float>(guest_h);
		SDL_SetWindowAspectRatio(sdl_window, aspect, aspect);
	} else {
		SDL_SetWindowAspectRatio(sdl_window, 0.0f, 0.0f);
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
		// SDL 3.4.14 clears its own limits but sends a 0:0 content ratio
		// to Cocoa. Clear the native constraint before the next transition.
		ns_macosx_set_window_aspect(sdl_window, 0, 0);
#endif
	}
}

static SDL_Surface *init_sdl_video(int width, int height, int depth, Uint32 flags, int pitch)
{
    if (guest_surface) {
        delete_sdl_video_surfaces();
    }
    
	int window_width = width;
	int window_height = height;
	Uint32 window_flags = SDL_WINDOW_HIGH_PIXEL_DENSITY;
	const int window_flags_to_monitor = SDL_WINDOW_FULLSCREEN;
	
	if (flags & SDL_WINDOW_FULLSCREEN) {
		window_flags |= SDL_WINDOW_FULLSCREEN;
		window_width = sdl_display_width();
		window_height = sdl_display_height();
	} else {
		// The renderer's logical presentation keeps the guest resolution and
		// aspect ratio fixed while SDL scales the host window around it.
		window_flags |= SDL_WINDOW_RESIZABLE;
	}
	if (!s_native_window_visible.load(std::memory_order_acquire))
		window_flags |= SDL_WINDOW_HIDDEN;

	float mag_rate = get_mag_rate();
	const bool want_metal =
#ifdef SDL_PLATFORM_MACOS
	    MetalIsAvailable();
#else
	    false;
#endif
	const char *pref_render_driver = PrefsFindString("sdlrender");
	const std::string render_driver_str = pref_render_driver ? pref_render_driver : "";
	const bool sdl_vsync = PrefsFindBool("sdl_vsync");
	const bool scale_nearest = PrefsFindBool("scale_nearest");
	bool setup_ok = false;
	SDL_PixelFormat texture_format = SDL_PIXELFORMAT_UNKNOWN;

	if (!run_sdl_main_sync([&]() {
		if (sdl_window) {
			int old_window_width, old_window_height, old_window_flags;
			SDL_GetWindowSize(sdl_window, &old_window_width, &old_window_height);
			old_window_flags = SDL_GetWindowFlags(sdl_window);
#ifdef SHEEPSHAVER
			// Manual picks in the managed SDL3 Console fit the guest inside the
			// existing host window via apply_logical_presentation() and update
			// Cocoa drag aspect without resizing or recentering sdl_window.
			// Bound: managed SDL3 chrome only while VideoDisplayResizeKeepsHostWindow()
			// holds for that manual ticket; fullscreen transitions and non-manual
			// size changes still recreate.
			const bool keep_host_window =
			    native_sdl3_chrome_enabled() && VideoDisplayResizeKeepsHostWindow();
#else
			const bool keep_host_window = false;
#endif
			if (ns_should_recreate_sdl_window(
			        old_window_width, old_window_height,
			        window_width, window_height,
			        static_cast<unsigned>(old_window_flags & window_flags_to_monitor),
			        static_cast<unsigned>(window_flags & window_flags_to_monitor),
			        keep_host_window))
			{
				delete_sdl_video_window();
			}
		}

		Uint32 effective_flags = window_flags;
		if (want_metal)
			effective_flags |= SDL_WINDOW_METAL;

		if (!sdl_window) {
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
			if (s_seamless_enabled && !(effective_flags & SDL_WINDOW_FULLSCREEN)) {
				effective_flags &= ~SDL_WINDOW_RESIZABLE;
				effective_flags |= SDL_WINDOW_BORDERLESS | SDL_WINDOW_TRANSPARENT;
				SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
			}
#endif
#ifdef VIDEO_CHROMAKEY
			if (display_type == DISPLAY_CHROMAKEY) {
				// A chroma-key window is a borderless overlay, not an ordinary
				// user-sized emulator window.
				effective_flags &= ~SDL_WINDOW_RESIZABLE;
				effective_flags |= SDL_WINDOW_BORDERLESS | SDL_WINDOW_TRANSPARENT;
				SDL_SetHint("SDL_MOUSE_FOCUS_CLICKTHROUGH", "1");
			}
#endif
			sdl_window = SDL_CreateWindow(
				"",
				mag_rate * window_width,
				mag_rate * window_height,
				effective_flags);
			if (!sdl_window)
				return;
			SDL_SyncWindow(sdl_window); // needed for fullscreen
			set_window_name();
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
			const bool created_fs = (effective_flags & SDL_WINDOW_FULLSCREEN) != 0;
			s_seamless_in_fullscreen.store(created_fs, std::memory_order_release);
			if (s_seamless_enabled && !created_fs) {
				make_window_transparent(sdl_window);
				seamless_status_item_sync_on_main(true);
			} else {
				ensure_managed_chrome_installed_on_main(sdl_window);
			}
#endif
			{
				// #1849: SDL's view of the window just created (bounded: mode changes
				// recreate it). SDL flags are not an on-screen observation.
				static int s_window_created_reports = 0;
				if (s_window_created_reports < 4) {
					s_window_created_reports++;
					const SDL_WindowFlags wf = SDL_GetWindowFlags(sdl_window);
					fprintf(stderr, "[WINDOW] created #%d sdl_hidden=%d sdl_minimized=%d sdl_occluded=%d "
					        "requested_visible=%d size=%dx%d (SDL flags, not an on-screen observation)\n",
					        s_window_created_reports, (wf & SDL_WINDOW_HIDDEN) ? 1 : 0,
					        (wf & SDL_WINDOW_MINIMIZED) ? 1 : 0, (wf & SDL_WINDOW_OCCLUDED) ? 1 : 0,
					        s_native_window_visible.load(std::memory_order_acquire) ? 1 : 0,
					        window_width, window_height);
				}
			}
			if (!s_native_window_visible.load(std::memory_order_acquire)) {
				const bool hidden = (SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_HIDDEN) != 0;
				// The SiliconSheep smoke specs match the Console wording verbatim; keep it.
				if (s_native_hidden_by_request.load(std::memory_order_acquire))
					fprintf(stderr, "[VIDEO] native window created %s (NS_SDL_HIDE_WINDOW=1)\n",
					        hidden ? "hidden" : "VISIBLE (unexpected)");
				else
					fprintf(stderr, "[VIDEO] SiliconSheep native fallback created %s\n",
					        hidden ? "hidden" : "VISIBLE (unexpected)");
			}
		}

		// Ensure our SDL event filter is installed (idempotent; normally already
		// armed in VideoInit() before window creation so no startup host events slip in).
		install_sdl_event_filter();

		if (!sdl_renderer) {
			// "auto" is the documented spelling for "no preference" (prefs_unix.cpp's
			// sdlrender help text), but SDL3 has no render driver of that name, so
			// passing it through verbatim made SDL_CreateRenderer fail outright.
#ifdef WIN32
			const char *const default_render_driver = "software";
#elif defined(SDL_PLATFORM_MACOS)
			const char *const default_render_driver = effective_flags & SDL_WINDOW_METAL ? "metal" : "opengl";
#else
			const char *const default_render_driver = "opengl";
#endif
			// "auto" (any case) is the documented spelling for "no preference"
			// (prefs_unix.cpp's sdlrender help text), but SDL3 has no render driver
			// of that name, so passing it through verbatim made SDL_CreateRenderer
			// fail outright.
			const bool custom_render_driver = !render_driver_str.empty() &&
				SDL_strcasecmp(render_driver_str.c_str(), "auto") != 0;
			SDL_SetHint(SDL_HINT_RENDER_DRIVER,
			            custom_render_driver ? render_driver_str.c_str() : default_render_driver);

			if (sdl_vsync) {
				SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");
			}

			sdl_renderer = SDL_CreateRenderer(sdl_window, NULL);
			// A misspelt or unavailable sdlrender pref used to leave the guest with
			// no renderer and no message. Retry exactly once with the platform
			// default (unless that is what just failed); a failure of the default
			// itself is reported and returned as before. Same design as asvitkine's
			// fallback in BasiliskII/src/SDL/video_sdl3.cpp, kanjitalk755/macemu
			// 052ed9c02f; own code (upstream resets the hint instead).
			if (!sdl_renderer && custom_render_driver &&
			    SDL_strcasecmp(render_driver_str.c_str(), default_render_driver) != 0) {
				fprintf(stderr, "[VIDEO] sdlrender \"%s\" failed (%s); retrying with \"%s\"\n",
				        render_driver_str.c_str(), SDL_GetError(), default_render_driver);
				SDL_SetHint(SDL_HINT_RENDER_DRIVER, default_render_driver);
				sdl_renderer = SDL_CreateRenderer(sdl_window, NULL);
			}
			if (!sdl_renderer) {
				fprintf(stderr, "[VIDEO] SDL_CreateRenderer failed: %s\n", SDL_GetError());
				return;
			}
			sdl_renderer_thread_id = SDL_ThreadID();

			printf("Using SDL_Renderer driver: %s\n", SDL_GetRendererName(sdl_renderer));
		}

		if (!sdl_update_video_mutex) {
			sdl_update_video_mutex = SDL_CreateMutex();
		}

		l5_init_from_env();
		SDL_assert(sdl_texture == NULL);
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
		const bool seamless_windowed = s_seamless_enabled && !is_fullscreen(sdl_window);
		const bool allow_l5_iosurface = !s_seamless_enabled;
#else
		const bool seamless_windowed = false;
		const bool allow_l5_iosurface = true;
#endif
		if (allow_l5_iosurface &&
		    l5_create_double_buffer_slots(sdl_renderer, width, height, scale_nearest, s_l5_slots)) {
			s_l5_iosurface_active = true;
			s_l5_active_slot = 0;
			sdl_texture = s_l5_slots[0].texture;
		} else {
			s_l5_iosurface_active = false;
			s_l5_active_slot = 0;
			sdl_texture = SDL_CreateTexture(sdl_renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, width, height);
			if (!sdl_texture)
				return;
			SDL_SetTextureBlendMode(sdl_texture, seamless_windowed ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
		}
		s_l5_metrics_mode_iosurface.store(s_l5_iosurface_active, std::memory_order_release);
		if ((s_l5_metrics_enabled.load(std::memory_order_acquire) ||
		     s_l5_iosurface_requested.load(std::memory_order_acquire)) &&
		    !s_l5_mode_printed.exchange(true, std::memory_order_acq_rel)) {
			fprintf(stderr, "[L5-FRAME-MODE] mode=%s requested=%d\n",
			        s_l5_iosurface_active ? "iosurface" : "sdl_lock",
			        s_l5_iosurface_requested.load(std::memory_order_acquire) ? 1 : 0);
		}
		sdl_cursor_texture = SDL_CreateTexture(sdl_renderer, SDL_PIXELFORMAT_ARGB8888,
		                                      SDL_TEXTUREACCESS_STREAMING,
		                                      NS_HW_CURSOR_MAX_DIM, NS_HW_CURSOR_MAX_DIM);
		if (!sdl_cursor_texture)
			return;
		SDL_SetTextureBlendMode(sdl_cursor_texture, SDL_BLENDMODE_BLEND);

		SDL_PropertiesID props = SDL_GetTextureProperties(sdl_texture);
		texture_format = (SDL_PixelFormat)SDL_GetNumberProperty(props, SDL_PROP_TEXTURE_FORMAT_NUMBER, 0);

		if (!apply_logical_presentation(width, height))
			return;
		if (scale_nearest && !s_l5_iosurface_active)
			SDL_SetTextureScaleMode(sdl_texture, SDL_SCALEMODE_NEAREST);
		if (sdl_update_video_mutex)
			SDL_LockMutex(sdl_update_video_mutex);
		s_last_presented_gamma_gen = 0;
		if (sdl_update_video_mutex)
			SDL_UnlockMutex(sdl_update_video_mutex);
#ifdef SHEEPSHAVER
		{
			const bool fs_now = is_fullscreen(sdl_window) ||
			                    ((effective_flags & SDL_WINDOW_FULLSCREEN) != 0);
			NSDisplayFullscreenNoteGuestMode(&s_fullscreen_mode_sync, fs_now, width, height);
		}
#endif
		update_window_aspect_ratio_on_main(width, height);

		setup_ok = true;
	}) || !setup_ok) {
		shutdown_sdl_video();
		return NULL;
	}

    sdl_update_video_rect.x = 0;
    sdl_update_video_rect.y = 0;
    sdl_update_video_rect.w = 0;
    sdl_update_video_rect.h = 0;

	SDL_assert(guest_surface == NULL);
	SDL_assert(host_surface == NULL);
    switch (depth) {
		case VIDEO_DEPTH_1BIT:
		case VIDEO_DEPTH_2BIT:
		case VIDEO_DEPTH_4BIT:
            guest_surface = SDL_CreateSurface(width, height, SDL_GetPixelFormatForMasks(8, 0, 0, 0, 0));
            break;
		case VIDEO_DEPTH_8BIT:
#ifdef ENABLE_VOSF
			guest_surface = SDL_CreateSurface(width, height, SDL_GetPixelFormatForMasks(8, 0, 0, 0, 0));
#else
			guest_surface = s_native_bar0_staging
				? SDL_CreateSurface(width, height,
				    SDL_GetPixelFormatForMasks(8, 0, 0, 0, 0))
				: SDL_CreateSurfaceFrom(width, height,
				    SDL_GetPixelFormatForMasks(8, 0, 0, 0, 0),
				    the_buffer, pitch);
#endif
			break;
		case VIDEO_DEPTH_16BIT:
			guest_surface = SDL_CreateSurface(width, height, SDL_GetPixelFormatForMasks(16, 0xf800, 0x07e0, 0x001f, 0));
			break;
		case VIDEO_DEPTH_32BIT:
#ifdef ENABLE_VOSF
			guest_surface = SDL_CreateSurface(width, height, SDL_GetPixelFormatForMasks(32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000));
#else
			guest_surface = s_native_bar0_staging
				? SDL_CreateSurface(width, height,
				    SDL_GetPixelFormatForMasks(32, 0xff000000,
				        0x00ff0000, 0x0000ff00, 0x000000ff))
				: SDL_CreateSurfaceFrom(width, height,
				    SDL_GetPixelFormatForMasks(32, 0xff000000,
				        0x00ff0000, 0x0000ff00, 0x000000ff),
				    the_buffer, pitch);
#endif
			host_surface = guest_surface;
			break;
        default:
            printf("WARNING: An unsupported depth of %d was used\n", depth);
            break;
    }
    if (!guest_surface) {
        shutdown_sdl_video();
        return NULL;
    }

    if (!host_surface) {
        host_surface = SDL_CreateSurface(width, height, texture_format);
        if (!host_surface) {
        	printf("ERROR: Unable to create host SDL_surface: %s\n", SDL_GetError());
            shutdown_sdl_video();
            return NULL;
        }
    }

    return guest_surface;
}

// #328 round-3 debug: present_sdl_video() is invoked EXCLUSIVELY from VideoVBL()
// (see the NATIVE_VIDEO_VBL native-op dispatch, sheepshaver_glue.cpp:12067) --
// i.e. only when the GUEST's own video driver issues that native call as part
// of its VBL service routine. video_refresh_window_static()/do_video_refresh()
// (the bridge's call site, and the redraw-thread loop generally) never calls
// this function directly -- it only accumulates a dirty rect via
// update_sdl_video(). So if the guest's driver never reaches that native-op
// (e.g. it is running the COFB heap-fallback driver, not our video.cpp ndrv
// that the op is wired into), this counter stays at 0 for the entire boot
// regardless of how much dirty-rect bookkeeping happens elsewhere. Read (not
// reset) by the [BRIDGE] diagnostic below.
static uint64_t s_present_sdl_video_calls = 0;

/* #2660: fit the visible standalone window to a followed ATI mode. Runs on
 * the main thread (Cocoa window calls are main-thread-only, see
 * delete_sdl_video_window) and re-reads the published extent there, so a
 * stale queued callback simply applies the newest size. A hidden window
 * (SiliconSheep's Console owns presentation), fullscreen or maximised window
 * is left alone: the user, not the guest, chose that frame. */
// Main-thread fits generate the same SDL resize event as a physical drag.
// Consume only their matching echo; otherwise it could replace a newer user
// request that arrived while the native Display Manager transaction yielded.
static NSNativeWindowFitEcho s_ati_window_fit_echo;

static void ati_fit_window_to_staging_on_main(void *)
{
	const int w = s_ati_host_width.load(std::memory_order_acquire);
	const int h = s_ati_host_height.load(std::memory_order_acquire);
	if (!sdl_window || w <= 0 || h <= 0)
		return;
	const SDL_WindowFlags wf = SDL_GetWindowFlags(sdl_window);
	const bool fs_now = is_fullscreen(sdl_window) || ((wf & SDL_WINDOW_FULLSCREEN) != 0);
#ifdef SHEEPSHAVER
	{
		const int gw = s_ati_guest_width.load(std::memory_order_acquire);
		const int gh = s_ati_guest_height.load(std::memory_order_acquire);
		NSDisplayFullscreenNoteGuestMode(&s_fullscreen_mode_sync, fs_now,
		                                 gw > 0 ? gw : w, gh > 0 ? gh : h);
	}
#endif
	update_window_aspect_ratio_on_main(0, 0);
	if (wf & (SDL_WINDOW_HIDDEN | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED))
		return;
#ifdef SHEEPSHAVER
	/* The managed SDL3 Console is this visible window, not a hidden one. When the user picked a
	 * size from "Choose another size", the guest mode fits inside the window they already have
	 * (the documented manual-pick contract); only nearest-fit and guest-initiated changes may
	 * resize it. Bound: managed Console only, and only for that manual ticket, so standalone
	 * window following is unchanged. */
	if (native_sdl3_chrome_enabled() && VideoDisplayResizeKeepsHostWindow())
		return;
#endif
	const float m = get_mag_rate();
	const int wanted_w=(int)(m*w), wanted_h=(int)(m*h);
	int current_w=0,current_h=0;
	SDL_GetWindowSize(sdl_window,&current_w,&current_h);
	if(current_w==wanted_w && current_h==wanted_h) return;
	s_ati_window_fit_echo.record_fit([&](int &actual_w, int &actual_h, uint64_t &started) {
		started = SDL_GetTicksNS();
		if(set_window_content_size_on_main(sdl_window,wanted_w,wanted_h)) {
			// Cocoa can clamp the request. Tag the actual result, not an extent
			// that will never emit an event and might match a later real drag.
			SDL_GetWindowSize(sdl_window,&actual_w,&actual_h);
		}
	});
}

/* #2660: bring renderer-owned objects in line with a staging surface that the
 * ATI tick resized to follow the guest mode. Called by present_sdl_video() on
 * the renderer thread with sdl_update_video_mutex held, which is the only
 * thread allowed to touch sdl_texture and the logical presentation. Also frees
 * surfaces the tick retired (see s_ati_retired_surfaces). Returns true when
 * the whole frame must be re-uploaded because the texture was replaced. */
static bool ati_follow_staging_on_renderer_locked(void)
{
	for (SDL_Surface *old : s_ati_retired_surfaces)
		SDL_DestroySurface(old);
	s_ati_retired_surfaces.clear();
	if ((!s_ati_native_scanout_active && !s_ati_texture_resync_needed) ||
	    !host_surface || !sdl_texture || !sdl_renderer)
		return false;
	float texture_w = 0, texture_h = 0;
	if (!SDL_GetTextureSize(sdl_texture, &texture_w, &texture_h))
		return false;
	if ((int)texture_w == host_surface->w && (int)texture_h == host_surface->h) {
		s_ati_texture_resync_needed = false;
		return false;
	}
	const bool scale_nearest = PrefsFindBool("scale_nearest");
#if defined(__APPLE__) && defined(SDL_PLATFORM_MACOS)
	if (s_l5_iosurface_active) {
		L5FrameSlot next_slots[2] = {};
		if (!l5_create_double_buffer_slots(sdl_renderer, host_surface->w, host_surface->h,
		                                   scale_nearest, next_slots)) {
			fprintf(stderr, "[ATI-MODE] texture resize to %dx%d failed: %s\n",
			        host_surface->w, host_surface->h, SDL_GetError());
			return false;
		}
		l5_destroy_slot_resources(s_l5_slots[0]);
		l5_destroy_slot_resources(s_l5_slots[1]);
		s_l5_slots[0] = next_slots[0];
		s_l5_slots[1] = next_slots[1];
		s_l5_active_slot = 0;
		sdl_texture = s_l5_slots[0].texture;
	} else
#endif
	{
		SDL_Texture *replacement = SDL_CreateTexture(sdl_renderer, SDL_PIXELFORMAT_ARGB8888,
			SDL_TEXTUREACCESS_STREAMING, host_surface->w, host_surface->h);
		if (!replacement) {
			/* Keep the old texture. This frame's upload then fails and the next
			 * present retries the resize, so a transient allocation failure costs
			 * frames rather than leaving a renderer bound to a freed object. */
			fprintf(stderr, "[ATI-MODE] texture resize to %dx%d failed: %s\n",
			        host_surface->w, host_surface->h, SDL_GetError());
			return false;
		}
		SDL_SetTextureBlendMode(replacement,
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
			(s_seamless_enabled && !is_fullscreen(sdl_window)) ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE
#else
			SDL_BLENDMODE_NONE
#endif
		);
		if (scale_nearest)
			SDL_SetTextureScaleMode(replacement, SDL_SCALEMODE_NEAREST);
		SDL_DestroyTexture(sdl_texture);
		sdl_texture = replacement;
	}
	s_ati_texture_resync_needed = false;
	apply_logical_presentation(host_surface->w, host_surface->h);
	SDL_RunOnMainThread(ati_fit_window_to_staging_on_main, NULL, false);
	fprintf(stderr, "[ATI-MODE] renderer follows staging: texture %dx%d -> %dx%d\n",
	        (int)texture_w, (int)texture_h, host_surface->w, host_surface->h);
	return true;
}

static void ati_compose_cursor_overlay(const SDL_Surface *host_surface,
                                       int cursor_x, int cursor_y,
                                       uint32_t *cursor_pixels,
                                       int *out_w, int *out_h,
                                       int *out_draw_x, int *out_draw_y)
{
	static const uint8 default_arrow[32] = {
		0x00, 0x00, 0x40, 0x00, 0x60, 0x00, 0x70, 0x00, 0x78, 0x00, 0x7C, 0x00, 0x7E, 0x00, 0x7F, 0x00,
		0x7F, 0x80, 0x7C, 0x00, 0x6C, 0x00, 0x46, 0x00, 0x06, 0x00, 0x03, 0x00, 0x03, 0x00, 0x00, 0x00,
	};
	static const uint8 default_arrow_mask[32] = {
		0xC0, 0x00, 0xE0, 0x00, 0xF0, 0x00, 0xF8, 0x00, 0xFC, 0x00, 0xFE, 0x00, 0xFF, 0x00, 0xFF, 0x80,
		0xFF, 0xC0, 0xFE, 0x00, 0xFE, 0x00, 0xCF, 0x00, 0x07, 0x80, 0x03, 0x80, 0x03, 0x80, 0x00, 0x00,
	};

	VideoCursorImage img = {};
	uint8 bw_cur[68] = {};
	VideoSnapshotCursorState(&img, bw_cur);
	const bool mac_cursor_blank = cursor_image_is_blank(img, bw_cur);
	std::memset(cursor_pixels, 0,
	            NS_HW_CURSOR_MAX_DIM * NS_HW_CURSOR_MAX_DIM * sizeof(uint32_t));

	if (!mac_cursor_blank && img.valid &&
	    img.width > 0 && img.height > 0 &&
	    img.width <= NS_HW_CURSOR_MAX_DIM && img.height <= NS_HW_CURSOR_MAX_DIM) {
		const int cw = (int)img.width;
		const int ch = (int)img.height;
		const int hot_x = (int)std::min(img.hot_x, (uint32)(cw - 1));
		const int hot_y = (int)std::min(img.hot_y, (uint32)(ch - 1));
		const int draw_x = cursor_x - hot_x;
		const int draw_y = cursor_y - hot_y;

		for (int cy = 0; cy < ch; ++cy) {
			for (int cx = 0; cx < cw; ++cx) {
				const bool is_invert = img.has_invert &&
				    ((img.invert_mask[cy * 4 + (cx >> 3)] & (0x80u >> (cx & 7))) != 0);
				if (is_invert) {
					const int px = draw_x + cx;
					const int py = draw_y + cy;
					if (host_surface && host_surface->pixels &&
					    px >= 0 && px < host_surface->w &&
					    py >= 0 && py < host_surface->h) {
						const uint32_t *row = (const uint32_t *)(
						    (const uint8_t *)host_surface->pixels +
						    py * host_surface->pitch);
						cursor_pixels[cy * NS_HW_CURSOR_MAX_DIM + cx] =
						    (~ati_surface_rgba8888_to_argb8888(row[px])) |
						    0xff000000u;
					} else {
						cursor_pixels[cy * NS_HW_CURSOR_MAX_DIM + cx] = 0xff000000u;
					}
				} else {
					cursor_pixels[cy * NS_HW_CURSOR_MAX_DIM + cx] =
					    img.pixels[cy * cw + cx];
				}
			}
		}
		*out_w = cw;
		*out_h = ch;
		*out_draw_x = draw_x;
		*out_draw_y = draw_y;
		return;
	}

	const uint8 *image = mac_cursor_blank ? default_arrow : &bw_cur[4];
	const uint8 *mask = mac_cursor_blank ? default_arrow_mask : &bw_cur[36];
	const int hot_x = mac_cursor_blank ? 1 : std::min((int)bw_cur[2], 15);
	const int hot_y = mac_cursor_blank ? 1 : std::min((int)bw_cur[3], 15);
	const int draw_x = cursor_x - hot_x;
	const int draw_y = cursor_y - hot_y;

	for (int cy = 0; cy < 16; ++cy) {
		for (int cx = 0; cx < 16; ++cx) {
			const unsigned byte_idx = cy * 2u + (cx >> 3);
			const uint8 bit_mask = 0x80u >> (cx & 7u);
			const bool is_solid = (mask[byte_idx] & bit_mask) != 0;
			const bool is_ink = (image[byte_idx] & bit_mask) != 0;

			if (is_solid) {
				cursor_pixels[cy * NS_HW_CURSOR_MAX_DIM + cx] =
				    is_ink ? 0xff000000u : 0xffffffffu;
			} else if (is_ink) {
				const int px = draw_x + cx;
				const int py = draw_y + cy;
				if (host_surface && host_surface->pixels &&
				    px >= 0 && px < host_surface->w &&
				    py >= 0 && py < host_surface->h) {
					const uint32_t *row = (const uint32_t *)(
					    (const uint8_t *)host_surface->pixels +
					    py * host_surface->pitch);
					cursor_pixels[cy * NS_HW_CURSOR_MAX_DIM + cx] =
					    (~ati_surface_rgba8888_to_argb8888(row[px])) |
					    0xff000000u;
				}
			}
		}
	}
	*out_w = 16;
	*out_h = 16;
	*out_draw_x = draw_x;
	*out_draw_y = draw_y;
}

static void copy_host_surface_rect_to_argb8888(
	const SDL_Surface *src_surface,
	const SDL_Surface *guest_surface_ptr,
	const SDL_Rect &rect,
	uint32_t *dstPixels,
	int dstPitch,
	const Sdl3GammaLut *gamma)
{
	const int bytes_per_pixel = SDL_GetPixelFormatDetails(src_surface->format)->bytes_per_pixel;
	const uint32_t *srcPixels = (const uint32_t *)(
		(const uint8_t *)src_surface->pixels +
		rect.y * src_surface->pitch +
		rect.x * bytes_per_pixel);
	const int src_stride_words = src_surface->pitch >> 2;
	const int dst_stride_words = dstPitch >> 2;
	const bool apply_gamma = (gamma != NULL && gamma->non_identity);
#ifdef VIDEO_CHROMAKEY
	if (display_type == DISPLAY_CHROMAKEY && src_surface == guest_surface_ptr) {
		for (int y = 0; y < rect.h; y++) {
			for (int x = 0; x < rect.w; x++) {
				uint32 d = srcPixels[x];
				uint32_t px = __builtin_bswap32(d | (d == VIDEO_CHROMAKEY ? 0 : 0xff)); // alpha value
				if (apply_gamma)
					px = sdl3_gamma_lut_apply_argb8888_pixel(px, *gamma);
				dstPixels[x] = px;
			}
			srcPixels += src_stride_words;
			dstPixels += dst_stride_words;
		}
		return;
	}
#endif
	if (src_surface == guest_surface_ptr && s_ati_native_scanout_active) {
		const int w = rect.w;
		for (int y = 0; y < rect.h; y++) {
			if (apply_gamma)
				sdl3_gamma_lut_apply_rgba8888_to_argb8888_row(dstPixels, srcPixels, w, *gamma);
			else
				ati_convert_surface_rgba8888_to_argb8888_row(srcPixels, dstPixels, w);
			srcPixels += src_stride_words;
			dstPixels += dst_stride_words;
		}
	} else if (src_surface == guest_surface_ptr) {
		const int w = rect.w;
		if (apply_gamma) {
			for (int y = 0; y < rect.h; y++) {
				sdl3_gamma_lut_apply_argb8888_row(dstPixels, srcPixels, w, *gamma, true);
				srcPixels += src_stride_words;
				dstPixels += dst_stride_words;
			}
		} else {
			for (int y = 0; y < rect.h; y++) {
				const uint32_t * __restrict row_src = srcPixels;
				uint32_t * __restrict row_dst = dstPixels;
				for (int x = 0; x < w; x++)
					row_dst[x] = __builtin_bswap32(row_src[x]);
				srcPixels += src_stride_words;
				dstPixels += dst_stride_words;
			}
		}
	} else {
		if (apply_gamma && bytes_per_pixel == 4) {
			const int w = rect.w;
			for (int y = 0; y < rect.h; y++) {
				sdl3_gamma_lut_apply_argb8888_row(dstPixels, srcPixels, w, *gamma, false);
				srcPixels += src_stride_words;
				dstPixels += dst_stride_words;
			}
		} else {
			const size_t row_bytes = (size_t)rect.w << 2;
			for (int y = 0; y < rect.h; y++) {
				memcpy(dstPixels, srcPixels, row_bytes);
				srcPixels += src_stride_words;
				dstPixels += dst_stride_words;
			}
		}
	}
}

static int present_sdl_video()
{
	++s_present_sdl_video_calls;

	if (!sdl_renderer || !sdl_texture || !guest_surface ||
	    !sdl_update_video_mutex) {
		printf("WARNING: A video mode does not appear to have been set.\n");
		return -1;
	}

	// Some systems, such as D3D9, can fail if and when they are used across
	// certain operations.  To address this, only utilize SDL_Renderer in a
	// single thread, preferably the main thread.
	//
	// This was added as part of a fix for https://github.com/DavidLudwig/macemu/issues/21
	// "BasiliskII, Win32: resizing a window does not stretch "
	SDL_assert(SDL_ThreadID() == sdl_renderer_thread_id);

	// Make sure the display's internal (to SDL, possibly the OS) buffer gets
	// cleared.  Not doing so can, if and when letterboxing is applied (whereby
	// colored bars are drawn on the screen's sides to help with aspect-ratio
	// correction), the colored bars can be an unknown color.
	SDL_SetRenderDrawColor(sdl_renderer, 0, 0, 0, 0);	// Use black
	SDL_RenderClear(sdl_renderer);						// Clear the display

#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	const bool seamless_in_fullscreen =
	    !sdl_window ||
	    ((SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_FULLSCREEN) != 0) ||
	    is_fullscreen(sdl_window);
	s_seamless_in_fullscreen.store(seamless_in_fullscreen, std::memory_order_release);
	int seamless_target_w = 0, seamless_target_h = 0;
	bool seamless_mask_ok = false;
	bool seamless_state_changed = false;
	bool seamless_mouse_down = false;
	if (s_seamless_enabled && seamless_in_fullscreen) {
		if (s_seamless_last_mouse_ignore != 0) {
			s_seamless_last_mouse_ignore = 0;
			s_seamless_mouse_ignored.store(false, std::memory_order_release);
			set_mouse_ignore(sdl_window, 0);
		}
	} else if (s_seamless_enabled) {
		SDL_LockMutex(sdl_update_video_mutex);
		if (host_surface != NULL && host_surface->w > 0 && host_surface->h > 0) {
			seamless_target_w = host_surface->w;
			seamless_target_h = host_surface->h;
		}
		SDL_UnlockMutex(sdl_update_video_mutex);
		if (seamless_target_w > 0 && seamless_target_h > 0) {
			// Collect Layer-1 mask outside LOCK_PALETTE and sdl_update_video_mutex
			// so guest page translation never executes under video locks.
			uint64_t mask_ver = 0;
			SeamlessMaskStats mask_stats = {};
			seamless_mask_ok = ns_seamless_collect_mask(
			    seamless_target_w, seamless_target_h,
			    &s_seamless_collect_buf, &mask_ver, &mask_stats);
			seamless_state_changed =
			    (seamless_mask_ok != s_seamless_last_ok) ||
			    (seamless_mask_ok && (mask_ver != s_seamless_last_version ||
			                          seamless_target_w != s_seamless_mask_w ||
			                          seamless_target_h != s_seamless_mask_h));
			if (seamless_mask_ok) {
				s_seamless_mask.swap(s_seamless_collect_buf);
				s_seamless_mask_w = seamless_target_w;
				s_seamless_mask_h = seamless_target_h;
				s_seamless_last_version = mask_ver;
			} else {
				s_seamless_mask.clear();
				s_seamless_mask_w = 0;
				s_seamless_mask_h = 0;
				s_seamless_last_version = 0;
			}
			s_seamless_last_ok = seamless_mask_ok;
			seamless_mouse_down = seamless_mask_ok && mask_stats.mouse_down != 0;
			seamless_update_mouse_ignore_on_main();
		}
	}
#endif

	// We're about to work with sdl_update_video_rect, so stop other threads from
	// modifying it!
	LOCK_PALETTE;
	SDL_LockMutex(sdl_update_video_mutex);
	if (ati_follow_staging_on_renderer_locked()) {
		sdl_update_video_rect.x = 0;
		sdl_update_video_rect.y = 0;
		sdl_update_video_rect.w = host_surface->w;
		sdl_update_video_rect.h = host_surface->h;
	}
#ifdef SHEEPSHAVER
	static uint8_t s_last_presented_backlight_mod = 255u;
	const uint8_t backlight_mod = PmuBacklightHostColorMod();
	const bool backlight_sync_needed =
	    (backlight_mod != s_last_presented_backlight_mod ||
	     sdl_texture != s_last_backlight_texture ||
	     sdl_cursor_texture != s_last_backlight_cursor_texture);
	if (backlight_sync_needed &&
	    SDL_RectEmpty(&sdl_update_video_rect) &&
	    host_surface != NULL && host_surface->w > 0 && host_surface->h > 0) {
		/* Force an SDL present when PMU backlight changed on an idle desktop. */
		sdl_update_video_rect.x = 0;
		sdl_update_video_rect.y = 0;
		sdl_update_video_rect.w = host_surface->w;
		sdl_update_video_rect.h = host_surface->h;
	}
#endif
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	if (s_seamless_enabled && !seamless_in_fullscreen &&
	    seamless_state_changed && host_surface != NULL &&
	    host_surface->w == seamless_target_w && host_surface->h == seamless_target_h) {
		sdl_update_video_rect.x = 0;
		sdl_update_video_rect.y = 0;
		sdl_update_video_rect.w = host_surface->w;
		sdl_update_video_rect.h = host_surface->h;
	}
#endif
	const Sdl3GammaLut active_gamma = s_gamma_lut;
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	// Seamless outline reveal (#171); see s_seamless_reveal_baseline. With
	// seamless off this block is skipped entirely. It sits ahead of the
	// nothing-dirty early return so that a release is acted on even when the
	// guest drew nothing.
	bool seamless_reveal_ended = false;
	// A depth or framebuffer switch can reuse the same window and dimensions.
	// Use one identity for this conversion even if another thread changes modes.
	const uint64_t reveal_mode_gen = s_seamless_enabled ? VideoDisplayModeGeneration() : 0;
	if (s_seamless_enabled) {
		SeamlessRevealInputs reveal_in = {};
		// The mirror only tracks frames that reach the masking step below.
		reveal_in.mirror_possible =
		    !seamless_in_fullscreen && !s_l5_iosurface_active &&
		    host_surface != NULL && host_surface->w > 0 && host_surface->h > 0;
		if (reveal_in.mirror_possible) {
			reveal_in.frame.w = host_surface->w;
			reveal_in.frame.h = host_surface->h;
			reveal_in.frame.gamma_gen = active_gamma.generation;
			reveal_in.frame.mode_gen = reveal_mode_gen;
			// The button state means something only with a good mask that
			// matches the surface being presented.
			reveal_in.frame_ok =
			    seamless_mask_ok &&
			    host_surface->w == seamless_target_w &&
			    host_surface->h == seamless_target_h &&
			    s_seamless_mask.size() ==
			        (size_t)seamless_target_w * (size_t)seamless_target_h;
			reveal_in.mouse_down = seamless_mouse_down;
		}
		const bool was_holding =
		    s_seamless_reveal.holding.load(std::memory_order_relaxed);
		const SeamlessRevealStep reveal_step =
		    s_seamless_reveal.BeforePresent(reveal_in);
		seamless_reveal_ended = reveal_step.released;
		// A current mirror and a matching mask are both w*h, so these sizes
		// agree whenever a hold is live; the check only keeps the two raw
		// passes below in bounds should that ever stop being true.
		const bool reveal_sizes_agree =
		    s_seamless_reveal_baseline.size() == s_seamless_mask.size();
		if (!reveal_sizes_agree) {
			if (reveal_step.froze)
				s_seamless_reveal.Reset();
		} else if (reveal_step.froze) {
			// Press: the mirror as it stood after the last present is now
			// the baseline; stamp which of its pixels may be revealed.
			seamless::InitRevealBaseline(s_seamless_reveal_baseline.data(),
			                             s_seamless_mask.data(),
			                             s_seamless_reveal_baseline.size());
		} else if (was_holding && !reveal_step.released && seamless_state_changed) {
			// (A mask change already forces a full repaint above.)
			seamless::ExcludeMaskFromRevealBaseline(
			    s_seamless_reveal_baseline.data(), s_seamless_mask.data(),
			    s_seamless_reveal_baseline.size());
		}
		if (reveal_step.force_full_rect && host_surface != NULL &&
		    host_surface->w > 0 && host_surface->h > 0) {
			sdl_update_video_rect.x = 0;
			sdl_update_video_rect.y = 0;
			sdl_update_video_rect.w = host_surface->w;
			sdl_update_video_rect.h = host_surface->h;
		}
	}
#endif
	if (active_gamma.generation != s_last_presented_gamma_gen &&
	    host_surface != NULL && host_surface->w > 0 && host_surface->h > 0) {
		sdl_update_video_rect.x = 0;
		sdl_update_video_rect.y = 0;
		sdl_update_video_rect.w = host_surface->w;
		sdl_update_video_rect.h = host_surface->h;
	}
	if (SDL_RectEmpty(&sdl_update_video_rect)) {
		SDL_UnlockMutex(sdl_update_video_mutex);
		UNLOCK_PALETTE;
		return 0;
	}
    // Convert from the guest OS' pixel format, to the host OS' texture, if necessary.
    if (host_surface != guest_surface &&
		host_surface != NULL &&
		guest_surface != NULL)
	{
		SDL_Rect destRect = sdl_update_video_rect;
		int result = SDL_BlitSurface(guest_surface, &sdl_update_video_rect, host_surface, &destRect);
		if (!result) {
			SDL_UnlockMutex(sdl_update_video_mutex);
			UNLOCK_PALETTE;
			return -1;
		}
	}
	UNLOCK_PALETTE; // passed potential deadlock, can unlock palette

	// Backported from kanjitalk755/macemu e596e215 "SDL3: blit not required in SDL_UnlockTexture()":
	// texture is unified to ARGB8888 and the big-endian->host swap is done in software below,
	// removing the SDL_GetMasksForPixelFormat round-trip / blit.
	// PROSPECTIVE: the SDL3 backend is BUILD-VERIFIED ONLY on this fork — not yet boot-tested.
	SDL_Texture *present_texture = sdl_texture;
	SDL_Rect copy_rect = sdl_update_video_rect;
	const bool metrics_on = s_l5_metrics_enabled.load(std::memory_order_acquire);
	const uint64_t lock_t0_ns = metrics_on ? SDL_GetTicksNS() : 0;

#if defined(__APPLE__) && defined(SDL_PLATFORM_MACOS)
	if (s_l5_iosurface_active) {
		const int slot_idx = s_l5_active_slot;
		L5FrameSlot &slot = s_l5_slots[slot_idx];
		const SDL_Rect bounds = {0, 0, std::min(host_surface->w, slot.width),
		                         std::min(host_surface->h, slot.height)};
		SDL_Rect clipped_update = {0, 0, 0, 0};
		if (SDL_GetRectIntersection(&sdl_update_video_rect, &bounds, &clipped_update) &&
		    clipped_update.w > 0 && clipped_update.h > 0) {
			for (int i = 0; i < 2; ++i) {
				SDL_GetRectUnion(&s_l5_slots[i].pending_rect, &clipped_update,
				                 &s_l5_slots[i].pending_rect);
			}
		}
		if (!SDL_GetRectIntersection(&slot.pending_rect, &bounds, &copy_rect) ||
		    copy_rect.w <= 0 || copy_rect.h <= 0) {
			slot.pending_rect = {0, 0, 0, 0};
			sdl_update_video_rect = {0, 0, 0, 0};
			SDL_UnlockMutex(sdl_update_video_mutex);
			return 0;
		}
		int dstPitch = 0;
		void *pb_base = ns_frame_buffer_lock_osx(slot.pixel_buffer, &dstPitch);
		if (!pb_base || dstPitch <= 0 || (dstPitch & 3) != 0 ||
		    dstPitch < (copy_rect.x + copy_rect.w) * 4) {
			if (pb_base)
				ns_frame_buffer_unlock_osx(slot.pixel_buffer);
			SDL_UnlockMutex(sdl_update_video_mutex);
			return -1;
		}
		uint32_t *dstPixels = (uint32_t *)((uint8_t *)pb_base +
		    copy_rect.y * dstPitch + (copy_rect.x << 2));
		copy_host_surface_rect_to_argb8888(host_surface, guest_surface, copy_rect,
		                                   dstPixels, dstPitch, &active_gamma);
		ns_frame_buffer_unlock_osx(slot.pixel_buffer);
		slot.pending_rect = {0, 0, 0, 0};
		s_l5_active_slot = (slot_idx + 1) & 1;
		present_texture = slot.texture;
	} else
#endif
	{
		uint32_t *dstPixels = NULL;
		int dstPitch = 0;
		if (!SDL_LockTexture(sdl_texture, &copy_rect, (void **)&dstPixels, &dstPitch)) {
			SDL_UnlockMutex(sdl_update_video_mutex);
			return -1;
		}
		copy_host_surface_rect_to_argb8888(host_surface, guest_surface, copy_rect,
		                                   dstPixels, dstPitch, &active_gamma);
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
		if (s_seamless_enabled && !seamless_in_fullscreen) {
			// Outline reveal mirror (#171): while no hold is frozen, keep the
			// baseline equal to the last converted, not yet masked, frame.
			const SeamlessRevealFrame reveal_frame = {
				host_surface->w, host_surface->h, active_gamma.generation, reveal_mode_gen
			};
			{
				const int bw = reveal_frame.w, bh = reveal_frame.h;
				const bool rect_in_frame =
				    copy_rect.x >= 0 && copy_rect.y >= 0 &&
				    copy_rect.w > 0 && copy_rect.h > 0 &&
				    copy_rect.x + copy_rect.w <= bw &&
				    copy_rect.y + copy_rect.h <= bh;
				const bool rect_is_full_frame =
				    copy_rect.x == 0 && copy_rect.y == 0 &&
				    copy_rect.w == bw && copy_rect.h == bh;
				bool adopt = false;
				if (s_seamless_reveal.AfterConvert(reveal_frame, rect_is_full_frame,
				                                   rect_in_frame, &adopt)) {
					if (adopt)
						s_seamless_reveal_baseline.resize((size_t)bw * (size_t)bh);
					for (int y = 0; y < copy_rect.h; ++y) {
						memcpy(&s_seamless_reveal_baseline[
						           (size_t)(copy_rect.y + y) * (size_t)bw +
						           (size_t)copy_rect.x],
						       (const uint8_t *)dstPixels + (size_t)y * (size_t)dstPitch,
						       (size_t)copy_rect.w * 4);
					}
				}
			}
			if (seamless_mask_ok &&
			    s_seamless_mask_w == host_surface->w &&
			    s_seamless_mask_h == host_surface->h &&
			    s_seamless_mask.size() == (size_t)s_seamless_mask_w * (size_t)s_seamless_mask_h) {
				// A null baseline is exactly ApplyMaskRectToARGB32.
				const uint32_t *reveal_baseline =
				    (s_seamless_reveal.holding.load(std::memory_order_relaxed) &&
				     s_seamless_reveal.MirrorCurrent(reveal_frame) &&
				     s_seamless_reveal_baseline.size() == s_seamless_mask.size())
				        ? s_seamless_reveal_baseline.data() : NULL;
				const bool reveal_probe =
				    (reveal_baseline != NULL || seamless_reveal_ended) &&
				    seamless_reveal_probe_enabled();
				SeamlessRevealStats reveal_stats = {};
				seamless::ApplyMaskRectWithBaselineToARGB32(
				    dstPixels, dstPitch, s_seamless_mask.data(),
				    s_seamless_mask_w, s_seamless_mask_h, reveal_baseline,
				    copy_rect.x, copy_rect.y,
				    copy_rect.w, copy_rect.h,
				    reveal_probe ? &reveal_stats : NULL);
				if (reveal_probe)
					seamless_reveal_probe_log(reveal_baseline != NULL,
					                          reveal_stats, copy_rect);
			} else {
				// Boot/teardown fallback: force alpha=0xff so SDL_BLENDMODE_BLEND stays opaque.
				for (int y = 0; y < copy_rect.h; ++y) {
					uint32_t *row = (uint32_t *)((uint8_t *)dstPixels + (size_t)y * (size_t)dstPitch);
					for (int x = 0; x < copy_rect.w; ++x)
						row[x] |= 0xff000000u;
				}
			}
		}
#endif
		SDL_UnlockTexture(sdl_texture);
	}
	s_last_presented_gamma_gen = active_gamma.generation;

	if (metrics_on) {
		const uint64_t lock_t1_ns = SDL_GetTicksNS();
		if (!s_l5_fault_baseline_taken.load(std::memory_order_acquire)) {
			uint64_t p0 = 0, c0 = 0;
			if (l5_sample_task_faults(p0, c0)) {
				s_l5_fault_start_page.store(p0, std::memory_order_release);
				s_l5_fault_start_cow.store(c0, std::memory_order_release);
			}
			s_l5_fault_baseline_taken.store(true, std::memory_order_release);
		}
		s_l5_frames.fetch_add(1, std::memory_order_relaxed);
		s_l5_dirty_pixels.fetch_add(
		    static_cast<uint64_t>(copy_rect.w) * static_cast<uint64_t>(copy_rect.h),
		    std::memory_order_relaxed);
		if (lock_t1_ns >= lock_t0_ns) {
			s_l5_lock_ns_total.fetch_add(lock_t1_ns - lock_t0_ns, std::memory_order_relaxed);
		}
	}

	bool cursor_overlay_ready = false;
	SDL_FRect cursor_src = {0, 0, 16, 16};
	SDL_FRect cursor_dest = {0, 0, 16, 16};
	/* ATI exposes the pointer as a hardware plane, so QuickDraw never burns it
	 * into BAR2. Keep the persistent base texture a pure scanout mirror and draw
	 * a separate cursor-plane texture (up to 32x32) after it. Writing the pointer
	 * into a locked region of the base texture made correctness depend on every
	 * later partial update restoring the old position; coalesced or missed damage
	 * left white trails and stale texture pixels. In plain terms, moving the arrow
	 * must not edit the picture underneath it. VNC retains its independent cursor
	 * pseudo-encoding.
	 *
	 * Solid cursor pixels need no framebuffer read. Mac's mask=0/non-white form is
	 * XOR/invert, so sample the staging surface while its mutex is held and make
	 * that one overlay pixel opaque. This preserves the classic cursor contract
	 * without reading back the renderer or broadening the guest-visible model. */
	if (s_ati_native_scanout_active && last_cursor_visible &&
	    sdl_cursor_texture && host_surface) {
		uint32_t cursor_pixels[NS_HW_CURSOR_MAX_DIM * NS_HW_CURSOR_MAX_DIM] = {};
		int cw = 16, ch = 16, draw_x = 0, draw_y = 0;
		ati_compose_cursor_overlay(host_surface, last_cursor_x, last_cursor_y,
		                           cursor_pixels, &cw, &ch, &draw_x, &draw_y);
		if (active_gamma.non_identity) {
			for (int cy = 0; cy < ch; ++cy) {
				sdl3_gamma_lut_apply_argb8888_inplace(
					cursor_pixels + cy * NS_HW_CURSOR_MAX_DIM, cw, active_gamma);
			}
		}
		cursor_src = {0.0f, 0.0f, (float)cw, (float)ch};
		cursor_dest = {(float)draw_x, (float)draw_y, (float)cw, (float)ch};
		cursor_overlay_ready = SDL_UpdateTexture(
		    sdl_cursor_texture, NULL, cursor_pixels,
		    NS_HW_CURSOR_MAX_DIM * sizeof(uint32_t));
	}

	if (r100_artifact_pipeline_hash_enabled() && s_ati_native_scanout_active) {
		static std::atomic<uint64_t> last_hash_a{UINT64_MAX}, last_hash_b{UINT64_MAX};
		static std::atomic<uint64_t> last_unused_b_a{UINT64_MAX}, last_unused_b_b{UINT64_MAX};
		static std::atomic<uint64_t> last_unused_c_a{UINT64_MAX}, last_unused_c_b{UINT64_MAX};
		const uint64_t generation =
			s_r100_artifact_pending_generation.load(std::memory_order_acquire);
		for (int i = 0; i < 2; ++i) {
			std::atomic<uint64_t> &last_hash = i ? last_hash_b : last_hash_a;
			std::atomic<uint64_t> &last_unused_b = i ? last_unused_b_b : last_unused_b_a;
			std::atomic<uint64_t> &last_unused_c = i ? last_unused_c_b : last_unused_c_a;
			r100_artifact_log("present", generation, (char)('A' + i),
				r100_artifact_hash_surface(host_surface, s_r100_artifact_rects[i]),
				0, 0, &sdl_update_video_rect, false, true,
				last_hash, last_unused_b, last_unused_c);
		}
	}
	const uint64_t refresh_generation =
		s_r100_artifact_pending_generation.load(std::memory_order_acquire);
	ati_watch_manifest_surface_stage("present-input", refresh_generation,
		host_surface, &sdl_update_video_rect);

    // We are done working with pixels in host_surface.  Reset sdl_update_video_rect, then let
    // other threads modify it, as-needed.
    sdl_update_video_rect.x = 0;
    sdl_update_video_rect.y = 0;
    sdl_update_video_rect.w = 0;
    sdl_update_video_rect.h = 0;
    SDL_UnlockMutex(sdl_update_video_mutex);

    // Copy the texture to the display
#ifdef SHEEPSHAVER
	if (backlight_sync_needed) {
		if (s_l5_iosurface_active) {
			for (int i = 0; i < 2; ++i) {
				if (s_l5_slots[i].texture)
					SDL_SetTextureColorMod(s_l5_slots[i].texture, backlight_mod, backlight_mod, backlight_mod);
			}
		} else {
			SDL_SetTextureColorMod(sdl_texture, backlight_mod, backlight_mod, backlight_mod);
		}
		if (sdl_cursor_texture)
			SDL_SetTextureColorMod(sdl_cursor_texture, backlight_mod, backlight_mod, backlight_mod);
		s_last_presented_backlight_mod = backlight_mod;
		s_last_backlight_texture = sdl_texture;
		s_last_backlight_cursor_texture = sdl_cursor_texture;
	}
#endif
    if (!SDL_RenderTexture(sdl_renderer, present_texture, NULL, NULL)) {
		return -1;
	}
	if (cursor_overlay_ready &&
	    !SDL_RenderTexture(sdl_renderer, sdl_cursor_texture, &cursor_src, &cursor_dest)) {
		return -1;
	}
	
    // Update the display
	SDL_RenderPresent(sdl_renderer);
	s_sdl3_present_frame_count.fetch_add(1, std::memory_order_release);
    
    // Indicate success to the caller!
    return 0;
}

static void enable_refresh_driven_present()
{
	s_refresh_present_generation.fetch_add(1, std::memory_order_acq_rel);
	s_refresh_present_queued_generation.store(0, std::memory_order_release);
	s_refresh_driven_present.store(true, std::memory_order_release);
}

static void disable_refresh_driven_present()
{
	s_refresh_driven_present.store(false, std::memory_order_release);
	s_refresh_present_generation.fetch_add(1, std::memory_order_acq_rel);
	s_refresh_present_queued_generation.store(0, std::memory_order_release);
}

static void SDLCALL present_refresh_on_main(void *userdata)
{
	const uint32_t generation =
	    (uint32_t)(uintptr_t)userdata;
	if (s_refresh_driven_present.load(std::memory_order_acquire) &&
	    s_refresh_present_generation.load(std::memory_order_acquire) ==
	        generation) {
		present_sdl_video();
	}

	// Do not let a stale callback clear the queued state of a newer driver.
	uint32_t queued_generation = generation;
	if (s_refresh_present_queued_generation.compare_exchange_strong(
	        queued_generation, 0, std::memory_order_acq_rel)) {
		/* A producer can dirty cursor state while this callback is presenting.
		 * Its schedule attempt sees our token and returns; without this recheck,
		 * that newest move remains stranded until unrelated damage arrives. Clear
		 * ownership first, then close the lost-wakeup window by scheduling any
		 * dirt published during the present. */
		schedule_refresh_present();
	}
}

#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
static void wake_unclassic_present()
{
	// A paired Mac can finish QuickDraw just as thread 0 starts its 16 ms
	// run-loop wait. Give that loop a source to service without stopping a
	// nested AppKit loop. Only the existing SDL callback may touch the driver.
	// An already-serviced or retired frame leaves a harmless empty callback.
	static const bool paired = [] {
		const char *dir = getenv("NS_UNCLASSIC_DIR");
		const char *base = (dir && dir[0]) ? dir : getenv("NS_UNCLASSIC_PAIR");
		return base && base[0] == '/' && !getenv("NS_UNCLASSIC_SOCKET");
	}();
	if (paired && s_native_window_visible.load(std::memory_order_acquire) &&
	    !s_sdl_video_driver_headless.load(std::memory_order_acquire) &&
	    SDLVideoMainLoopActive() && !SDL_IsMainThread())
		dispatch_async_f(dispatch_get_main_queue(), nullptr, [](void *) {});
}
#endif

static void schedule_refresh_present_impl(bool even_if_clean)
{
	if (!s_refresh_driven_present.load(std::memory_order_acquire) ||
	    !sdl_update_video_mutex)
		return;
	const uint32_t generation =
	    s_refresh_present_generation.load(std::memory_order_acquire);

	SDL_LockMutex(sdl_update_video_mutex);
	const bool dirty = !SDL_RectEmpty(&sdl_update_video_rect);
	SDL_UnlockMutex(sdl_update_video_mutex);
	if (!dirty && !even_if_clean)
		return;

	uint32_t expected_generation = 0;
	if (!s_refresh_present_queued_generation.compare_exchange_strong(
	        expected_generation, generation, std::memory_order_acq_rel))
		return;

	// Teardown may have invalidated this generation after the dirty check.
	if (!s_refresh_driven_present.load(std::memory_order_acquire) ||
	    s_refresh_present_generation.load(std::memory_order_acquire) !=
	        generation) {
		uint32_t queued_generation = generation;
		s_refresh_present_queued_generation.compare_exchange_strong(
		    queued_generation, 0, std::memory_order_acq_rel);
		return;
	}
	if (!SDL_RunOnMainThread(present_refresh_on_main,
	        (void *)(uintptr_t)generation, false)) {
		uint32_t queued_generation = generation;
		s_refresh_present_queued_generation.compare_exchange_strong(
		    queued_generation, 0, std::memory_order_acq_rel);
		return;
	}
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	wake_unclassic_present();
#endif
}

static void schedule_refresh_present()
{
	schedule_refresh_present_impl(false);
}

void update_sdl_video(SDL_Surface *s, int numrects, SDL_Rect *rects)
{
    // TODO: make sure SDL_Renderer resources get displayed, if and when
    // MacsBug is running (and VideoInterrupt() might not get called)

    SDL_LockMutex(sdl_update_video_mutex);
    for (int i = 0; i < numrects; ++i) {
		SDL_GetRectUnion(&sdl_update_video_rect, &rects[i], &sdl_update_video_rect);
    }
    SDL_UnlockMutex(sdl_update_video_mutex);
}

void update_sdl_video(SDL_Surface *s, Sint32 x, Sint32 y, Sint32 w, Sint32 h)
{
    SDL_Rect temp = {x, y, w, h};
    update_sdl_video(s, 1, &temp);
}

/* Redraw-thread tick. Refresh-driven presentation only presents dirt, but the
 * end of a seamless outline hold (#171) is a guest low-memory change, not
 * dirt: a release after which the guest draws nothing would leave revealed
 * pixels in the persistent texture. While a hold is frozen, ask for a present
 * each tick so present_sdl_video() re-reads the button; it returns early when
 * the button is still down and nothing is dirty. Only this once-per-tick
 * caller may do so: present_refresh_on_main() reschedules itself through
 * schedule_refresh_present(), which would spin if it ignored cleanliness. */
static void schedule_refresh_present_for_redraw_tick()
{
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	schedule_refresh_present_impl(
	    s_seamless_reveal.holding.load(std::memory_order_acquire));
#else
	schedule_refresh_present_impl(false);
#endif
}

#ifdef SHEEPSHAVER
static void MagBits(Uint8 *dst, Uint8 *src, int size) {
	float s = 16.f / size;
	for (int y = 0; y < size; y++)
		for (int x = 0; x < size; x++) {
			int sa = 16 * int(y * s) + int(x * s);
			if (src[sa >> 3] & 0x80 >> (sa & 7)) {
				int da = (size + 7 & ~7) * y + x;
				dst[da >> 3] |= 0x80 >> (da & 7);
			}
		}
}
/* #431: MagCursor outcome counters -- see the note at the SDL_CreateCursor call. */
static uint64 mag_calls = 0, mag_empty_bits = 0, mag_create_failed = 0;
static int mag_min_size = 0x7fffffff, mag_max_size = -1;

static SDL_Cursor *MagCursor(bool hot) {
	int w = 0, h = 0;
	SDL_GetWindowSize(sdl_window, &w, &h);
	float mag = (w > 0 && h > 0 && drv->VIDEO_MODE_X > 0 && drv->VIDEO_MODE_Y > 0)
	    ? std::min((float)w / drv->VIDEO_MODE_X, (float)h / drv->VIDEO_MODE_Y)
	    : 1.0f;
	if (mag <= 0.0f)
		mag = 1.0f;

	VideoCursorImage img = {};
	uint8 bw_cur[68] = {};
	VideoSnapshotCursorState(&img, bw_cur);

	if (img.valid && img.width > 0 && img.height > 0 &&
	    img.width <= NS_HW_CURSOR_MAX_DIM && img.height <= NS_HW_CURSOR_MAX_DIM) {
		const int cw = (int)img.width;
		const int ch = (int)img.height;
		const int dst_w = std::max(1, (int)ceilf(cw * mag));
		const int dst_h = std::max(1, (int)ceilf(ch * mag));
		SDL_Surface *surf = SDL_CreateSurface(dst_w, dst_h, SDL_PIXELFORMAT_ARGB8888);
		if (!surf) {
			mag_calls++;
			mag_create_failed++;
			return NULL;
		}
		bool any_bits = false;
		for (int y = 0; y < dst_h; ++y) {
			Uint32 *row = (Uint32 *)((Uint8 *)surf->pixels + y * surf->pitch);
			const int sy = std::min(ch - 1, (y * ch) / dst_h);
			for (int x = 0; x < dst_w; ++x) {
				const int sx = std::min(cw - 1, (x * cw) / dst_w);
				const uint32 px = img.pixels[sy * cw + sx];
				if (px != 0)
					any_bits = true;
				row[x] = px;
			}
		}
		const int hx = hot ? (int)std::min(img.hot_x, (uint32)(cw - 1)) : 0;
		const int hy = hot ? (int)std::min(img.hot_y, (uint32)(ch - 1)) : 0;
		const int scaled_hx = std::max(0, std::min(dst_w - 1, (int)lroundf(hx * mag)));
		const int scaled_hy = std::max(0, std::min(dst_h - 1, (int)lroundf(hy * mag)));
		SDL_Cursor *cursor = SDL_CreateColorCursor(surf, scaled_hx, scaled_hy);
		SDL_DestroySurface(surf);
		const int max_dim = std::max(dst_w, dst_h);
		if (max_dim < mag_min_size) mag_min_size = max_dim;
		if (max_dim > mag_max_size) mag_max_size = max_dim;
		mag_calls++;
		if (!any_bits) mag_empty_bits++;
		if (cursor == NULL) mag_create_failed++;
		return cursor;
	}

	int size = (int)ceilf(16 * mag);
	if (size < 1)
		size = 1;
	int n = ((size + 7) >> 3) * size;
	Uint8 *data = (Uint8 *)SDL_calloc(n, 2);
	Uint8 *mask = (Uint8 *)SDL_calloc(n, 2);
	if (data == NULL || mask == NULL) {
		SDL_free(data);
		SDL_free(mask);
		return NULL;
	}
	MagBits(data, &bw_cur[4], size);
	MagBits(mask, &bw_cur[36], size);
	const int hx = hot ? std::min(size - 1, (int)(std::min((int)bw_cur[2], 15) * mag)) : 0;
	const int hy = hot ? std::min(size - 1, (int)(std::min((int)bw_cur[3], 15) * mag)) : 0;
	SDL_Cursor *cursor = SDL_CreateCursor(data, mask, size, size, hx, hy);
	/* #431: `size` is derived from the window-to-guest ratio, so a window smaller
	 * than the guest screen shrinks the cursor -- and the floor at 1 means a
	 * degenerate ratio yields a 1x1 cursor, which is indistinguishable from "no
	 * cursor" on screen while every counter above still reports success. Record
	 * the extremes, and whether the source bits were all-zero: MagCursor is also
	 * called once from adapt_to_video_mode BEFORE the guest has supplied any
	 * image, and an all-zero mask is a fully transparent cursor. */
	{
		bool any_bits = false;
		for (int i = 0; i < 32 && !any_bits; i++)
			if (bw_cur[4 + i] | bw_cur[36 + i]) any_bits = true;
		if (size < mag_min_size) mag_min_size = size;
		if (size > mag_max_size) mag_max_size = size;
		mag_calls++;
		if (!any_bits) mag_empty_bits++;
		if (cursor == NULL) mag_create_failed++;
	}
	SDL_free(data);
	SDL_free(mask);
	return cursor;
}
#endif

void driver_base::set_video_mode(int flags, int pitch)
{
	if ((s = init_sdl_video(VIDEO_MODE_X, VIDEO_MODE_Y, VIDEO_MODE_DEPTH, flags, pitch)) == NULL)
		return;
#ifdef ENABLE_VOSF
	the_host_buffer = (uint8 *)s->pixels;
#endif
}

void driver_base::init()
{
	int pitch = VIDEO_MODE_X;
	switch (VIDEO_MODE_DEPTH) {
		case VIDEO_DEPTH_16BIT: pitch <<= 1; break;
		case VIDEO_DEPTH_32BIT: pitch <<= 2; break;
	}

	int aligned_height = (VIDEO_MODE_Y + 15) & ~15;

	uint8 *machine_aperture = NULL;
	bool native_display_owns_aperture = false;
#ifdef SHEEPSHAVER
	if (ns_m11_fb && MachineProfileIsNewWorld() && fb_aperture_mapped && fb_scanout_base)
		machine_aperture = (uint8 *)Mac2HostAddr(fb_scanout_base);
	native_display_owns_aperture =
	    machine_aperture != NULL &&
	    MachineNativeDisplayEnabled();
	s_native_bar0_staging = native_display_owns_aperture;
#endif

#ifdef ENABLE_VOSF
	use_vosf = machine_aperture == NULL;
	// Allocate memory for frame buffer (SIZE is extended to page-boundary)
	the_buffer_size = page_extend((aligned_height + 2) * pitch);
	if (use_vosf) {
		the_buffer = (uint8 *)vm_acquire_framebuffer(the_buffer_size);
		owns_buffer = the_buffer != NULL && the_buffer != VM_MAP_FAILED;
		the_buffer_copy = (uint8 *)malloc(the_buffer_size);
		D(bug("the_buffer = %p, the_buffer_copy = %p, the_host_buffer = %p\n", the_buffer, the_buffer_copy, the_host_buffer));
		if (!owns_buffer || the_buffer_copy == NULL) {
			fprintf(stderr, "WARNING: VOSF framebuffer allocation failed, disabling VOSF\n");
			if (owns_buffer)
				vm_release_framebuffer(the_buffer, the_buffer_size);
			owns_buffer = false;
			the_buffer = NULL;
			free(the_buffer_copy);
			the_buffer_copy = NULL;
			use_vosf = false;
		}

		// Check whether we can initialize the VOSF subsystem and it's profitable
		if (use_vosf && !video_vosf_init(monitor)) {
			WarningAlert(GetString(STR_VOSF_INIT_ERR));
			use_vosf = false;
		}
		else if (use_vosf && !video_vosf_profitable()) {
			video_vosf_exit();
			printf("VOSF acceleration is not profitable on this platform, disabling it\n");
			use_vosf = false;
		}
	}
	if (!use_vosf) {
		free(the_buffer_copy);
		the_buffer_copy = NULL;
		if (owns_buffer)
			vm_release_framebuffer(the_buffer, the_buffer_size);
		owns_buffer = false;
		the_buffer = NULL;
		the_host_buffer = NULL;
	}
#endif
	if (!use_vosf) {
		// Allocate memory for frame buffer
		the_buffer_size = (aligned_height + 2) * pitch;
		the_buffer_copy = (uint8 *)calloc(1, the_buffer_size);
		the_buffer = machine_aperture
			? machine_aperture
			: (uint8 *)vm_acquire_framebuffer(the_buffer_size);
		owns_buffer = machine_aperture == NULL &&
		              the_buffer != NULL && the_buffer != VM_MAP_FAILED;
		if (the_buffer == NULL || the_buffer == VM_MAP_FAILED || the_buffer_copy == NULL) {
			fprintf(stderr, "ERROR: framebuffer allocation failed\n");
			free(the_buffer_copy);
			the_buffer_copy = NULL;
			if (owns_buffer)
				vm_release_framebuffer(the_buffer, the_buffer_size);
			owns_buffer = false;
			the_buffer = NULL;
			return;
		}
		if (owns_buffer)
			memset(the_buffer, 0, the_buffer_size);
		D(bug("the_buffer = %p, the_buffer_copy = %p\n", the_buffer, the_buffer_copy));
#ifdef SHEEPSHAVER
		if (machine_aperture)
			fprintf(stderr, "[M11-FB] SDL: the_buffer uses machine scanout host %p "
			        "(guest 0x%08x; BAR0 0x%08x+0x%x; externally owned)\n",
			        (void *)the_buffer, fb_scanout_base,
			        fb_aperture_base, fb_aperture_size);
#endif
	}

	set_video_mode(display_type == DISPLAY_SCREEN ? SDL_WINDOW_FULLSCREEN : 0, pitch);
	if (!s)
		return;
	if (s_native_bar0_staging)
		fprintf(stderr,
		        "[M11-FB] SDL: presenting through an owned staging surface "
		        "(BAR0 remains guest-owned scanout)\n");

	// Set frame buffer base
	set_mac_frame_buffer(monitor, VIDEO_MODE_DEPTH, true);

	adapt_to_video_mode();
	
	// set default B/W palette
	sdl_palette = SDL_CreatePalette(256);
	if (sdl_palette) {
		sdl_palette->colors[1] = (SDL_Color){ .r = 0, .g = 0, .b = 0, .a = 255 };
		SDL_SetSurfacePalette(s, sdl_palette);
	}

	if (PrefsFindBool("init_grab") && !PrefsFindBool("hardcursor")) grab_mouse();

	if (native_display_owns_aperture)
		enable_refresh_driven_present();
}

/*
 *  Captured-mouse motion: sub-pixel residue + measurement
 *
 *  SDL3 delivers relative motion as float. These carry the fraction that
 *  HostMouseMoved(int, int) would otherwise truncate away for good -- see
 *  shared/include/motion_accumulator.h for why that matters.
 */
static MotionAccumulator motion_accum_x, motion_accum_y;
static void motion_trace_reset_segment(void);

/*
 *  Edge release (#430): push the pointer off the screen edge to hand it back
 *  to the host, instead of having to know the Ctrl-F5 hotkey.
 *
 *  The tracker is fed the SAME deltas that go to the guest, at a point above
 *  the ADB/USB fork in HostMouseMoved -- so the gesture is identical whichever
 *  transport `mousebus` selected. Why it models the pointer itself rather than
 *  reading the guest cursor (it cannot: nothing tracks the guest cursor in
 *  relative mode) is documented in shared/include/edge_release.h.
 */
static EdgeReleaseTracker edge_release;
// Buttons are tracked from the events themselves rather than queried: the
// tracker must suppress the gesture for the whole of a drag, and this loop
// does not run on the thread that owns the SDL mouse state.
static unsigned edge_release_buttons = 0;
static unsigned edge_release_vnc_buttons = 0;

/* The tracker and its button mask are touched from THREE threads (#577):
 *
 *   redraw thread  motion(), sync_position(), set_buttons_down(), configure()
 *                  from the runtime-control poll
 *   SDL main       reset() via grab_mouse(), inside the SDL_RunOnMainThread
 *                  callback that owns the Cocoa window work
 *   mode change    set_screen() from adapt_to_video_mode()
 *
 * Unsynchronised, that is formally UB and has a concrete failure: click to
 * capture while a motion event is in flight, and reset() can clear the pin
 * state BETWEEN the motion handler's edge snapshot and its pin loop. The loop
 * then writes pin/pressure back afterwards, so the capture begins already
 * pinned with residual pressure -- a release on the user's first push.
 *
 * A leaf mutex is the whole fix, and it is safe precisely BECAUSE
 * EdgeReleaseTracker is dependency-free: it calls nothing, so this lock can
 * never invert against another. The two rules that keep it that way:
 *
 *   1. Never call out while holding it -- in particular not
 *      request_edge_release_on_main_thread(), which can block on the main
 *      thread. Copy what you need out, unlock, then act.
 *   2. Keep the guarded region to tracker state only.
 *
 * Cost is irrelevant here: this is UI state touched at most a few thousand
 * times a second, not a hot path.
 */
static SDL_Mutex *edge_release_lock = NULL;

static inline void edge_release_lock_acquire(void)
{
	if (edge_release_lock) SDL_LockMutex(edge_release_lock);
}

static inline void edge_release_lock_release(void)
{
	if (edge_release_lock) SDL_UnlockMutex(edge_release_lock);
}

/* Set while a release has been queued to the main thread but not yet applied.
 *
 * Without it the redraw thread keeps feeding motion after break-through --
 * mouse_grabbed only flips inside the main-thread callback -- so if that thread
 * is stalled (a live window resize runs a modal event-tracking loop for as long
 * as the user holds the mouse), continued pushing queues a SECOND release. The
 * second callback then warps the host pointer again, teleporting it back to the
 * guest edge after the user has already moved on. The generation check does not
 * help: both requests carry the same generation. */
static bool edge_release_pending = false;

static void reset_motion_accumulators(void)
{
	motion_accum_x.reset();
	motion_accum_y.reset();
	motion_trace_reset_segment();
}

// NS_INPUT_MOTION_TRACE=1 -- reports where captured-mouse motion goes over a
// whole drag rather than sampling one event.
//
//   scale          = abs(raw travel) / abs(converted travel)
//   err            = current sent position - converted position
//   maxerr         = largest absolute position error seen during the drag
//   legacy_maxerr  = the same maximum for the PRE-FIX path
//   subpx          = per-axis share of nonzero converted deltas whose |delta| < 1
//   queue_us        = SDL event generation-to-dequeue age (average / maximum)
//
// The accumulator preserves signed position, not absolute path length: two
// sub-pixel moves in opposite directions may correctly cancel without emitting
// a whole pixel. Therefore the sound invariant is |sent_position -
// converted_position| < 1 at every event. `maxerr` measures that invariant and
// remains valid through arbitrary direction changes.
//
// `legacy_maxerr` is a SAME-RUN in-tree control: it replays exactly what the old
// code did for valid SDL deltas -- truncate the raw, unconverted float per event.
// `subpx` guards the measurement itself: an axis with few sub-pixel converted
// events did not exercise the accumulator's truncation seam. This must measure
// `conv`, not `raw`, because render-coordinate conversion can itself create the
// fraction. Non-finite or absurd events are counted as invalid and excluded
// instead of invoking an undefined float-to-int conversion in the diagnostic.
static bool motion_trace_on = false;
static double mt_raw_x, mt_raw_y, mt_conv_x, mt_conv_y;
static double mt_conv_pos_x, mt_conv_pos_y;
static double mt_sent_pos_x, mt_sent_pos_y;
static double mt_legacy_pos_x, mt_legacy_pos_y;
static double mt_maxerr_x, mt_maxerr_y;
static double mt_legacy_maxerr_x, mt_legacy_maxerr_y;
static long mt_events, mt_valid_events, mt_moved_x, mt_moved_y;
static long mt_subpx_x, mt_subpx_y, mt_invalid_events;
static long mt_segments;
static uint64_t mt_queue_ns_total, mt_queue_ns_max, mt_queue_samples;
static bool mt_segment_active;
// Counted separately so an empty grabbed-path measurement can be told apart
// from "no host motion ever arrived" -- absence of a marker is not a measured
// zero, and these two have completely different diagnoses.
static long mt_ungrabbed_events;
/* #431: the ungrabbed (absolute) path is the ONLY one `hardcursor` can use, since
 * hardcursor disables grab entirely. Counting events alone cannot distinguish
 * "we never told the guest where the pointer is" from "we told it and the guest
 * cursor did not follow" -- so record the extremes we HAND to the guest, next to
 * the extremes the guest's own cursor reaches. If the sent range spans the screen
 * and the ADB range does not, the loss is inside the ADB transport, not here. */
static float mt_abs_min_x = 1e9f, mt_abs_max_x = -1e9f;
static float mt_abs_min_y = 1e9f, mt_abs_max_y = -1e9f;
static int mt_adb_min_x = 0x7fffffff, mt_adb_max_x = -0x7fffffff;
static int mt_adb_min_y = 0x7fffffff, mt_adb_max_y = -0x7fffffff;
/* Count the observations that were actually VALID. ADBGetGuestCursor returns
 * false until the guest has been seen at least once, leaving the out-params
 * untouched -- so ignoring its return renders "never observed" and "observed at
 * (0,0)" identical, and the range prints a confident [0..0] either way. That is
 * a false zero, not a measurement. */
static long mt_guest_samples = 0;

static std::mutex s_motion_trace_mutex;

void SDLVideoRecordAbsoluteMotionTrace(int target_x, int target_y)
{
	if (!motion_trace_on)
		return;
	std::lock_guard<std::mutex> lock(s_motion_trace_mutex);
	mt_ungrabbed_events++;
	mt_abs_min_x = fminf(mt_abs_min_x, (float)target_x);
	mt_abs_max_x = fmaxf(mt_abs_max_x, (float)target_x);
	mt_abs_min_y = fminf(mt_abs_min_y, (float)target_y);
	mt_abs_max_y = fmaxf(mt_abs_max_y, (float)target_y);
	// Read back where the guest's pointer actually is. Sampled right after the
	// send, so it lags by design -- the RANGE over a whole session is what
	// carries the signal, not any single sample.
	int ax = 0, ay = 0;
	uint32 aseq = 0;
	if (!ADBGetGuestCursor(&ax, &ay, &aseq))
		return;
	mt_guest_samples++;
	if (ax < mt_adb_min_x) mt_adb_min_x = ax;
	if (ax > mt_adb_max_x) mt_adb_max_x = ax;
	if (ay < mt_adb_min_y) mt_adb_min_y = ay;
	if (ay > mt_adb_max_y) mt_adb_max_y = ay;
}

static void motion_trace_reset_segment(void)
{
	if (!motion_trace_on)
		return;
	std::lock_guard<std::mutex> lock(s_motion_trace_mutex);
	if (!mt_segment_active)
		return;
	mt_conv_pos_x = mt_conv_pos_y = 0.0;
	mt_sent_pos_x = mt_sent_pos_y = 0.0;
	mt_legacy_pos_x = mt_legacy_pos_y = 0.0;
	mt_segment_active = false;
}

static void motion_trace_axis(float conv, int sent, int legacy,
                              double &conv_pos, double &sent_pos, double &legacy_pos,
                              double &maxerr, double &legacy_maxerr)
{
	conv_pos += conv;
	sent_pos += sent;
	legacy_pos += legacy;
	maxerr = fmax(maxerr, fabs(sent_pos - conv_pos));
	legacy_maxerr = fmax(legacy_maxerr, fabs(legacy_pos - conv_pos));
}

static void motion_trace_report(void)
{
	if (!mt_events) {
		long ungrabbed_events = 0;
		long guest_samples = 0;
		float abs_min_x = 0.0f, abs_max_x = 0.0f;
		float abs_min_y = 0.0f, abs_max_y = 0.0f;
		int adb_min_x = 0, adb_max_x = 0, adb_min_y = 0, adb_max_y = 0;
		{
			std::lock_guard<std::mutex> lock(s_motion_trace_mutex);
			ungrabbed_events = mt_ungrabbed_events;
			if (motion_trace_on && mt_ungrabbed_events) {
				/* One last sample: the per-event samples are all taken immediately
				 * after a send, so they systematically miss the convergence that
				 * happens during the settle AFTER the final target. */
				int fx = 0, fy = 0; uint32 fseq = 0;
				if (ADBGetGuestCursor(&fx, &fy, &fseq)) {
					mt_guest_samples++;
					if (fx < mt_adb_min_x) mt_adb_min_x = fx;
					if (fx > mt_adb_max_x) mt_adb_max_x = fx;
					if (fy < mt_adb_min_y) mt_adb_min_y = fy;
					if (fy > mt_adb_max_y) mt_adb_max_y = fy;
				}
				guest_samples = mt_guest_samples;
				abs_min_x = mt_abs_min_x;
				abs_max_x = mt_abs_max_x;
				abs_min_y = mt_abs_min_y;
				abs_max_y = mt_abs_max_y;
				adb_min_x = mt_adb_min_x;
				adb_max_x = mt_adb_max_x;
				adb_min_y = mt_adb_min_y;
				adb_max_y = mt_adb_max_y;
			}
		}
		if (motion_trace_on)
			fprintf(stderr, "[MOTION] no grabbed-path motion recorded "
			                "(ungrabbed motion events seen: %ld)\n", ungrabbed_events);
		if (motion_trace_on && ungrabbed_events) {
			if (!guest_samples) {
				fprintf(stderr, "[MOTION] absolute path: sent x=[%.1f..%.1f] y=[%.1f..%.1f] -> "
				        "guest cursor NEVER OBSERVED (0 valid samples; the guest-cursor "
				        "feed never published, so no conclusion about where the cursor "
				        "went can be drawn from this run)\n",
				        abs_min_x, abs_max_x, abs_min_y, abs_max_y);
			} else {
				fprintf(stderr, "[MOTION] absolute path: sent x=[%.1f..%.1f] y=[%.1f..%.1f] -> "
				        "guest cursor reached x=[%d..%d] y=[%d..%d] over %ld valid samples%s\n",
				        abs_min_x, abs_max_x, abs_min_y, abs_max_y,
				        adb_min_x, adb_max_x, adb_min_y, adb_max_y,
				        guest_samples,
				        (adb_max_x - adb_min_x) < (int)(abs_max_x - abs_min_x) / 2
				            ? "  <-- the guest cursor covered less than half the range we sent"
				            : "");
			}
		}
		return;
	}
	double cx = mt_conv_x > 0.0 ? mt_raw_x    / mt_conv_x : 0.0;
	double cy = mt_conv_y > 0.0 ? mt_raw_y    / mt_conv_y : 0.0;
	const double queue_avg_us = mt_queue_samples
		? (double)mt_queue_ns_total / (double)mt_queue_samples / 1000.0 : 0.0;
	const double queue_max_us = (double)mt_queue_ns_max / 1000.0;
	fprintf(stderr, "[MOTION] n=%ld valid=%ld segments=%ld raw=(%.1f,%.1f) conv=(%.1f,%.1f) "
	                "scale=(%.2f,%.2f) moved=(%ld,%ld) subpx=(%.2f,%.2f) "
	                "pos=(%.1f,%.1f) sent=(%.0f,%.0f) err=(%.3f,%.3f) "
	                "maxerr=(%.3f,%.3f) legacy_maxerr=(%.3f,%.3f) "
	                "queue_us=(avg=%.1f,max=%.1f) invalid=%ld\n",
	        mt_events, mt_valid_events, mt_segments,
	        mt_raw_x, mt_raw_y, mt_conv_x, mt_conv_y, cx, cy, mt_moved_x, mt_moved_y,
	        mt_moved_x ? (double)mt_subpx_x / (double)mt_moved_x : 0.0,
	        mt_moved_y ? (double)mt_subpx_y / (double)mt_moved_y : 0.0,
	        mt_conv_pos_x, mt_conv_pos_y, mt_sent_pos_x, mt_sent_pos_y,
	        mt_sent_pos_x - mt_conv_pos_x, mt_sent_pos_y - mt_conv_pos_y,
	        mt_maxerr_x, mt_maxerr_y, mt_legacy_maxerr_x, mt_legacy_maxerr_y,
	        queue_avg_us, queue_max_us,
	        mt_invalid_events);
}

static void motion_trace_record(uint64_t event_timestamp_ns,
	                            float raw_x, float raw_y,
                                float conv_x, float conv_y, int sent_x, int sent_y)
{
	if (!motion_trace_on) return;
	mt_events++;
	const uint64_t now_ns = SDL_GetTicksNS();
	if (event_timestamp_ns && now_ns >= event_timestamp_ns) {
		const uint64_t queue_ns = now_ns - event_timestamp_ns;
		mt_queue_ns_total += queue_ns;
		mt_queue_ns_max = std::max(mt_queue_ns_max, queue_ns);
		mt_queue_samples++;
	}
	if (!std::isfinite(raw_x) || !std::isfinite(raw_y) ||
	    !std::isfinite(conv_x) || !std::isfinite(conv_y) ||
	    fabsf(raw_x) > MOTION_ACCUM_MAX_DELTA ||
	    fabsf(raw_y) > MOTION_ACCUM_MAX_DELTA ||
	    fabsf(conv_x) > MOTION_ACCUM_MAX_DELTA ||
	    fabsf(conv_y) > MOTION_ACCUM_MAX_DELTA) {
		mt_invalid_events++;
		if (mt_events % 240 == 0)
			motion_trace_report();
		return;
	}
	mt_valid_events++;
	if (!mt_segment_active) {
		mt_segment_active = true;
		mt_segments++;
	}

	mt_raw_x  += fabs(raw_x);   mt_raw_y  += fabs(raw_y);
	mt_conv_x += fabs(conv_x);  mt_conv_y += fabs(conv_y);
	// The pre-fix path: truncate the RAW float, per event, residue discarded.
	const int legacy_x = (int)raw_x;
	const int legacy_y = (int)raw_y;
	motion_trace_axis(conv_x, sent_x, legacy_x,
	                  mt_conv_pos_x, mt_sent_pos_x, mt_legacy_pos_x,
	                  mt_maxerr_x, mt_legacy_maxerr_x);
	motion_trace_axis(conv_y, sent_y, legacy_y,
	                  mt_conv_pos_y, mt_sent_pos_y, mt_legacy_pos_y,
	                  mt_maxerr_y, mt_legacy_maxerr_y);
	if (conv_x != 0.0f) {
		mt_moved_x++;
		if (fabsf(conv_x) < 1.0f) mt_subpx_x++;
	}
	if (conv_y != 0.0f) {
		mt_moved_y++;
		if (fabsf(conv_y) < 1.0f) mt_subpx_y++;
	}
	if (mt_events % 240 == 0)
		motion_trace_report();
}

static void motion_trace_init(void)
{
	const char *e = getenv("NS_INPUT_MOTION_TRACE");
	if (!e || !*e || !strcmp(e, "0")) return;
	motion_trace_on = true;
	atexit(motion_trace_report);
	fprintf(stderr, "[MOTION] tracing enabled\n");
}

#ifdef SHEEPSHAVER
// SDL3 applies this linear multiplier only while relative mouse mode is active,
// so absolute/ungrabbed motion remains byte-for-byte unchanged. Keep the prefs
// representation integral and format the SDL hint without locale-dependent
// floating-point punctuation.
static void init_mouse_grab_scale(void)
{
	const int requested = PrefsFindInt32("mousegrabscale");
	const int percent = std::max(25, std::min(requested, 400));
	if (percent != requested)
		fprintf(stderr, "[input] mousegrabscale %d%% is outside 25-400%%; using %d%%\n",
		        requested, percent);

	// Preserve SDL's documented environment override for advanced/container
	// users. Otherwise the SheepShaver preference supplies the hint.
	const char *env_scale = getenv(SDL_HINT_MOUSE_RELATIVE_SPEED_SCALE);
	if (env_scale && *env_scale) {
		fprintf(stderr, "[input] captured mouse scale=%s "
		                "(%s environment override; mousegrabscale=%d%% ignored)\n",
		        env_scale, SDL_HINT_MOUSE_RELATIVE_SPEED_SCALE, percent);
		return;
	}

	char scale[16];
	snprintf(scale, sizeof(scale), "%d.%02d", percent / 100, percent % 100);
	if (!SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SPEED_SCALE, scale)) {
		fprintf(stderr, "[input] could not set captured mouse scale=%s: %s\n",
		        scale, SDL_GetError());
		return;
	}
	fprintf(stderr, "[input] captured mouse scale=%s (mousegrabscale=%d%%)\n",
	        scale, percent);
}

// The RAMP, as distinct from mousegrabscale's flat multiplier. SDL3 leaves
// SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE at "0", so captured motion is raw deltas with
// no acceleration curve while every other window on the host gets one. The two
// compose -- SDL applies mousegrabscale AFTER the system scale -- so this is a
// separate axis of "how fast is the pointer", not a competing one.
//
// Default OFF on measurement, not taste: a hand-judged A/B at 150% found no
// perceptible difference (#416, 2026-07-29). It is still exposed, because a null
// result from one hand at one scale is not proof it does nothing for every mouse.
//
// The report line matters as much as the hint. Nothing previously logged whether the
// curve applied, and a hand-test that cannot distinguish "no effect" from "never
// armed" proves nothing either way -- that ambiguity is what made the A/B above
// interpretable when it came back null. Always report the EFFECTIVE value.
static void init_mouse_grab_ramp(void)
{
	// An explicit environment setting wins, matching SDL's own hint precedence and
	// the mousegrabscale override above, so a boot can be A/B'd without a rebuild.
	const char *env_ramp = getenv(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE);
	const bool from_env = env_ramp && *env_ramp;
	if (!from_env && PrefsFindBool("mousegrabramp"))
		SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "1");

	const char *sys = SDL_GetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE);
	const bool on = sys && *sys && strcmp(sys, "0");
	fprintf(stderr, "[input] captured mouse acceleration ramp: %s "
	        "(%s=%s%s; \"0\"/unset = raw deltas, host ramp NOT applied)\n",
	        on ? "HOST" : "none (flat)",
	        SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, (sys && *sys) ? sys : "unset",
	        from_env ? " environment override; mousegrabramp ignored" : "");
}

// Edge release, modelled on Parallels' "mouse pointer sticks at window edges":
// the pointer pauses at the edge, and only deliberate continued movement gets
// through. The two knobs are that pause (mouseedgedwell) and how hard you then
// have to push (mouseedgepush).
//
// Report the EFFECTIVE values, for the same reason init_mouse_grab_ramp does: a
// hand-judged gesture that cannot be told apart from "never armed" proves
// nothing, and this feature can ONLY be judged by hand.
static void init_edge_release(void)
{
	if (!edge_release_lock)
		edge_release_lock = SDL_CreateMutex();
	const bool on = PrefsFindBool("mouseedgerelease");
	// Bounds exist to keep a typo from making the feature un-diagnosable rather
	// than to express a supported range. Above ~5s of dwell the pointer looks
	// broken rather than sticky, and a push threshold beyond a screen's width of
	// travel cannot be reached at all -- both would present as "the gesture does
	// nothing", which is the hardest state to tell apart from a wiring fault.
	const int dwell = std::max(0, std::min(PrefsFindInt32("mouseedgedwell"), 5000));
	const int push = std::max(1, std::min(PrefsFindInt32("mouseedgepush"), 10000));
	edge_release_lock_acquire();
	edge_release.configure(on, dwell, push, kEdgeAll);
	edge_release_lock_release();
	fprintf(stderr, "[input] captured-pointer edge release: %s "
	        "(mouseedgedwell=%dms mouseedgepush=%dpx; Ctrl-F5 always releases)\n",
	        on ? "ON" : "off", dwell, push);
}
#endif

void driver_base::adapt_to_video_mode() {
	HostMouseSetRelMode(mouse_grabbed);
	// A mode change moves the edges. Without this the modelled pointer could
	// sit outside the new screen, permanently "against" an edge that is gone.
	edge_release_lock_acquire();
	edge_release.set_screen(VIDEO_MODE_X, VIDEO_MODE_Y);
	edge_release_lock_release();
	// The render scale changes with the mode, so a residue measured against the
	// old one is meaningless.
	reset_motion_accumulators();

	// Init blitting routines
	if (!s) return;
	const SDL_PixelFormatDetails *f = SDL_GetPixelFormatDetails(s->format);
	VisualFormat visualFormat;
	visualFormat.depth = sdl_depth_of_video_depth(VIDEO_MODE_DEPTH);
	visualFormat.Rmask = f->Rmask;
	visualFormat.Gmask = f->Gmask;
	visualFormat.Bmask = f->Bmask;
	Screen_blitter_init(visualFormat, true, mac_depth_of_video_depth(VIDEO_MODE_DEPTH));

	// Load gray ramp to 8->16/32 expand map
	if (!IsDirectMode(mode))
		for (int i=0; i<256; i++)
			ExpandMap[i] = SDL_MapRGB(f, NULL, i, i, i);


	bool hardware_cursor = false;
#ifdef SHEEPSHAVER
	hardware_cursor = video_can_change_cursor();
	run_sdl_main_sync([hardware_cursor]() {
		if (hardware_cursor) {
			// Create cursor
			if ((sdl_cursor = MagCursor(false)) != NULL) {
				SDL_SetCursor(sdl_cursor);
			}
		}
		hardware_cursor ? SDL_ShowCursor() : SDL_HideCursor();
	});
	// Tell the video driver there's a change in cursor type
	if (private_data)
		private_data->cursorHardware = hardware_cursor;
#else
	run_sdl_main_sync([hardware_cursor]() {
		hardware_cursor ? SDL_ShowCursor() : SDL_HideCursor();
	});
#endif
	SDL_LockMutex(sdl_update_video_mutex);
	sdl_update_video_rect.x = 0;
	sdl_update_video_rect.y = 0;
	sdl_update_video_rect.w = VIDEO_MODE_X;
	sdl_update_video_rect.h = VIDEO_MODE_Y;
	SDL_UnlockMutex(sdl_update_video_mutex);
	
	// Set window name/class
	set_window_name();

	// Everything went well
	init_ok = true;
}

driver_base::~driver_base()
{
	ungrab_mouse();
	restore_mouse_accel();

	disable_refresh_driven_present();
	s_native_bar0_staging = false;
	s_ati_native_scanout_active = false;
	s_ati_texture_resync_needed = false;
	s_ati_guest_width.store(0, std::memory_order_release);
	s_ati_guest_height.store(0, std::memory_order_release);
	s_ati_host_width.store(0, std::memory_order_release);
	s_ati_host_height.store(0, std::memory_order_release);
	// Only tear down surfaces/textures here; keep sdl_window and sdl_renderer
	// alive across mode-switch reopens so init_sdl_video() can evaluate
	// ns_should_recreate_sdl_window() (e.g. preserving manual-choice frames).
	// Final window/renderer teardown runs in VideoExit() via shutdown_sdl_video().
	delete_sdl_video_surfaces();
#ifdef SHEEPSHAVER
	if (console_frame_enabled())
		invalidate_console_frame();
#endif

	if (owns_buffer && the_buffer != NULL && the_buffer != VM_MAP_FAILED) {
		D(bug(" releasing the_buffer at %p (%d bytes)\n", the_buffer, the_buffer_size));
		vm_release_framebuffer(the_buffer, the_buffer_size);
	}
	owns_buffer = false;
	the_buffer = NULL;

	// Free frame buffer(s)
	if (!use_vosf) {
		if (the_buffer_copy) {
			free(the_buffer_copy);
			the_buffer_copy = NULL;
		}
	}
#ifdef ENABLE_VOSF
	else {
		if (the_buffer_copy) {
			D(bug(" freeing the_buffer_copy at %p\n", the_buffer_copy));
			free(the_buffer_copy);
			the_buffer_copy = NULL;
		}

		// Deinitialize VOSF
		video_vosf_exit();
	}
#endif

	run_sdl_main_sync([]() {
		SDL_ShowCursor();
	});
}

// Palette has changed
void driver_base::update_palette(void)
{
	const VIDEO_MODE &mode = monitor.get_current_mode();

	if ((int)VIDEO_MODE_DEPTH <= VIDEO_DEPTH_8BIT) {
		SDL_SetSurfacePalette(s, sdl_palette);
		SDL_LockMutex(sdl_update_video_mutex);
		sdl_update_video_rect.x = 0;
		sdl_update_video_rect.y = 0;
		sdl_update_video_rect.w = VIDEO_MODE_X;
		sdl_update_video_rect.h = VIDEO_MODE_Y;
		SDL_UnlockMutex(sdl_update_video_mutex);
	}
}

// Disable mouse acceleration
void driver_base::disable_mouse_accel(void)
{
}

// Restore mouse acceleration to original value
void driver_base::restore_mouse_accel(void)
{
}

// Toggle mouse grab
void driver_base::toggle_mouse_grab(void)
{
	if (mouse_grabbed)
		ungrab_mouse();
	else
		grab_mouse();
}

static void update_mouse_grab()
{
	const bool want = mouse_grabbed;
	run_sdl_main_sync([want]() {
		if (sdl_window)
			SDL_SetWindowRelativeMouseMode(sdl_window, want);
	});
}

// Sync keyboard grab to match current mouse grab state.
// Prevents host keyboard shortcuts (e.g. Cmd-Tab on macOS, Super on Linux)
// from firing while the emulator has mouse focus.
// Source: https://github.com/robxnano/macemu/commit/e2a210ef3d7e6bf8d78323570f8c3b3ba4f8c037
static void update_keyboard_grab()
{
	const bool want = mouse_grabbed;
	run_sdl_main_sync([want]() {
		if (sdl_window)
			SDL_SetWindowKeyboardGrab(sdl_window, want);
	});
}

// Where the modelled pointer starts when capture begins. The host pointer is
// still at its last absolute position at this instant (relative mode has not
// been entered yet), and for click-to-capture that is exactly the click -- so
// it is the best available estimate of where the guest cursor is. Seeding at a
// fixed point instead would start some captures one push away from releasing.
static void seed_edge_release_from_host_pointer(int screen_w, int screen_h)
{
	float wx = 0.0f, wy = 0.0f;
	SDL_GetMouseState(&wx, &wy);
	// Window coordinates are not guest coordinates whenever the renderer scales
	// or letterboxes, and the tracker reasons entirely in guest pixels because
	// that is the space the guest cursor arrives in. Converting here keeps the
	// two spaces from being silently mixed at the one point they meet.
	float gx = wx, gy = wy;
	if (sdl_renderer)
		SDL_RenderCoordinatesFromWindow(sdl_renderer, wx, wy, &gx, &gy);
	edge_release_lock_acquire();
	edge_release.reset(screen_w, screen_h, (int)gx, (int)gy, SDL_GetTicks());
	edge_release_buttons = 0;
	edge_release_vnc_buttons = 0;
	edge_release_pending = false;   /* a fresh capture owes no queued release */
	edge_release_lock_release();
}

// Grab mouse, switch to relative mouse mode
void driver_base::grab_mouse(void)
{
	if (ns_input_lockout_enabled()) return;		// never grab when NS_INPUT_LOCKOUT is set
	if (!mouse_grabbed) {
		mouse_grabbed = true;
		s_sdl3_mouse_grabbed.store(true, std::memory_order_release);
#ifdef SHEEPSHAVER
		ns_guest_settings_set_live_flag(NS_GS_FLAG_MOUSE_GRABBED, 1);
#endif
		seed_edge_release_from_host_pointer(VIDEO_MODE_X, VIDEO_MODE_Y);
		reset_motion_accumulators();	// no phantom jump from a stale fraction
		if (motion_trace_on) fprintf(stderr, "[MOTION] grab ON\n");
		update_mouse_grab();
		update_keyboard_grab();
		set_window_name();
		disable_mouse_accel();
		HostMouseSetRelMode(true);
	}
}

// Ungrab mouse, switch to absolute mouse mode
void driver_base::ungrab_mouse(void)
{
	if (mouse_grabbed) {
		mouse_grabbed = false;
		s_sdl3_mouse_grabbed.store(false, std::memory_order_release);
#ifdef SHEEPSHAVER
		ns_guest_settings_set_live_flag(NS_GS_FLAG_MOUSE_GRABBED, 0);
#endif
		reset_motion_accumulators();
		if (motion_trace_on) fprintf(stderr, "[MOTION] grab OFF\n");
		update_mouse_grab();
		update_keyboard_grab();
		set_window_name();
		restore_mouse_accel();
		HostMouseSetRelMode(false);
	}
}

// Mouse capture changes relative mode, keyboard grab, and the native window
// title. Cocoa requires those window operations on the application main thread.
static void apply_mouse_grab_on_main_thread(bool want, const char *source)
{
	if (!drv || !sdl_window)
		return;

	const bool was_grabbed = mouse_grabbed;
	if (want)
		drv->grab_mouse();
	else
		drv->ungrab_mouse();

	if (mouse_grabbed != was_grabbed)
		fprintf(stderr, "[input] mouse capture=%s source=%s\n",
		        mouse_grabbed ? "ON" : "OFF", source);
}

struct mouse_grab_request {
	uint32_t generation;
	bool want;
	const char *source;
};

static void SDLCALL apply_queued_mouse_grab_on_main(void *userdata)
{
	mouse_grab_request *request = static_cast<mouse_grab_request *>(userdata);
	const uint64_t now = s_refresh_present_generation.load(std::memory_order_acquire);
	if (request->generation == now)
		apply_mouse_grab_on_main_thread(request->want, request->source);
	else
		/* #1128: this drop was silent, and it is not harmless. Grab is what re-asserts
		 * HostMouseSetRelMode(true), and only on a TRANSITION -- so a skipped request can
		 * leave mouse_grabbed and adb.cpp's relative_mouse disagreeing indefinitely, which
		 * reads downstream as a frozen pointer with a perfectly healthy host-side trace.
		 * Name the skip instead of leaving it to be inferred. */
		fprintf(stderr, "[input] mouse grab request DROPPED (want=%s source=%s; queued at "
		        "present-generation %llu, now %llu) -- relative mode NOT re-asserted\n",
		        request->want ? "ON" : "OFF", request->source,
		        (unsigned long long)request->generation, (unsigned long long)now);
	delete request;
}

static bool request_mouse_grab_on_main_thread(bool want, const char *source)
{
	mouse_grab_request *request = new mouse_grab_request{
		s_refresh_present_generation.load(std::memory_order_acquire), want, source
	};
	if (SDL_RunOnMainThread(apply_queued_mouse_grab_on_main, request, false))
		return true;

	delete request;
	fprintf(stderr, "[input] ERROR: failed to schedule mouse capture=%s source=%s: %s\n",
	        want ? "ON" : "OFF", source, SDL_GetError());
	return false;
}

// Edge release has to do two main-thread things in order: leave relative mode,
// THEN place the host pointer at the edge the gesture broke through. Warping
// first would be discarded -- a warp means nothing while relative mode owns the
// pointer -- and the pointer would reappear wherever the capture started, which
// is precisely the discontinuity this feature exists to avoid.
// The guest position travels WITH the request rather than being read from the
// tracker on the main thread: by the time the callback runs, the user may have
// pushed further and the tracker moved on, and the warp must land where the
// gesture actually broke through. The generation mirrors the mouse-grab request
// above -- a driver teardown between queue and dispatch invalidates the window
// and renderer this callback would otherwise use.
struct edge_release_request {
	uint32_t generation;
	int guest_x, guest_y;
	unsigned edge;          /* which edge broke through; see the warp below */
};

static void SDLCALL apply_edge_release_on_main(void *userdata)
{
	edge_release_request *request = static_cast<edge_release_request *>(userdata);
	/* Cleared unconditionally, INCLUDING when the generation check below drops
	 * the request: a dropped release must not leave the gesture permanently
	 * suppressed. reset() also clears it on the next capture, but relying on
	 * that alone would mean one stale generation disables the feature until the
	 * user re-grabs. */
	edge_release_lock_acquire();
	edge_release_pending = false;
	edge_release_lock_release();
	if (request->generation ==
	        s_refresh_present_generation.load(std::memory_order_acquire)) {
		apply_mouse_grab_on_main_thread(false, "edge-release");
		if (sdl_window) {
			/* Convert the guest position to window space for the axis the user
			 * did NOT push through -- that is where along the edge they left,
			 * and it should be preserved. */
			float wx = (float)request->guest_x, wy = (float)request->guest_y;
			if (sdl_renderer)
				SDL_RenderCoordinatesToWindow(sdl_renderer,
				                              (float)request->guest_x,
				                              (float)request->guest_y, &wx, &wy);

			/* ...then SNAP the pushed-through axis to the real window edge.
			 *
			 * The conversion alone lands in the wrong place, in two different
			 * ways (#577):
			 *
			 *  - LETTERBOXING. With a logical-presentation renderer fitting a
			 *    4:3 guest into a 16:9 window, guest x=0 maps to window
			 *    x=bar_width -- tens or hundreds of points INSIDE the window.
			 *    The user pushed the pointer out of the window; handing it back
			 *    in the middle of a black bar is not "where they left".
			 *  - LAST-PIXEL vs BOUNDARY. Guest 639 is the last PIXEL of a
			 *    640-wide screen, so it maps to (639+something)*scale, which is
			 *    up to one scaled pixel short of the window's right edge, while
			 *    guest 0 maps exactly onto the left. That asymmetry is felt:
			 *    exiting left works and exiting right does not quite.
			 *
			 * Snapping fixes both, and it is also what makes the gesture
			 * continuous -- the pointer reappears against the edge it came
			 * through, so the same push that broke through carries it on out.
			 */
			int ww = 0, wh = 0;
			SDL_GetWindowSize(sdl_window, &ww, &wh);
			edge_release_warp_point(request->edge, wx, wy, ww, wh, &wx, &wy);
			SDL_WarpMouseInWindow(sdl_window, wx, wy);
		}
	}
	delete request;
}

static void request_edge_release_on_main_thread(int guest_x, int guest_y, unsigned edge)
{
	edge_release_request *request = new edge_release_request{
		s_refresh_present_generation.load(std::memory_order_acquire), guest_x, guest_y, edge
	};
	if (!SDL_RunOnMainThread(apply_edge_release_on_main, request, false)) {
		delete request;
		fprintf(stderr, "[input] ERROR: failed to schedule edge release: %s\n",
		        SDL_GetError());
	}
}

bool ns_input_lockout_enabled()
{
	return s_input_lockout.enabled();
}

void ns_input_lockout_set(bool enabled)
{
	if (s_input_lockout.set(enabled)) {
		suppress_capture_click_release.store(false, std::memory_order_release);
		suppress_hotkey_f5_release.store(false, std::memory_order_release);
		if (SDL_WasInit(SDL_INIT_VIDEO))
			request_mouse_grab_on_main_thread(false, "input-lockout");
	}
}

// C2.0 RPC reaches this function from the redraw thread. Keep the public seam
// asynchronous: the RPC gets its ACK immediately, while the log marker records
// that the native main-thread transition really completed.
bool SDLVideoRequestMouseGrab(bool want)
{
	return request_mouse_grab_on_main_thread(want, "rpc");
}

bool SDLVideoIsMouseGrabbed(void)
{
	return s_sdl3_mouse_grabbed.load(std::memory_order_acquire);
}

bool SDLVideoIsWindowFocused(void)
{
	return s_sdl3_window_focused.load(std::memory_order_acquire);
}

void SDLVideoConvertHostPointToGuest(int *x, int *y)
{
	if (!x || !y)
		return;
	int host_width = 0, host_height = 0;
	ati_published_host_extent(host_width, host_height);
	if (host_width > 0 && host_height > 0)
		ati_host_to_guest_point(*x, *y, host_width, host_height);
}

uint64_t ns_sdl3_present_frame_count(void)
{
	return s_sdl3_present_frame_count.load(std::memory_order_acquire);
}

struct native_window_visibility_request {
	uint32_t generation;
	bool visible;
};

static void show_and_raise_window_on_main(SDL_Window *window)
{
	// Show/raise alone leaves a minimized Machine window in the Dock. Restore
	// only that state: SDL_RestoreWindow also unmaximizes maximized windows.
	if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED)
		SDL_RestoreWindow(window);
	SDL_ShowWindow(window);
	SDL_RaiseWindow(window);
}

static void SDLCALL apply_native_window_visibility_on_main(void *userdata)
{
	native_window_visibility_request *request =
		static_cast<native_window_visibility_request *>(userdata);
	if (request->generation ==
	        s_refresh_present_generation.load(std::memory_order_acquire) && sdl_window) {
		if (request->visible) {
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
			ensure_managed_chrome_installed_on_main(sdl_window);
#endif
			show_and_raise_window_on_main(sdl_window);
		} else {
			SDL_HideWindow(sdl_window);
		}
		fprintf(stderr, "[VIDEO] native fallback window %s\n",
		        request->visible ? "shown" : "hidden");
	}
	delete request;
}

// RPC is dispatched by the redraw thread, while Cocoa window visibility is a
// main-thread operation. Queue the transition and retain the requested state
// so a later guest mode change recreates the SDL window with the same policy.
bool SDLVideoRequestWindowVisible(bool visible)
{
	s_native_window_visible.store(visible, std::memory_order_release);
	native_window_visibility_request *request = new(std::nothrow)
		native_window_visibility_request{
			s_refresh_present_generation.load(std::memory_order_acquire), visible
		};
	if (!request)
		return false;
	if (!SDL_RunOnMainThread(apply_native_window_visibility_on_main, request, false)) {
		delete request;
		fprintf(stderr, "[VIDEO] failed to schedule native fallback visibility: %s\n",
		        SDL_GetError());
		return false;
	}
	return true;
}

bool SDLVideoGetWindowFrame(int *x, int *y, int *w, int *h, bool *position_valid, bool *fullscreen,
                              int *display_w, int *display_h)
{
	if (!x || !y || !w || !h || !position_valid || !fullscreen)
		return false;
	bool ok = false;
	if (!run_sdl_main_sync([&]() {
		if (!sdl_window)
			return;
		int wx = 0, wy = 0, px = 0, py = 0;
		SDL_GetWindowSize(sdl_window, &wx, &wy);
		*w = wx;
		*h = wy;
		*fullscreen = is_fullscreen(sdl_window);
		if (!sdl_video_driver_is_wayland() && SDL_GetWindowPosition(sdl_window, &px, &py)) {
			*x = px;
			*y = py;
			*position_valid = true;
		} else {
			*x = 0;
			*y = 0;
			*position_valid = false;
		}
		if (display_w || display_h) {
			SDL_Rect rect = { 0, 0, 0, 0 };
			const SDL_DisplayID display_id = SDL_GetDisplayForWindow(sdl_window);
			if (display_id && (SDL_GetDisplayUsableBounds(display_id, &rect) ||
			                   SDL_GetDisplayBounds(display_id, &rect))) {
				if (display_w) *display_w = rect.w;
				if (display_h) *display_h = rect.h;
			} else {
				if (display_w) *display_w = 0;
				if (display_h) *display_h = 0;
			}
		}
		ok = true;
	})) {
		return false;
	}
	return ok;
}

bool SDLVideoSetWindowFrame(int x, int y, int w, int h, bool set_pos)
{
	const int clamped_w = std::max(320, std::min(w > 0 ? w : 640, 8192));
	const int clamped_h = std::max(240, std::min(h > 0 ? h : 480, 8192));
	bool ok = false;
	if (!run_sdl_main_sync([&]() {
		if (!sdl_window)
			return;
		if (!is_fullscreen(sdl_window)) {
			suppress_programmatic_resize_echoes();
			s_ati_window_fit_echo.record_fit([&](int &actual_w, int &actual_h, uint64_t &started) {
				started = SDL_GetTicksNS();
				if (set_window_content_size_on_main(sdl_window, clamped_w, clamped_h))
					SDL_GetWindowSize(sdl_window, &actual_w, &actual_h);
			});
			if (set_pos && !sdl_video_driver_is_wayland())
				SDL_SetWindowPosition(sdl_window, x, y);
			SDL_SyncWindow(sdl_window);
		}
		ok = true;
	})) {
		return false;
	}
	return ok;
}

bool SDLVideoSetFullscreen(int want)
{
	if (want < -1 || want > 1)
		return false;
	static int s_pre_fs_w = 0;
	static int s_pre_fs_h = 0;
	bool ok = false;
	if (!run_sdl_main_sync([want, &ok]() {
		if (!sdl_window)
			return;
		const bool currently_fs = is_fullscreen(sdl_window);
		const bool enter = (want == -1) ? !currently_fs : (want != 0);
		if (enter == currently_fs) {
			ok = true;
			return;
		}
		int pre_guest_w = 0, pre_guest_h = 0;
		if (enter) {
			SDL_GetWindowSize(sdl_window, &s_pre_fs_w, &s_pre_fs_h);
			current_guest_dimensions(&pre_guest_w, &pre_guest_h);
		}
		suppress_programmatic_resize_echoes();
		if (SDL_SetWindowFullscreen(sdl_window, enter)) {
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
			if (s_seamless_enabled) {
				s_seamless_in_fullscreen.store(enter, std::memory_order_release);
				if (enter) {
					s_seamless_last_mouse_ignore = 0;
					s_seamless_mouse_ignored.store(false, std::memory_order_release);
					ns_macosx_seamless_status_item_set(NULL, false, NULL, NULL);
					ns_restore_window_opaque(sdl_window);
					if (sdl_texture)
						SDL_SetTextureBlendMode(sdl_texture, SDL_BLENDMODE_NONE);
				}
			}
			if (!enter && !s_seamless_enabled)
				SDL_SetWindowResizable(sdl_window, true);
#else
			if (!enter)
				SDL_SetWindowResizable(sdl_window, true);
#endif
			display_type = enter ? DISPLAY_SCREEN : DISPLAY_WINDOW;
			// Flush SDL's asynchronous Cocoa Spaces transition before updating
			// toolbar chrome or restoring pre-fullscreen content size; otherwise
			// NSWindowStyleMaskFullScreen is still set and SDL overwrites the size.
			SDL_SyncWindow(sdl_window);
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
			if (s_seamless_enabled && !enter) {
				if (native_sdl3_chrome_enabled())
					ns_macosx_chrome_set_seamless(true);
				SDL_SetWindowResizable(sdl_window, false);
				SDL_SetWindowBordered(sdl_window, false);
				SDL_SyncWindow(sdl_window);
				make_window_transparent(sdl_window);
				if (sdl_texture)
					SDL_SetTextureBlendMode(sdl_texture, SDL_BLENDMODE_BLEND);
				seamless_status_item_sync_on_main(true);
			}
			if (native_sdl3_chrome_enabled())
				ns_macosx_chrome_set_fullscreen(enter);
#endif
#ifdef SHEEPSHAVER
			ns_guest_settings_set_live_flag(NS_GS_FLAG_FULLSCREEN, enter ? 1 : 0);
#endif
			if (!enter && s_pre_fs_w > 0 && s_pre_fs_h > 0) {
				set_window_content_size_on_main(sdl_window, s_pre_fs_w, s_pre_fs_h);
				SDL_SyncWindow(sdl_window);
			}
			int aspect_w = 0, aspect_h = 0;
#ifdef SHEEPSHAVER
			{
#if defined(SDL_PLATFORM_MACOS)
				const bool seamless_on = s_seamless_enabled.load(std::memory_order_acquire);
#else
				const bool seamless_on = false;
#endif
				int req_w = 0, req_h = 0;
				if (enter) {
					SDL_Rect bounds = {0, 0, 0, 0};
					const SDL_DisplayID display_id = SDL_GetDisplayForWindow(sdl_window);
					if (display_id)
						SDL_GetDisplayBounds(display_id, &bounds);
					if (NSDisplayFullscreenOnEnter(
							&s_fullscreen_mode_sync,
							console_managed(),
							seamless_on,
							dynamic_resize_enabled(),
							s_resolution_locked.load(std::memory_order_relaxed),
							pre_guest_w, pre_guest_h,
							bounds.w, bounds.h,
							&req_w, &req_h)) {
						VideoRequestDynamicMode(req_w, req_h);
					}
				} else {
					if (NSDisplayFullscreenOnExit(
							&s_fullscreen_mode_sync,
							console_managed(),
							&req_w, &req_h)) {
						VideoRequestDynamicMode(req_w, req_h);
						if (req_w > 0 && req_h > 0) {
							aspect_w = req_w;
							aspect_h = req_h;
						}
					}
				}
			}
#endif
			update_window_aspect_ratio_on_main(aspect_w, aspect_h);
			ok = true;
		}
	})) {
		return false;
	}
	return ok;
}

bool SDLVideoGetSeamless(void)
{
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	return s_seamless_enabled.load(std::memory_order_acquire);
#else
	return false;
#endif
}

bool SDLVideoSetSeamless(int want)
{
	if (want < -1 || want > 1)
		return false;
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	bool ok = false;
	if (!run_sdl_main_sync([want, &ok]() {
		if (!sdl_window || !sdl_renderer)
			return;
		const bool current = s_seamless_enabled.load(std::memory_order_acquire);
		const bool enter = (want == -1) ? !current : (want != 0);
		if (enter == current) {
			if (enter && !is_fullscreen(sdl_window))
				seamless_status_item_sync_on_main(true);
			update_window_aspect_ratio_on_main(0, 0);
			ok = true;
			return;
		}
		if (enter) {
			if (is_fullscreen(sdl_window)) {
				suppress_programmatic_resize_echoes();
				if (!SDL_SetWindowFullscreen(sdl_window, false))
					return;
				SDL_SyncWindow(sdl_window);
				display_type = DISPLAY_WINDOW;
				s_seamless_in_fullscreen.store(false, std::memory_order_release);
				ns_guest_settings_set_live_flag(NS_GS_FLAG_FULLSCREEN, 0);
				if (native_sdl3_chrome_enabled())
					ns_macosx_chrome_set_fullscreen(false);
			}
			const bool scale_nearest = PrefsFindBool("scale_nearest");
			LOCK_PALETTE;
			SDL_LockMutex(sdl_update_video_mutex);
			if (s_l5_iosurface_active) {
				const int tex_w = (host_surface && host_surface->w > 0)
				    ? host_surface->w
				    : (s_l5_slots[0].width > 0 ? s_l5_slots[0].width : 640);
				const int tex_h = (host_surface && host_surface->h > 0)
				    ? host_surface->h
				    : (s_l5_slots[0].height > 0 ? s_l5_slots[0].height : 480);
				SDL_Texture *stream_tex = SDL_CreateTexture(
				    sdl_renderer, SDL_PIXELFORMAT_ARGB8888,
				    SDL_TEXTUREACCESS_STREAMING, tex_w, tex_h);
				if (!stream_tex) {
					SDL_UnlockMutex(sdl_update_video_mutex);
					UNLOCK_PALETTE;
					return;
				}
				SDL_SetTextureBlendMode(stream_tex, SDL_BLENDMODE_BLEND);
				if (scale_nearest)
					SDL_SetTextureScaleMode(stream_tex, SDL_SCALEMODE_NEAREST);
				l5_destroy_slot_resources(s_l5_slots[0]);
				l5_destroy_slot_resources(s_l5_slots[1]);
				s_l5_iosurface_active = false;
				s_l5_active_slot = 0;
				s_l5_metrics_mode_iosurface.store(false, std::memory_order_release);
				sdl_texture = stream_tex;
			} else if (sdl_texture) {
				SDL_SetTextureBlendMode(sdl_texture, SDL_BLENDMODE_BLEND);
			}
			s_last_backlight_texture = NULL;
			s_seamless_mask.clear();
			s_seamless_collect_buf.clear();
			s_seamless_last_version = 0;
			s_seamless_last_ok = false;
			s_seamless_mask_w = 0;
			s_seamless_mask_h = 0;
			s_seamless_last_mouse_ignore = -1;
			s_seamless_mouse_ignored.store(false, std::memory_order_release);
			s_seamless_in_fullscreen.store(false, std::memory_order_release);
			seamless_reveal_reset_on_main(false);
			s_seamless_enabled.store(true, std::memory_order_release);
			if (host_surface && host_surface->w > 0 && host_surface->h > 0) {
				sdl_update_video_rect = {0, 0, host_surface->w, host_surface->h};
			}
			SDL_UnlockMutex(sdl_update_video_mutex);
			UNLOCK_PALETTE;

			suppress_programmatic_resize_echoes();
			if (native_sdl3_chrome_enabled())
				ns_macosx_chrome_set_seamless(true);
			SDL_SetWindowResizable(sdl_window, false);
			SDL_SetWindowBordered(sdl_window, false);
			SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
			SDL_SyncWindow(sdl_window);
			make_window_transparent(sdl_window);
			if (host_surface && host_surface->w > 0 && host_surface->h > 0) {
				const float mag = get_mag_rate();
				const int target_w = (int)(mag * host_surface->w);
				const int target_h = (int)(mag * host_surface->h);
				int cw = 0, ch = 0;
				SDL_GetWindowSize(sdl_window, &cw, &ch);
				if (target_w > 0 && target_h > 0 && (cw != target_w || ch != target_h)) {
					SDL_SetWindowSize(sdl_window, target_w, target_h);
					SDL_SyncWindow(sdl_window);
				}
			}
			seamless_status_item_sync_on_main(true);
			update_window_aspect_ratio_on_main(0, 0);
			ok = true;
		} else {
			ns_macosx_seamless_status_item_set(NULL, false, NULL, NULL);
			if (is_fullscreen(sdl_window)) {
				suppress_programmatic_resize_echoes();
				if (!SDL_SetWindowFullscreen(sdl_window, false))
					return;
				SDL_SyncWindow(sdl_window);
				display_type = DISPLAY_WINDOW;
				ns_guest_settings_set_live_flag(NS_GS_FLAG_FULLSCREEN, 0);
				if (native_sdl3_chrome_enabled())
					ns_macosx_chrome_set_fullscreen(false);
			}
			s_seamless_in_fullscreen.store(false, std::memory_order_release);
			suppress_programmatic_resize_echoes();
			ns_restore_window_opaque(sdl_window);
			SDL_SetWindowBordered(sdl_window, true);
			SDL_SetWindowResizable(sdl_window, true);
			SDL_SyncWindow(sdl_window);

			const bool scale_nearest = PrefsFindBool("scale_nearest");
			LOCK_PALETTE;
			SDL_LockMutex(sdl_update_video_mutex);
			s_seamless_enabled.store(false, std::memory_order_release);
			seamless_reveal_reset_on_main(true);
			s_seamless_mask.clear();
			s_seamless_collect_buf.clear();
			s_seamless_last_version = 0;
			s_seamless_last_ok = false;
			s_seamless_mask_w = 0;
			s_seamless_mask_h = 0;
			s_seamless_last_mouse_ignore = 0;
			s_seamless_mouse_ignored.store(false, std::memory_order_release);
			const int tex_w = (host_surface && host_surface->w > 0) ? host_surface->w : 0;
			const int tex_h = (host_surface && host_surface->h > 0) ? host_surface->h : 0;
			if (s_l5_iosurface_requested.load(std::memory_order_acquire) &&
			    !s_l5_iosurface_active && tex_w > 0 && tex_h > 0 &&
			    l5_create_double_buffer_slots(sdl_renderer, tex_w, tex_h, scale_nearest, s_l5_slots)) {
				if (sdl_texture)
					SDL_DestroyTexture(sdl_texture);
				s_l5_iosurface_active = true;
				s_l5_active_slot = 0;
				sdl_texture = s_l5_slots[0].texture;
				s_l5_metrics_mode_iosurface.store(true, std::memory_order_release);
			} else if (sdl_texture) {
				SDL_SetTextureBlendMode(sdl_texture, SDL_BLENDMODE_NONE);
			}
			s_last_backlight_texture = NULL;
			if (tex_w > 0 && tex_h > 0) {
				sdl_update_video_rect = {0, 0, tex_w, tex_h};
			}
			SDL_UnlockMutex(sdl_update_video_mutex);
			UNLOCK_PALETTE;

			if (native_sdl3_chrome_enabled()) {
				ns_macosx_chrome_set_seamless(false);
				ensure_managed_chrome_installed_on_main(sdl_window);
			}
			if (host_surface && host_surface->w > 0 && host_surface->h > 0) {
				const float mag = get_mag_rate();
				const int target_w = (int)(mag * host_surface->w);
				const int target_h = (int)(mag * host_surface->h);
				int cw = 0, ch = 0;
				SDL_GetWindowSize(sdl_window, &cw, &ch);
				if (target_w > 0 && target_h > 0 && (cw != target_w || ch != target_h)) {
					set_window_content_size_on_main(sdl_window, target_w, target_h);
					SDL_SyncWindow(sdl_window);
				}
			}
			update_window_aspect_ratio_on_main(0, 0);
			ok = true;
		}
	})) {
		return false;
	}
	return ok;
#else
	(void)want;
	return false;
#endif
}

#ifdef SHEEPSHAVER
bool SDLVideoSyncChrome(const char *json)
{
	const std::string payload = json ? json : "{}";
	{
		std::lock_guard<std::mutex> lock(s_chrome_json_mutex);
		s_latest_chrome_json = payload;
	}
	bool locked = false;
	const bool parsed_locked = ns_parse_chrome_resolution_locked(payload.c_str(), &locked);
	if (parsed_locked) {
		s_resolution_locked.store(locked, std::memory_order_relaxed);
		ns_guest_settings_set_live_flag(NS_GS_FLAG_RESOLUTION_LOCKED, locked ? 1 : 0);
		if (locked)
			resize_pending_wh.store(0, std::memory_order_relaxed);
	}
#ifdef SDL_PLATFORM_MACOS
	if (native_sdl3_chrome_enabled() && SDL_WasInit(SDL_INIT_VIDEO)) {
		std::string *copy = new(std::nothrow) std::string(payload);
		if (copy) {
			if (!SDL_RunOnMainThread([](void *userdata) {
				std::string *str = static_cast<std::string *>(userdata);
				ns_macosx_update_managed_chrome(str->c_str());
				// Engine s_seamless_enabled owns seamless transitions rather than stale chrome JSON.
				ns_macosx_chrome_set_seamless(s_seamless_enabled.load(std::memory_order_acquire));
				update_window_aspect_ratio_on_main(0, 0);
				delete str;
			}, copy, false)) {
				delete copy;
			}
		}
	} else
#endif
	if (parsed_locked && SDL_WasInit(SDL_INIT_VIDEO)) {
		SDL_RunOnMainThread([](void *) {
			update_window_aspect_ratio_on_main(0, 0);
		}, NULL, false);
	}
	return true;
}

bool SDLVideoYieldActivationToPid(int32_t target_pid)
{
	if (target_pid <= 0)
		return false;
	bool ok = false;
	if (!run_sdl_main_sync([target_pid, &ok]() {
		apply_mouse_grab_on_main_thread(false, "guest-settings-handoff");
#ifdef SDL_PLATFORM_MACOS
		ok = ns_macosx_yield_activation_to_pid(target_pid);
#else
		(void)target_pid;
		ok = true;
#endif
	})) {
		return false;
	}
	return ok;
}

bool SDLVideoRaiseWindow(const char *activation_token)
{
	s_native_window_visible.store(true, std::memory_order_release);
	const std::string token = activation_token ? activation_token : "";
	bool ok = false;
	if (!run_sdl_main_sync([&]() {
		if (!sdl_window)
			return;
#ifdef SDL_PLATFORM_MACOS
		ensure_managed_chrome_installed_on_main(sdl_window);
#endif
		const bool wayland = sdl_video_driver_is_wayland();
		if (wayland && !token.empty())
			setenv("XDG_ACTIVATION_TOKEN", token.c_str(), 1);
		// The app's "Show Emulator Window" un-hides through this raise path rather than the
		// visibility RPC, so report the same transition here; a raise of an already-visible
		// window stays silent.
		const bool was_hidden = (SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_HIDDEN) != 0;
		show_and_raise_window_on_main(sdl_window);
		if (was_hidden)
			fprintf(stderr, "[VIDEO] native fallback window shown\n");
		if (wayland && !token.empty())
			unsetenv("XDG_ACTIVATION_TOKEN");
#ifdef SDL_PLATFORM_MACOS
		ns_macosx_raise_window(sdl_window);
#endif
		if ((SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_INPUT_FOCUS) != 0)
			s_sdl3_window_focused.store(true, std::memory_order_release);
		ok = true;
	})) {
		return false;
	}
	return ok;
}
#endif

/*
 *  Initialization
 */

// Init keycode translation table
static void keycode_init(void)
{
	bool use_kc = PrefsFindBool("keycodes");
	if (use_kc) {

		// Get keycode file path from preferences
		const char *kc_path = PrefsFindString("keycodefile");

		// Open keycode table
		FILE *f = fopen(kc_path && *kc_path ? kc_path : KEYCODE_FILE_NAME, "r");
		if (f == NULL) f = fopen(KEYCODE_FILE_NAME2, "r");
		if (f == NULL) {
			char str[256];
			snprintf(str, sizeof(str), GetString(STR_KEYCODE_FILE_WARN), kc_path ? kc_path : KEYCODE_FILE_NAME, strerror(errno));
			WarningAlert(str);
			return;
		}

		// Default translation table
		for (int i=0; i<256; i++)
			keycode_table[i] = CODE_INVALID;

		// Search for server vendor string, then read keycodes
		const char * video_driver = SDL_GetCurrentVideoDriver();
		bool video_driver_found = false;
		char line[256];
		int n_keys = 0;
		while (fgets(line, sizeof(line) - 1, f)) {
			// Read line
			int len = strlen(line);
			if (len == 0)
				continue;
			line[len-1] = 0;

			// Comments begin with "#" or ";"
			if (line[0] == '#' || line[0] == ';' || line[0] == 0)
				continue;

			if (video_driver_found) {
				// Skip aliases as long as we have read keycodes yet
				// Otherwise, it's another mapping and we have to stop
				static const char sdl_str[] = "sdl";
				if (strncmp(line, sdl_str, sizeof(sdl_str) - 1) == 0 && n_keys == 0)
					continue;

				// Read keycode
				int x_code, mac_code;
				if (sscanf(line, "%d %d", &x_code, &mac_code) == 2)
					keycode_table[x_code & 0xff] = mac_code, n_keys++;
				else
					break;
			} else {
				// Search for SDL video driver string
				static const char sdl_str[] = "sdl";
				if (strncmp(line, sdl_str, sizeof(sdl_str) - 1) == 0) {
					char *p = line + sizeof(sdl_str);
					if (video_driver && strstr(video_driver, p) == video_driver)
						video_driver_found = true;
				}
			}
		}

		// Keycode file completely read
		fclose(f);
		use_keycodes = video_driver_found;

		// Vendor not found? Then display warning
		if (!video_driver_found) {
			char str[256];
			snprintf(str, sizeof(str), GetString(STR_KEYCODE_VENDOR_WARN), video_driver ? video_driver : "", kc_path ? kc_path : KEYCODE_FILE_NAME);
			WarningAlert(str);
			return;
		}

		D(bug("Using SDL/%s keycodes table, %d key mappings\n", video_driver ? video_driver : "", n_keys));
	}
}

#ifdef SHEEPSHAVER
static int s_last_working_vmode = -1;
#endif

static void ApplyGammaRamp();

// Open display for current mode
bool SDL_monitor_desc::video_open(void)
{
	D(bug("video_open()\n"));
#if DEBUG
	const VIDEO_MODE &mode = get_current_mode();
	D(bug("Current video mode:\n"));
	D(bug(" %dx%d (ID %02x), %d bpp\n", VIDEO_MODE_X, VIDEO_MODE_Y, VIDEO_MODE_RESOLUTION, 1 << (VIDEO_MODE_DEPTH & 0x0f)));
#endif

	// Create display driver object of requested type
	drv = new(std::nothrow) driver_base(*this);
	if (drv == NULL)
		return false;
	drv->init();
	if (!drv->init_ok) {
		delete drv;
		drv = NULL;
		return false;
	}

#ifdef WIN32
	// Chain in a new message handler for WM_DEVICECHANGE
	HWND the_window = GetMainWindowHandle();
	sdl_window_proc = (WNDPROC)GetWindowLongPtr(the_window, GWLP_WNDPROC);
	SetWindowLongPtr(the_window, GWLP_WNDPROC, (LONG_PTR)windows_message_handler);
#endif

	// Initialize VideoRefresh function
	VideoRefreshInit();

	// Do not hold a framebuffer mutex for the display lifetime: initial open
	// can run on the main thread, while a guest mode change closes/reopens on
	// the CPU thread. That close cannot release the first thread's lock, so
	// reopen deadlocks. SDL3 has no legacy Ctrl-Tab lock consumer; staging and
	// presentation use sdl_update_video_mutex, and video_close joins redraw
	// before destroying the driver.

#ifdef SHEEPSHAVER
	// A mode reopen can change whether 32-bit output calibration applies.
	if (MachineSheepStationDisplayEnabled())
		ApplyGammaRamp();
#endif

	// Start redraw/input thread
#ifndef USE_CPU_EMUL_SERVICES
	redraw_thread_cancel = false;
	redraw_thread_active = ((redraw_thread = SDL_CreateThread(redraw_func, "Redraw Thread", NULL)) != NULL);
	if (!redraw_thread_active) {
		printf("FATAL: cannot create redraw thread\n");
		delete drv;
		drv = NULL;
		return false;
	}
#else
	redraw_thread_active = true;
#endif
#ifdef SHEEPSHAVER
	s_last_working_vmode = cur_mode;
#endif
	return true;
}

static std::atomic<bool> g_sdl_main_loop_active{false};
static std::atomic<bool> g_sdl_main_loop_running{false};
static std::atomic<bool> g_sdl_main_loop_aborted{false};
static std::mutex g_sdl_main_loop_mutex;
static std::condition_variable g_sdl_main_loop_cv;
#ifdef __APPLE__
static void *g_sdl_main_runloop = NULL;
#endif

static constexpr Uint64 SDL_MAIN_SYNC_TIMEOUT_MS = 5000;

static std::atomic<uint64_t> g_sdl_main_sync_inactive_refusals{0};

template <typename Fn>
static bool run_sdl_main_sync(Fn &&fn)
{
	if (SDL_IsMainThread()) {
		fn();
		return true;
	}
	// An inactive pump does not transfer SDL/Cocoa ownership to its caller.
	// Startup RPC workers must fail closed until the main thread can consume
	// callbacks; the legitimate main-thread startup path above remains inline.
	if (!SDLVideoMainLoopActive()) {
		// Rate-limit refusal logs: 60 Hz VideoVBL/VideoInterrupt workers can hit
		// this repeatedly while the SDL main loop is inactive. Log once per
		// inactive window and report suppressed repeats once the pump is active.
		if (g_sdl_main_sync_inactive_refusals.fetch_add(1, std::memory_order_relaxed) == 0) {
			fprintf(stderr, "[VIDEO] main-thread call refused: SDL main loop inactive on worker\n");
		}
		return false;
	}
	if (g_sdl_main_sync_inactive_refusals.load(std::memory_order_relaxed) != 0) {
		const uint64_t suppressed = g_sdl_main_sync_inactive_refusals.exchange(0, std::memory_order_acq_rel);
		if (suppressed > 1) {
			fprintf(stderr, "[VIDEO] SDL main loop active again (%llu additional inactive worker call(s) refused)\n",
			        static_cast<unsigned long long>(suppressed - 1));
		}
	}
	struct State {
		std::mutex mu;
		std::condition_variable cv;
		bool cancelled = false;
		bool done = false;
		Fn *fn;
		std::atomic<int> refcount{2};

		explicit State(Fn *fn_) : fn(fn_) {}
		void release()
		{
			if (refcount.fetch_sub(1, std::memory_order_acq_rel) == 1)
				delete this;
		}
	};
	State *st = new State(&fn);
	if (!SDL_RunOnMainThread([](void *userdata) {
		State *s = static_cast<State *>(userdata);
		{
			std::lock_guard<std::mutex> lock(s->mu);
			if (!s->cancelled)
				(*s->fn)();
			s->done = true;
		}
		s->cv.notify_all();
		s->release();
	}, st, false)) {
		st->release();
		st->release();
		// Scheduling failure is not permission to run window work on a worker.
		// Keep the same rule on every SDL3 platform, including during teardown.
		fprintf(stderr, "[VIDEO] SDL_RunOnMainThread failed (%s); main-thread call refused\n",
		        SDL_GetError());
		return false;
	}
	SDLVideoWakeMainLoop();
	bool completed = false;
	{
		std::unique_lock<std::mutex> lock(st->mu);
		completed = st->cv.wait_for(
		    lock, std::chrono::milliseconds(SDL_MAIN_SYNC_TIMEOUT_MS),
		    [st]() { return st->done; });
		if (!completed)
			st->cancelled = true;
	}
	st->release();
	if (!completed) {
		fprintf(stderr, "[VIDEO] SDL_RunOnMainThread sync call timed out after %llu ms\n",
		        (unsigned long long)SDL_MAIN_SYNC_TIMEOUT_MS);
	}
	return completed;
}

bool SDLVideoEnsureMouseUngrabbedSync(void)
{
	if (!SDLVideoIsMouseGrabbed())
		return true;
	bool ungrabbed_now = false;
	const bool ok = run_sdl_main_sync([&ungrabbed_now]() {
		apply_mouse_grab_on_main_thread(false, "rpc-input");
		ungrabbed_now = !SDLVideoIsMouseGrabbed();
	});
	if (ungrabbed_now) {
		s_suppress_motion_observe_until_ns.store(
			SDL_GetTicksNS() + 30000000ULL, std::memory_order_release);
		s_reset_last_phys_motion.store(true, std::memory_order_release);
	}
	return ok && ungrabbed_now;
}

bool SDLVideoMainLoopActive(void)
{
	return g_sdl_main_loop_active.load(std::memory_order_acquire);
}

void SDLVideoSetMainLoopActive(bool active)
{
	if (active)
		g_sdl_main_loop_aborted.store(false, std::memory_order_release);
	g_sdl_main_loop_active.store(active, std::memory_order_release);
}

void SDLVideoWakeMainLoop(void)
{
#ifdef __APPLE__
	void *rl = NULL;
	{
		std::lock_guard<std::mutex> lock(g_sdl_main_loop_mutex);
		rl = g_sdl_main_runloop;
	}
	if (rl)
		ns_macosx_stop_runloop(rl);
	// Also schedule a no-op main-thread callback so Cocoa wakes if the runloop
	// is between SDL_PumpEvents() and CFRunLoopRunInMode().
	SDL_RunOnMainThread([](void *) {}, NULL, false);
#else
	std::lock_guard<std::mutex> lock(g_sdl_main_loop_mutex);
	g_sdl_main_loop_cv.notify_all();
#endif
}

void SDLVideoAbortMainLoopFromOffThread(void)
{
	if (SDL_IsMainThread() ||
	    (!g_sdl_main_loop_running.load(std::memory_order_acquire) &&
	     !g_sdl_main_loop_active.load(std::memory_order_acquire))) {
		g_sdl_main_loop_active.store(false, std::memory_order_release);
		return;
	}
	g_sdl_main_loop_aborted.store(true, std::memory_order_release);
	g_sdl_main_loop_active.store(false, std::memory_order_release);
	SDLVideoWakeMainLoop();
	std::unique_lock<std::mutex> lock(g_sdl_main_loop_mutex);
	g_sdl_main_loop_cv.wait_for(lock, std::chrono::milliseconds(2000), []() {
		return !g_sdl_main_loop_running.load(std::memory_order_acquire);
	});
}

void SDLVideoRunMainLoopUntil(bool (*is_done)(void *), void *ctx)
{
	if (!is_done)
		return;
	{
		std::lock_guard<std::mutex> lock(g_sdl_main_loop_mutex);
		g_sdl_main_loop_running.store(true, std::memory_order_release);
#ifdef __APPLE__
		g_sdl_main_runloop = ns_macosx_current_runloop();
#endif
	}
#ifdef __APPLE__
	int tight_returns = 0;
	while (!is_done(ctx) && !g_sdl_main_loop_aborted.load(std::memory_order_acquire)) {
		SDL_PumpEvents();
		if (is_done(ctx) || g_sdl_main_loop_aborted.load(std::memory_order_acquire))
			break;
		const auto t0 = std::chrono::steady_clock::now();
		const int res = ns_macosx_run_main_runloop_once(0.016);
		const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
		    std::chrono::steady_clock::now() - t0).count();
		if (res == 0) {
			usleep(1000);
			tight_returns = 0;
		} else if (res == 1 && elapsed_us < 100) {
			// Guard against an unconsumed CFRunLoop source spinning thread 0.
			if (++tight_returns > 60) {
				usleep(1000);
				tight_returns = 0;
			}
		} else {
			tight_returns = 0;
		}
	}
#else
	while (!is_done(ctx) && !g_sdl_main_loop_aborted.load(std::memory_order_acquire)) {
		SDL_PumpEvents();
		if (is_done(ctx) || g_sdl_main_loop_aborted.load(std::memory_order_acquire))
			break;
		std::unique_lock<std::mutex> lock(g_sdl_main_loop_mutex);
		g_sdl_main_loop_cv.wait_for(lock, std::chrono::milliseconds(4), [&]() {
			return is_done(ctx) || g_sdl_main_loop_aborted.load(std::memory_order_acquire);
		});
	}
#endif
	{
		std::lock_guard<std::mutex> lock(g_sdl_main_loop_mutex);
#ifdef __APPLE__
		g_sdl_main_runloop = NULL;
#endif
		g_sdl_main_loop_running.store(false, std::memory_order_release);
	}
	g_sdl_main_loop_cv.notify_all();
}

// Provenance (L11a): SDL3 SDL_Gamepad -> Mac OS 9 InputSprocket USB HID
// axis/trigger/button/hat normalization inspired by ibraud/SheepRazor
// (Isaac Braud, GPL-2.0-or-later, gamepad.cpp); reimplemented cleanly
// for SheepStation's USB HID Gamepad transport on OHCI port 2.
static SDL_Gamepad *s_active_gamepad = nullptr;
static SDL_JoystickID s_active_gamepad_id = 0;
static int8_t s_gamepad_axes[4] = { 0, 0, 0, 0 };
static uint8_t s_gamepad_triggers[2] = { 0, 0 };
static bool s_gamepad_dpad[4] = { false, false, false, false }; /* up, down, left, right */
static uint16_t s_gamepad_buttons = 0;

static int8_t normalize_gamepad_axis(Sint16 raw)
{
	const int deadzone = 2000;
	if (raw > -deadzone && raw < deadzone)
		return 0;
	int32_t v = raw;
	if (v < -32767)
		v = -32767;
	int32_t scaled = (v * 127) / 32767;
	if (scaled > 127) scaled = 127;
	if (scaled < -127) scaled = -127;
	return (int8_t)scaled;
}

static uint8_t normalize_gamepad_trigger(Sint16 raw)
{
	if (raw < 1000)
		return 0;
	int32_t scaled = ((int32_t)raw * 255) / 32767;
	if (scaled > 255) scaled = 255;
	return (uint8_t)scaled;
}

static uint8_t compute_gamepad_hat(void)
{
	const bool up = s_gamepad_dpad[0] && !s_gamepad_dpad[1];
	const bool down = s_gamepad_dpad[1] && !s_gamepad_dpad[0];
	const bool left = s_gamepad_dpad[2] && !s_gamepad_dpad[3];
	const bool right = s_gamepad_dpad[3] && !s_gamepad_dpad[2];
	if (up && right) return 1;
	if (down && right) return 3;
	if (down && left) return 5;
	if (up && left) return 7;
	if (up) return 0;
	if (right) return 2;
	if (down) return 4;
	if (left) return 6;
	return 8;
}

static int gamepad_button_to_hid_bit(Uint8 btn)
{
	switch (btn) {
	case SDL_GAMEPAD_BUTTON_SOUTH:          return 0;
	case SDL_GAMEPAD_BUTTON_EAST:           return 1;
	case SDL_GAMEPAD_BUTTON_WEST:           return 2;
	case SDL_GAMEPAD_BUTTON_NORTH:          return 3;
	case SDL_GAMEPAD_BUTTON_BACK:           return 4;
	case SDL_GAMEPAD_BUTTON_GUIDE:          return 5;
	case SDL_GAMEPAD_BUTTON_START:          return 6;
	case SDL_GAMEPAD_BUTTON_LEFT_STICK:     return 7;
	case SDL_GAMEPAD_BUTTON_RIGHT_STICK:    return 8;
	case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:  return 9;
	case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return 10;
	case SDL_GAMEPAD_BUTTON_MISC1:          return 11;
	case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1:  return 12;
	case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1:   return 13;
	case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2:  return 14;
	case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2:   return 15;
	default:                                return -1;
	}
}

static void reset_cached_gamepad_state(void)
{
	memset(s_gamepad_axes, 0, sizeof(s_gamepad_axes));
	memset(s_gamepad_triggers, 0, sizeof(s_gamepad_triggers));
	memset(s_gamepad_dpad, 0, sizeof(s_gamepad_dpad));
	s_gamepad_buttons = 0;
}

static void push_gamepad_state(void)
{
	HostGamepadState(s_gamepad_axes, s_gamepad_triggers,
	                 compute_gamepad_hat(), s_gamepad_buttons);
}

static void apply_gamepad_button_state(Uint8 btn, bool down)
{
	switch (btn) {
	case SDL_GAMEPAD_BUTTON_DPAD_UP:    s_gamepad_dpad[0] = down; return;
	case SDL_GAMEPAD_BUTTON_DPAD_DOWN:  s_gamepad_dpad[1] = down; return;
	case SDL_GAMEPAD_BUTTON_DPAD_LEFT:  s_gamepad_dpad[2] = down; return;
	case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: s_gamepad_dpad[3] = down; return;
	default: break;
	}
	const int bit = gamepad_button_to_hid_bit(btn);
	if (bit >= 0) {
		if (down) s_gamepad_buttons |= (uint16_t)(1u << bit);
		else      s_gamepad_buttons &= (uint16_t)~(1u << bit);
	}
}

static bool s_gamepad_subsystem_initialized_here = false;

static bool gamepad_opt_out_env(void)
{
	const char *gp_env = getenv("NS_M18_USB_HID_GAMEPAD");
	return gp_env && strcmp(gp_env, "0") == 0;
}

static void open_sdl_gamepad(SDL_JoystickID id)
{
	if (!PrefsFindBool("gamepad") || gamepad_opt_out_env() || s_active_gamepad != nullptr)
		return;
	SDL_Gamepad *gp = SDL_OpenGamepad(id);
	if (!gp)
		return;
	s_active_gamepad = gp;
	s_active_gamepad_id = SDL_GetGamepadID(gp);
	reset_cached_gamepad_state();
	s_gamepad_axes[0] = normalize_gamepad_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX));
	s_gamepad_axes[1] = normalize_gamepad_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY));
	s_gamepad_axes[2] = normalize_gamepad_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX));
	s_gamepad_axes[3] = normalize_gamepad_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY));
	s_gamepad_triggers[0] = normalize_gamepad_trigger(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
	s_gamepad_triggers[1] = normalize_gamepad_trigger(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
	for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b)
		apply_gamepad_button_state((Uint8)b, SDL_GetGamepadButton(gp, (SDL_GamepadButton)b));
	HostGamepadConnect(true, SDL_GetGamepadName(gp));
	push_gamepad_state();
}

static void scan_and_open_first_gamepad(void)
{
	if (!PrefsFindBool("gamepad") || gamepad_opt_out_env() ||
	    s_active_gamepad != nullptr || !SDL_WasInit(SDL_INIT_GAMEPAD))
		return;
	int count = 0;
	SDL_JoystickID *ids = SDL_GetGamepads(&count);
	if (!ids)
		return;
	for (int i = 0; i < count && s_active_gamepad == nullptr; ++i)
		open_sdl_gamepad(ids[i]);
	SDL_free(ids);
}

static void gamepad_init_from_video(void)
{
	if (!PrefsFindBool("gamepad") || gamepad_opt_out_env())
		return;
	if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
		if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
			fprintf(stderr, "[OHCI-GAMEPAD] warning: SDL_InitSubSystem(SDL_INIT_GAMEPAD) failed (non-fatal): %s\n",
			        SDL_GetError());
			return;
		}
		s_gamepad_subsystem_initialized_here = true;
	}
	scan_and_open_first_gamepad();
}

static void close_active_gamepad(bool rescan)
{
	if (s_active_gamepad) {
		SDL_CloseGamepad(s_active_gamepad);
		s_active_gamepad = nullptr;
		s_active_gamepad_id = 0;
	}
	reset_cached_gamepad_state();
	if (rescan)
		scan_and_open_first_gamepad();
	if (s_active_gamepad == nullptr) {
		push_gamepad_state();
		HostGamepadConnect(false, nullptr);
	}
}

#ifdef SHEEPSHAVER
bool VideoInit(void)
{
	const bool classic = false;
#else
bool VideoInit(bool classic)
{
#endif
	classic_mode = classic;
	l5_init_from_env();
	const char *console_owner = getenv("NS_SILICONSHEEP_CONSOLE");
	const char *show_native_window = getenv("NS_SILICONSHEEP_SHOW_SDL");
	// Console normally owns the guest image. An explicit diagnostic request also shows
	// the SDL window so a human can watch the same guest while Console/VNC tests run.
	// Legacy NS_SILICONSHEEP_CONSOLE hides the window only when neither
	// NS_SILICONSHEEP_SHOW_SDL=1 nor explicit NS_SDL_HIDE_WINDOW overrides it;
	// NS_CONSOLE_MANAGED=1 alone does not hide the native SDL window (#3813).
	const bool console_owns = console_owner && console_owner[0] && strcmp(console_owner, "0") != 0;
	const bool show_forced = show_native_window && strcmp(show_native_window, "1") == 0;
	// #3656, #3813: NS_SDL_HIDE_WINDOW=1 hides the native window and changes nothing else;
	// NS_SDL_HIDE_WINDOW=0 explicitly keeps it visible even when NS_SILICONSHEEP_CONSOLE is set.
	// WHY (plain): agents' test boots kept opening windows on the maintainer's desktop.
	// Deliberate limits: exact "1" or "0" only; an explicit NS_SILICONSHEEP_SHOW_SDL=1 (a
	// person watching) still wins; input mapping and capture are untouched. The
	// receipt below records intent, not an on-screen observation.
	const char *hide_native_window = getenv("NS_SDL_HIDE_WINDOW");
	const bool hide_requested = hide_native_window && strcmp(hide_native_window, "1") == 0;
	const bool hide_declined = hide_native_window && strcmp(hide_native_window, "0") == 0;
	const bool native_visible = show_forced || hide_declined || (!hide_requested && !console_owns);
	const char *intent_source =
		show_forced ? "NS_SILICONSHEEP_SHOW_SDL=1" :
		hide_requested ? "NS_SDL_HIDE_WINDOW=1" :
		hide_declined ? "NS_SDL_HIDE_WINDOW=0" :
		console_owns ? "NS_SILICONSHEEP_CONSOLE" :
		"default";
	s_native_window_visible.store(native_visible, std::memory_order_release);
	s_native_hidden_by_request.store(!native_visible && hide_requested, std::memory_order_release);
	{
		const char *video_drv = SDL_GetCurrentVideoDriver();
		s_sdl_video_driver_headless.store(
			video_drv != NULL &&
			(strcmp(video_drv, "dummy") == 0 || strcmp(video_drv, "offscreen") == 0),
			std::memory_order_release);
	}
	if (console_managed())
		SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
	// #1849 launch receipt. WHY (technical): three independent controls were being
	// conflated -- `nogui` (settings dialog only), native-window visibility (set here
	// from NS_SILICONSHEEP_CONSOLE / NS_SILICONSHEEP_SHOW_SDL / NS_SDL_HIDE_WINDOW) and VNC capture -- and
	// runs were reported "headless" from `nogui` alone. Plain terms: the log now says
	// which window this run intended to show and why. What it does NOT establish:
	// that a window is on screen. This is intent; the `[WINDOW] created` line is
	// SDL's own flag state, and only a CGWindowList read or a capture observes pixels.
	fprintf(stderr, "[WINDOW] intent backend=sdl3 requested_visible=%d source=%s nogui=%d vncserver=%d "
	        "(intent only, not an on-screen observation; `nogui` never hides this window)\n",
	        native_visible ? 1 : 0, intent_source,
	        PrefsFindBool("nogui") ? 1 : 0, PrefsFindBool("vncserver") ? 1 : 0);

	motion_trace_init();

#ifdef ENABLE_VOSF
	// Zero the mainBuffer structure
	mainBuffer.dirtyPages = NULL;
	mainBuffer.pageInfo = NULL;
#endif

	// Create Mutexes
	if ((sdl_events_lock = SDL_CreateMutex()) == NULL)
		return false;
	if ((sdl_palette_lock = SDL_CreateMutex()) == NULL)
		return false;

	// Init keycode translation
	keycode_init();

	// Read prefs
	frame_skip = PrefsFindInt32("frameskip");
	mouse_wheel_mode = PrefsFindInt32("mousewheelmode");
	mouse_wheel_lines = PrefsFindInt32("mousewheellines");
	mouse_wheel_reverse = mouse_wheel_lines < 0;
	if (mouse_wheel_reverse) mouse_wheel_lines = -mouse_wheel_lines;
#ifdef SHEEPSHAVER
	// Ramp first: SDL applies mousegrabscale AFTER the system scale, so this order
	// matches the composition the user is actually configuring.
	init_mouse_grab_ramp();
	init_mouse_grab_scale();
	init_edge_release();
#endif
	// NS_INPUT_LOCKOUT: ignore all host mouse/keyboard/text/drop input; synthetic
	// events tagged with VNC_SYNTHETIC_INPUT_ID still pass. Read env and arm
	// SDL_SetEventFilter() BEFORE opening the SDL window so no startup host input
	// can enter SDL's queue.
	{
		const char *e = getenv("NS_INPUT_LOCKOUT");
		ns_input_lockout_set(e && e[0] && e[0] != '0');
	}
	install_sdl_event_filter();
	if (ns_input_lockout_enabled())
		fprintf(stderr, "[input] NS_INPUT_LOCKOUT: host mouse/keyboard ignored — automation (RPC) only.\n");

	{ const char *e = getenv("NS_VNC_INPUT_TRACE"); vnc_input_trace = (e && e[0] && e[0] != '0'); }
	{ const char *e = getenv("NS_HOST_INPUT_TRACE"); host_input_trace = (e && e[0] && e[0] != '0'); }
#if defined(SHEEPSHAVER) && !defined(WIN32)
	{ const char *e = getenv("NS_NATIVE_POINTER_TRACE"); native_pointer_trace = ns_native_pointer_trace_enabled(e); }
#endif
	gamepad_init_from_video();

	// Get screen mode from preferences
	migrate_screen_prefs();
#if defined(SHEEPSHAVER) && defined(SDL_PLATFORM_MACOS)
	s_seamless_enabled = resolve_seamless_enabled();
	s_seamless_mask.clear();
	s_seamless_collect_buf.clear();
	s_seamless_last_version = 0;
	s_seamless_last_ok = false;
	s_seamless_mask_w = 0;
	s_seamless_mask_h = 0;
	s_seamless_last_mouse_ignore = -1;
	s_seamless_mouse_ignored.store(false, std::memory_order_release);
	s_seamless_in_fullscreen.store(false, std::memory_order_release);
	s_seamless_hover_poll_pending.store(false, std::memory_order_release);
#endif
	const char *mode_str = NULL;
	if (classic_mode)
		mode_str = "win/512/342";
	else
		mode_str = PrefsFindString("screen");

	// Determine display type and default dimensions
	int default_width, default_height;
	if (classic) {
		default_width = 512;
		default_height = 384;
	}
	else {
		default_width = 640;
		default_height = 480;
	}
	display_type = DISPLAY_WINDOW;
	if (mode_str) {
		if (sscanf(mode_str, "win/%d/%d", &default_width, &default_height) == 2)
			display_type = DISPLAY_WINDOW;
		else if (sscanf(mode_str, "dga/%d/%d", &default_width, &default_height) == 2)
			display_type = DISPLAY_SCREEN;
#ifdef VIDEO_CHROMAKEY
		else if (strncmp(mode_str, "chromakey", 9) == 0) {
			display_type = DISPLAY_CHROMAKEY;
			default_width = sdl_display_width();
			default_height = sdl_display_height();
		}
#endif
	}
	if (default_width <= 0)
		default_width = sdl_display_width();
	else if (default_width > sdl_display_width())
		default_width = sdl_display_width();
	if (default_height <= 0)
		default_height = sdl_display_height();
	else if (default_height > sdl_display_height())
		default_height = sdl_display_height();

	// Mac screen depth follows X depth
	screen_depth = 32;
	const SDL_DisplayMode *desktop_mode = SDL_GetDesktopDisplayMode(0);
	if (desktop_mode != NULL) {
		screen_depth = SDL_BITSPERPIXEL(desktop_mode->format);
	}
	int default_depth;
	switch (screen_depth) {
	case 8:
		default_depth = VIDEO_DEPTH_8BIT;
		break;
	case 15: case 16:
		default_depth = VIDEO_DEPTH_16BIT;
		break;
	case 24: case 32:
		default_depth = VIDEO_DEPTH_32BIT;
		break;
	default:
		default_depth =  VIDEO_DEPTH_1BIT;
		break;
	}

	// Initialize list of video modes to try
	struct {
		int w;
		int h;
		int resolution_id;	// unused on SheepShaver -- see NSDisplayBuildModeList below
	}
#ifdef SHEEPSHAVER
	// Omit Classic resolutions
	video_modes[] = {
		{   -1,   -1, 0x80 },
		{  640,  480, 0x81 },
		{  800,  600, 0x82 },
		{ 1024,  768, 0x83 },
		{ 1152,  870, 0x84 },
		{ 1280, 1024, 0x85 },
		{ 1600, 1200, 0x86 },
		{ 0, }
	};
#else
	video_modes[] = {
		{   -1,   -1, 0x80 },
		{  512,  384, 0x80 },
		{  640,  480, 0x81 },
		{  800,  600, 0x82 },
		{ 1024,  768, 0x83 },
		{ 1152,  870, 0x84 },
		{ 1280, 1024, 0x85 },
		{ 1600, 1200, 0x86 },
		{ 0, }
	};
#endif
	video_modes[0].w = default_width;
	video_modes[0].h = default_height;

	// Construct list of supported modes
#ifdef SHEEPSHAVER
	// #632/#634: the advertised resolution set is owned by an independent
	// preference. Existing and standalone VMs retain the exact old capped list;
	// newly created SiliconSheep VMs explicitly opt into the full catalogue.
	// The old policy kept only catalogue entries STRICTLY SMALLER than the boot
	// geometry (`i > 0 && (w >= default_width || h >= default_height)`), so a VM
	// booted at 640x480 could never be made larger from the Monitors control
	// panel. Now the guest is offered every catalogue resolution that fits the
	// host display, with the configured geometry leading as the boot mode.
	// Escape hatch: the longer list is a BEHAVIOUR CHANGE for an existing VM --
	// with more modes on offer the guest can pick a different one at startup
	// than it used to (measured: 9.2.1 moves itself to 1152x900). Anyone who
	// needs the previous geometry back, or who is bisecting against an older
	// build, can restore the old capped policy without a rebuild.
	const char *pref_policy = PrefsFindString("video_mode_list");
	const char *env_policy = getenv("NS_VIDEO_MODE_LIST");
	const char *mode_policy = env_policy ? env_policy : pref_policy;
	bool legacy_mode_list = true;
	int catalog_filter = NS_DISPLAY_FILTER_ALL;
	if (mode_policy && strcmp(mode_policy, "full") == 0) {
		legacy_mode_list = false;
		catalog_filter = NS_DISPLAY_FILTER_ALL;
	} else if (mode_policy && strcmp(mode_policy, "authentic") == 0) {
		legacy_mode_list = false;
		catalog_filter = NS_DISPLAY_FILTER_AUTHENTIC_ONLY;
	} else if (!mode_policy || strcmp(mode_policy, "legacy") != 0) {
		fprintf(stderr, "[VIDEO] WARNING: invalid %s value '%s'; using legacy mode list\n",
		        env_policy ? "NS_VIDEO_MODE_LIST" : "video_mode_list preference",
		        mode_policy ? mode_policy : "");
	}
	if (legacy_mode_list)
		fprintf(stderr, "[VIDEO] video mode list=legacy -- advertising only modes "
		        "smaller than the boot geometry (pre-#632 behaviour)%s\n",
		        env_policy ? " (NS_VIDEO_MODE_LIST override)" : "");
	else if (catalog_filter == NS_DISPLAY_FILTER_AUTHENTIC_ONLY)
		fprintf(stderr, "[VIDEO] video mode list=authentic -- advertising 4:3 and classic CRT modes only%s\n",
		        env_policy ? " (NS_VIDEO_MODE_LIST override)" : "");

	if (display_type == DISPLAY_WINDOW && classic)
		add_mode(display_type, 512, 342, 0x80, 64, VIDEO_DEPTH_1BIT);
	else if (legacy_mode_list) {
		for (int i = 0; video_modes[i].w != 0; i++) {
			const int w = video_modes[i].w;
			const int h = video_modes[i].h;
			if (i > 0 && (w >= default_width || h >= default_height))
				continue;
			for (int d = VIDEO_DEPTH_1BIT; d <= default_depth; d++)
				add_mode(display_type, w, h, video_modes[i].resolution_id,
				         TrivialBytesPerRow(w, (video_depth)d), d);
		}
	} else {
		NSDisplayModeEntry advertised[NS_DISPLAY_MAX_MODES];
		const int advertised_count =
			NSDisplayBuildModeList(default_width, default_height,
			                       sdl_display_width(), sdl_display_height(),
			                       advertised, NS_DISPLAY_MAX_MODES, catalog_filter);
		for (int i = 0; i < advertised_count; i++) {
			for (int d = VIDEO_DEPTH_1BIT; d <= default_depth; d++)
				add_mode(display_type, advertised[i].width, advertised[i].height,
				         advertised[i].apple_id,
				         TrivialBytesPerRow(advertised[i].width, (video_depth)d), d);
		}
		fprintf(stderr, "[VIDEO] advertising %d resolution(s), boot=%dx%d host=%dx%d:",
		        advertised_count, default_width, default_height,
		        sdl_display_width(), sdl_display_height());
		for (int i = 0; i < advertised_count; i++)
			fprintf(stderr, " %dx%d(0x%02x)", advertised[i].width,
			        advertised[i].height, advertised[i].apple_id);
		fprintf(stderr, "\n");
	}
#else
	if (display_type == DISPLAY_WINDOW) {
		if (classic)
			add_mode(display_type, 512, 342, 0x80, 64, VIDEO_DEPTH_1BIT);
		else {
			for (int i = 0; video_modes[i].w != 0; i++) {
				const int w = video_modes[i].w;
				const int h = video_modes[i].h;
				if (i > 0 && (w >= default_width || h >= default_height))
					continue;
				for (int d = VIDEO_DEPTH_1BIT; d <= default_depth; d++)
					add_mode(display_type, w, h, video_modes[i].resolution_id, TrivialBytesPerRow(w, (video_depth)d), d);
			}
		}
	} else if (display_type == DISPLAY_SCREEN || display_type == DISPLAY_CHROMAKEY) {
		for (int i = 0; video_modes[i].w != 0; i++) {
			const int w = video_modes[i].w;
			const int h = video_modes[i].h;
			if (i > 0 && (w >= default_width || h >= default_height))
				continue;
			for (int d = VIDEO_DEPTH_1BIT; d <= default_depth; d++)
				add_mode(display_type, w, h, video_modes[i].resolution_id, TrivialBytesPerRow(w, (video_depth)d), d);
		}
	}
#endif

	if (VideoModes.empty()) {
		ErrorAlert(STR_NO_XVISUAL_ERR);
		return false;
	}

	// Find requested default mode with specified dimensions. When the host depth
	// (e.g. 32-bit) was filtered out for a wide/4K boot size (e.g. 3840x2160),
	// select the deepest valid mode at those dimensions rather than falling back
	// to VideoModes[0] (1-bit).
	uint32 default_id;
	std::vector<VIDEO_MODE>::const_iterator i, end = VideoModes.end();
	std::vector<VIDEO_MODE>::const_iterator best_same_dim = end;
	for (i = VideoModes.begin(); i != end; ++i) {
		const VIDEO_MODE & mode = (*i);
		if (VIDEO_MODE_X == default_width && VIDEO_MODE_Y == default_height) {
			if (VIDEO_MODE_DEPTH == default_depth) {
				default_id = VIDEO_MODE_RESOLUTION;
#ifdef SHEEPSHAVER
				std::vector<VIDEO_MODE>::const_iterator begin = VideoModes.begin();
				cur_mode = distance(begin, i);
#endif
				break;
			}
			if (best_same_dim == end || VIDEO_MODE_DEPTH > (*best_same_dim).viAppleMode) {
				best_same_dim = i;
			}
		}
	}
	if (i == end) {
		if (best_same_dim != end) {
			const VIDEO_MODE & mode = (*best_same_dim);
			default_depth = VIDEO_MODE_DEPTH;
			default_id = VIDEO_MODE_RESOLUTION;
#ifdef SHEEPSHAVER
			std::vector<VIDEO_MODE>::const_iterator begin = VideoModes.begin();
			cur_mode = distance(begin, best_same_dim);
#endif
		} else { // not found, use first available mode
			const VIDEO_MODE & mode = VideoModes[0];
			default_depth = VIDEO_MODE_DEPTH;
			default_id = VIDEO_MODE_RESOLUTION;
#ifdef SHEEPSHAVER
			cur_mode = 0;
#endif
		}
	}

#ifdef SHEEPSHAVER
	// VModes[] is a fixed 64-entry array with a trailing end marker. The mode
	// count is bounded by NS_DISPLAY_MAX_MODES * NS_DISPLAY_MAX_DEPTHS (see the
	// static_assert above and test_display_modes), but clamp anyway rather than
	// let a future catalogue edit run off the end of the array.
	size_t vmode_count = VideoModes.size();
	if (vmode_count > NS_VMODES_CAPACITY - 1) {
		fprintf(stderr, "[VIDEO] WARNING: %zu modes exceeds VModes[] capacity; truncating to %d\n",
		        vmode_count, NS_VMODES_CAPACITY - 1);
		vmode_count = NS_VMODES_CAPACITY - 1;
	}
	for (size_t i = 0; i < vmode_count; i++)
		VModes[i] = VideoModes[i];
	VideoInfo *p = &VModes[vmode_count];
	p->viType = DIS_INVALID;        // End marker
	p->viRowBytes = 0;
	p->viXsize = p->viYsize = 0;
	p->viAppleMode = 0;
	p->viAppleID = 0;
#endif

#if DEBUG
	D(bug("Available video modes:\n"));
	for (i = VideoModes.begin(); i != end; ++i) {
		const VIDEO_MODE & mode = (*i);
		int bits = 1 << VIDEO_MODE_DEPTH;
		if (bits == 16)
			bits = 15;
		else if (bits == 32)
			bits = 24;
		D(bug(" %dx%d (ID %02x), %d colors\n", VIDEO_MODE_X, VIDEO_MODE_Y, VIDEO_MODE_RESOLUTION, 1 << bits));
	}
#endif

	int color_depth = get_customized_color_depth(default_depth);

	D(bug("Return get_customized_color_depth %d\n", color_depth));

	// Create SDL_monitor_desc for this (the only) display
	SDL_monitor_desc *monitor = new SDL_monitor_desc(VideoModes, (video_depth)color_depth, default_id);
	VideoMonitors.push_back(monitor);

	// Open display
	if (!monitor->video_open())
		return false;
#ifdef SHEEPSHAVER
	{
		const uint32 bpp = (uint32)mac_depth_of_video_depth(VModes[cur_mode].viAppleMode);
		VideoRecordConfirmedModeSwitch(VModes[cur_mode].viAppleID,
		                               VModes[cur_mode].viAppleMode,
		                               bpp, bpp,
		                               VModes[cur_mode].viRowBytes,
		                               (int)VModes[cur_mode].viXsize,
		                               (int)VModes[cur_mode].viYsize,
		                               screen_base);
	}
#endif
	return true;
}


/*
 *  Deinitialization
 */

// Close display
void SDL_monitor_desc::video_close(void)
{
	D(bug("video_close()\n"));

#ifdef WIN32
	// Remove message handler for WM_DEVICECHANGE
	HWND the_window = GetMainWindowHandle();
	SetWindowLongPtr(the_window, GWLP_WNDPROC, (LONG_PTR)sdl_window_proc);
#endif

	// Stop redraw thread
#ifndef USE_CPU_EMUL_SERVICES
	if (redraw_thread_active) {
		redraw_thread_cancel = true;
		SDL_WaitThread(redraw_thread, NULL);
	}
#endif
	redraw_thread_active = false;

	// Close display
	delete drv;
	drv = NULL;
#ifdef SHEEPSHAVER
	VideoBumpDisplayModeGeneration();
#endif
}

void VideoExit(void)
{
	close_active_gamepad(false);
	if (s_gamepad_subsystem_initialized_here) {
		if (SDL_WasInit(SDL_INIT_GAMEPAD))
			SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
		s_gamepad_subsystem_initialized_here = false;
	}

	// Close displays
	vector<monitor_desc *>::iterator i, end = VideoMonitors.end();
	for (i = VideoMonitors.begin(); i != end; ++i)
		static_cast<SDL_monitor_desc *>(*i)->video_close();
	shutdown_sdl_video();

	uninstall_sdl_event_filter();

	// Destroy locks
	// NULL the pointers after destroying: Quit() calls VideoExit() twice (directly, then via
	// ExitAll()), so without this the second pass double-destroys already-freed mutexes. On SDL3
	// (os_unfair_lock-backed mutexes) that aborts: "os_unfair_lock is corrupt" in pthread_mutex_destroy
	// during the E2E shutdown. The existing `if (lock)` guards already intend idempotency; complete it.
	if (sdl_palette_lock) {
		SDL_DestroyMutex(sdl_palette_lock);
		sdl_palette_lock = NULL;
	}
	if (sdl_events_lock) {
		SDL_DestroyMutex(sdl_events_lock);
		sdl_events_lock = NULL;
	}
	l5_emit_frame_metrics_once();
}


/*
 *  Close down full-screen mode (if bringing up error alerts is unsafe while in full-screen mode)
 */

void VideoQuitFullScreen(void)
{
	D(bug("VideoQuitFullScreen()\n"));
	quit_full_screen = true;
}

static void apply_gamma_ramp_locked(void)
{
	if (!s_last_gamma_valid)
		return;
	bool match_rage128 = false;
#ifdef SHEEPSHAVER
	// The RC3 default changed from Rage 128 to SheepStation Display. Match
	// the former 32-bit presentation without changing guest gamma or the
	// indexed palette path, which already applies gamma in the guest driver.
	match_rage128 = MachineSheepStationDisplayEnabled() && drv &&
	                drv->mode.viAppleMode == APPLE_32_BIT;
#endif
	sdl3_gamma_lut_update(&s_gamma_lut, last_gamma_red, last_gamma_green,
	                     last_gamma_blue, match_rage128);
}

static void ApplyGammaRamp()
{
	if (sdl_palette_lock)
		LOCK_PALETTE;
	apply_gamma_ramp_locked();
	if (sdl_palette_lock)
		UNLOCK_PALETTE;
}

static void do_toggle_fullscreen(void)
{
#ifndef USE_CPU_EMUL_SERVICES
	// pause redraw thread
	thread_stop_ack = false;
	thread_stop_req = true;
	while (!thread_stop_ack) ;
#endif

	// Apply fullscreen on thread 0 (Cocoa/SDL window calls require the main thread).
	const bool enter_fullscreen = (display_type != DISPLAY_SCREEN);
	display_type = enter_fullscreen ? DISPLAY_SCREEN : DISPLAY_WINDOW;
	int mode_w = 0, mode_h = 0;
	float mag = 1.0f;
	if (!enter_fullscreen && drv) {
		const VIDEO_MODE &mode = drv->mode;
		mode_w = VIDEO_MODE_X;
		mode_h = VIDEO_MODE_Y;
		mag = get_mag_rate();
	}
	run_sdl_main_sync([enter_fullscreen, mode_w, mode_h, mag]() {
		if (!sdl_window)
			return;
		int pre_guest_w = 0, pre_guest_h = 0;
		int aspect_w = 0, aspect_h = 0;
		if (enter_fullscreen)
			current_guest_dimensions(&pre_guest_w, &pre_guest_h);
		suppress_programmatic_resize_echoes();
		if (!enter_fullscreen) {
			SDL_SetWindowFullscreen(sdl_window, false);
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
			if (!s_seamless_enabled)
				SDL_SetWindowResizable(sdl_window, true);
#else
			SDL_SetWindowResizable(sdl_window, true);
#endif
			SDL_SyncWindow(sdl_window);
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
			if (s_seamless_enabled) {
				s_seamless_in_fullscreen.store(false, std::memory_order_release);
				if (native_sdl3_chrome_enabled())
					ns_macosx_chrome_set_seamless(true);
				SDL_SetWindowResizable(sdl_window, false);
				SDL_SetWindowBordered(sdl_window, false);
				SDL_SyncWindow(sdl_window);
				make_window_transparent(sdl_window);
				if (sdl_texture)
					SDL_SetTextureBlendMode(sdl_texture, SDL_BLENDMODE_BLEND);
				seamless_status_item_sync_on_main(true);
			}
			if (native_sdl3_chrome_enabled())
				ns_macosx_chrome_set_fullscreen(false);
#endif
			int restore_w = mode_w, restore_h = mode_h;
#ifdef SHEEPSHAVER
			{
				int req_w = 0, req_h = 0;
				if (NSDisplayFullscreenOnExit(
						&s_fullscreen_mode_sync,
						console_managed(),
						&req_w, &req_h)) {
					VideoRequestDynamicMode(req_w, req_h);
					if (req_w > 0 && req_h > 0) {
						restore_w = req_w;
						restore_h = req_h;
						aspect_w = req_w;
						aspect_h = req_h;
					}
				}
			}
#endif
			set_window_content_size_on_main(sdl_window, mag * restore_w, mag * restore_h);
#ifndef SDL_PLATFORM_MACOS
			if (!sdl_video_driver_is_wayland())
				SDL_SetWindowPosition(sdl_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
#endif
		} else {
			SDL_SetWindowFullscreen(sdl_window, true);
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
			if (s_seamless_enabled) {
				s_seamless_in_fullscreen.store(true, std::memory_order_release);
				s_seamless_last_mouse_ignore = 0;
				s_seamless_mouse_ignored.store(false, std::memory_order_release);
				ns_macosx_seamless_status_item_set(NULL, false, NULL, NULL);
				ns_restore_window_opaque(sdl_window);
				if (sdl_texture)
					SDL_SetTextureBlendMode(sdl_texture, SDL_BLENDMODE_NONE);
			}
#endif
			SDL_SyncWindow(sdl_window);
#ifdef SDL_PLATFORM_MACOS
			set_menu_bar_visible_osx(false);
			if (native_sdl3_chrome_enabled())
				ns_macosx_chrome_set_fullscreen(true);
#endif
#ifdef SHEEPSHAVER
			{
#if defined(SDL_PLATFORM_MACOS)
				const bool seamless_on = s_seamless_enabled.load(std::memory_order_acquire);
#else
				const bool seamless_on = false;
#endif
				SDL_Rect bounds = {0, 0, 0, 0};
				const SDL_DisplayID display_id = SDL_GetDisplayForWindow(sdl_window);
				if (display_id)
					SDL_GetDisplayBounds(display_id, &bounds);
				int req_w = 0, req_h = 0;
				if (NSDisplayFullscreenOnEnter(
						&s_fullscreen_mode_sync,
						console_managed(),
						seamless_on,
						dynamic_resize_enabled(),
						s_resolution_locked.load(std::memory_order_relaxed),
						pre_guest_w, pre_guest_h,
						bounds.w, bounds.h,
						&req_w, &req_h)) {
					VideoRequestDynamicMode(req_w, req_h);
				}
			}
#endif
		}
		SDL_SyncWindow(sdl_window);
		update_window_aspect_ratio_on_main(aspect_w, aspect_h);
#ifdef SHEEPSHAVER
		ns_guest_settings_set_live_flag(NS_GS_FLAG_FULLSCREEN, enter_fullscreen ? 1 : 0);
#endif
	});

	// switch modes
	drv->adapt_to_video_mode();

	// reset the palette
#ifdef SHEEPSHAVER
	video_set_palette();
#endif
	ApplyGammaRamp();
	drv->update_palette();

	// reset the video refresh handler
	VideoRefreshInit();

	// while SetVideoMode is happening, control key up may be missed
	ADBKeyUp(0x36);
	
	// resume redraw thread
	toggle_fullscreen = false;
#ifndef USE_CPU_EMUL_SERVICES
	thread_stop_req = false;
#endif
}

/*
 *  Mac VBL interrupt
 */

/*
 *  Execute video VBL routine
 */

static bool is_fullscreen(SDL_Window * window)
{
#ifdef SDL_PLATFORM_MACOS
	// On OSX, SDL, at least as of 2.0.5 (and possibly beyond), does not always
	// report changes to fullscreen via the SDL_WINDOW_FULLSCREEN flag.
	// (Example: https://bugzilla.libsdl.org/show_bug.cgi?id=3766 , which
	// involves fullscreen/windowed toggles via window-manager UI controls).
	// Until it does, or adds a facility to do so, we'll use a platform-specific
	// code path to detect fullscreen changes.
	return is_fullscreen_osx(sdl_window);
#else
	if (!window) {
		return false;
	}
	const Uint32 sdl_window_flags = SDL_GetWindowFlags(sdl_window);
	return (sdl_window_flags & SDL_WINDOW_FULLSCREEN) != 0;
#endif
}

#ifdef SHEEPSHAVER
void VideoVBL(void)
{
	// Emergency quit requested? Then quit
	if (emerg_quit)
		QuitEmulator();

#ifdef VIDEO_CHROMAKEY
	if (display_type == DISPLAY_CHROMAKEY)
		make_window_transparent(sdl_window);
	else
#endif
	if (toggle_fullscreen)
		do_toggle_fullscreen();

	run_sdl_main_sync([]() {
		present_sdl_video();
	});

	// Execute the legacy host-driven VBL only when the generated guest PEF
	// does not own its DriverServices timer. Presentation above remains a host
	// backend responsibility in both cases; the VSL service has one cadence
	// owner and is never entered recursively from this path.
	if (!VideoDriverOwnsVBL() &&
	    private_data != NULL && private_data->interruptsEnabled)
		VSLDoInterruptService(private_data->vslServiceID);
}
#else
void VideoInterrupt(void)
{
	// We must fill in the events queue in the same thread that did call SDL_SetVideoMode()
	SDL_PumpEvents();

	// Emergency quit requested? Then quit
	if (emerg_quit)
		QuitEmulator();

#ifdef VIDEO_CHROMAKEY
	if (display_type == DISPLAY_CHROMAKEY)
		make_window_transparent(sdl_window);
	else
#endif
	if (toggle_fullscreen)
		do_toggle_fullscreen();

	run_sdl_main_sync([]() {
		present_sdl_video();
	});
}
#endif


/*
 *  Set palette
 */

#ifdef SHEEPSHAVER
void video_set_palette(void)
{
	monitor_desc * monitor = VideoMonitors[0];
	int n_colors = palette_size(monitor->get_current_mode().viAppleMode);
	uint8 pal[256 * 3];
	for (int c = 0; c < n_colors; c++) {
		pal[c*3 + 0] = mac_pal[c].red;
		pal[c*3 + 1] = mac_pal[c].green;
		pal[c*3 + 2] = mac_pal[c].blue;
	}
	monitor->set_palette(pal, n_colors);
}
	
void video_set_gamma(int n_colors)
{
	monitor_desc * monitor = VideoMonitors[0];
	uint8 gamma[256 * 3];
	for (int c = 0; c < n_colors; c++) {
		gamma[c*3 + 0] = mac_gamma[c].red;
		gamma[c*3 + 1] = mac_gamma[c].green;
		gamma[c*3 + 2] = mac_gamma[c].blue;
	}
	monitor->set_gamma(gamma, n_colors);
}
#endif
	
void SDL_monitor_desc::set_palette(uint8 *pal, int num_in)
{
	
	const VIDEO_MODE &mode = get_current_mode();
	
	LOCK_PALETTE;

	// Convert colors to XColor array
	int num_out = 256;
	bool stretch = false;
	
	if (!sdl_palette) {
		sdl_palette = SDL_CreatePalette(num_out);
	}
	
	SDL_Color *p = sdl_palette->colors;
	for (int i=0; i<num_out; i++) {
		int c = (stretch ? (i * num_in) / num_out : i);
		p->r = pal[c*3 + 0] * 0x0101;
		p->g = pal[c*3 + 1] * 0x0101;
		p->b = pal[c*3 + 2] * 0x0101;
		p++;
	}

	// Recalculate pixel color expansion map
	if (!IsDirectMode(mode)) {
		for (int i=0; i<256; i++) {
			int c = i & (num_in-1); // If there are less than 256 colors, we repeat the first entries (this makes color expansion easier)
			ExpandMap[i] = SDL_MapRGB(SDL_GetPixelFormatDetails(drv->s->format), NULL, pal[c*3+0], pal[c*3+1], pal[c*3+2]);
		}

#ifdef ENABLE_VOSF
		if (use_vosf) {
			// We have to redraw everything because the interpretation of pixel values changed
			LOCK_VOSF;
			PFLAG_SET_ALL;
			UNLOCK_VOSF;
			memset(the_buffer_copy, 0, VIDEO_MODE_ROW_BYTES * VIDEO_MODE_Y);
		}
#endif
	}

	// Tell redraw thread to change palette
	sdl_palette_changed = true;

	UNLOCK_PALETTE;
}
	
void SDL_monitor_desc::set_gamma(uint8 *gamma, int num_in)
{
	// handle the gamma ramp
	if (!gamma || num_in <= 0 || num_in > 256)
		return;

	if (gamma[0] == 127 && gamma[num_in*3-1] == 127) // solid grey
		return; // ignore

	uint16 red[256];
	uint16 green[256];
	uint16 blue[256];
	
	int repeats = 256 / num_in;
			
	for (int i = 0; i < num_in; i++) {
		for (int j = 0; j < repeats; j++) {
			red[i*repeats + j] = gamma[i*3 + 0] << 8;
			green[i*repeats + j] = gamma[i*3 + 1] << 8;
			blue[i*repeats + j] = gamma[i*3 + 2] << 8;
		}
	}

	// fill remaining entries (if any) with last value
	for (int i = num_in * repeats; i < 256; i++) {
		red[i] = gamma[(num_in - 1) * 3] << 8;
		green[i] = gamma[(num_in - 1) * 3 + 1] << 8;
		blue[i] = gamma[(num_in - 1) * 3 + 2] << 8;
	}
	
	if (sdl_palette_lock)
		LOCK_PALETTE;
	bool changed = (!s_last_gamma_valid ||
	                memcmp(red, last_gamma_red, 512) != 0 ||
	                memcmp(green, last_gamma_green, 512) != 0 ||
	                memcmp(blue, last_gamma_blue, 512) != 0);
	
	if (changed) {
		memcpy(last_gamma_red, red, 512);
		memcpy(last_gamma_green, green, 512);
		memcpy(last_gamma_blue, blue, 512);
		s_last_gamma_valid = true;
		apply_gamma_ramp_locked();
	}
	if (sdl_palette_lock)
		UNLOCK_PALETTE;
}



/*
 *  Switch video mode
 */

#ifdef SHEEPSHAVER
// Deterministic fault-injection hook for transactional SDL3 mode-reopen
// recovery tests (NS_VIDEO_REOPEN_FAIL_TEST). Evaluated only during post-init
// mode switches, never during initial VideoInit() window creation.
//   unset / "0"      : disabled
//   "once" / "1"     : fail the next 1 reopen attempt (tests rollback to prior_mode)
//   "twice" / "2"    : fail the next 2 reopen attempts (tests safe 640x480 fallback)
//   "<W>x<H>:once"   : fail 1 reopen attempt when target geometry is WxH
//   "<W>x<H>:twice"  : fail 2 consecutive reopen attempts starting when target is WxH
//   "<W>x<H>"        : fail every reopen attempt for WxH
static bool ns_video_reopen_should_fail(int width, int height, bool reset_for_test = false)
{
	static bool parsed = false;
	static int target_w = 0, target_h = 0;
	static int remaining = 0;
	static bool armed = false;
	static bool always_for_target = false;
	if (reset_for_test) {
		parsed = false;
		target_w = 0;
		target_h = 0;
		remaining = 0;
		armed = false;
		always_for_target = false;
		return false;
	}
	if (!parsed) {
		parsed = true;
		const char *e = getenv("NS_VIDEO_REOPEN_FAIL_TEST");
		if (e && e[0] && strcmp(e, "0") != 0) {
			int w = 0, h = 0;
			char suffix[32] = "";
			if (strcmp(e, "once") == 0 || strcmp(e, "1") == 0) {
				armed = true;
				remaining = 1;
			} else if (strcmp(e, "twice") == 0 || strcmp(e, "2") == 0) {
				armed = true;
				remaining = 2;
			} else if (sscanf(e, "%dx%d:%31s", &w, &h, suffix) == 3 && w > 0 && h > 0) {
				target_w = w;
				target_h = h;
				if (strcmp(suffix, "once") == 0 || strcmp(suffix, "1") == 0) {
					remaining = 1;
				} else if (strcmp(suffix, "twice") == 0 || strcmp(suffix, "2") == 0) {
					remaining = 2;
				} else if (strcmp(suffix, "always") == 0) {
					always_for_target = true;
				}
			} else if (sscanf(e, "%dx%d", &w, &h) == 2 && w > 0 && h > 0 &&
			           strchr(e, ':') == NULL) {
				target_w = w;
				target_h = h;
				always_for_target = true;
			}
		}
	}
	if (always_for_target)
		return width == target_w && height == target_h;
	if (!armed && target_w > 0 && target_h > 0 && remaining > 0) {
		if (width == target_w && height == target_h)
			armed = true;
	}
	if (armed && remaining > 0) {
		--remaining;
		fprintf(stderr,
		        "[VIDEO-REOPEN-RECOVERY] injected reopen failure for %dx%d "
		        "(remaining=%d)\n",
		        width, height, remaining);
		fflush(stderr);
		return true;
	}
	return false;
}

static bool vmode_index_valid(int idx)
{
	if (idx < 0 || idx >= NS_VMODES_CAPACITY || VModes[idx].viType == DIS_INVALID)
		return false;
	const uint32 am = VModes[idx].viAppleMode;
	if (am < APPLE_1_BIT || am > APPLE_32_BIT)
		return false;
	const int bpp = 1 << (am - APPLE_1_BIT);
	return NSDisplayModePairValid((int)VModes[idx].viXsize, (int)VModes[idx].viYsize,
	                              bpp, VModes[idx].viRowBytes,
	                              NS_DISPLAY_BAR0_APERTURE_BYTES);
}

static int find_safe_fallback_vmode(uint32 preferred_apple_mode)
{
	int best_640 = -1;
	uint32 best_640_depth = 0;
	int smallest = -1;
	uint64 smallest_area = UINT64_MAX;
	uint32 smallest_depth = 0;
	for (int i = 0; i < NS_VMODES_CAPACITY && VModes[i].viType != DIS_INVALID; ++i) {
		if (!vmode_index_valid(i))
			continue;
		if (VModes[i].viXsize == 640 && VModes[i].viYsize == 480) {
			if (VModes[i].viAppleMode == preferred_apple_mode)
				return i;
			if (best_640 < 0 || VModes[i].viAppleMode > best_640_depth) {
				best_640 = i;
				best_640_depth = VModes[i].viAppleMode;
			}
		}
		const uint64 area = (uint64)VModes[i].viXsize * (uint64)VModes[i].viYsize;
		if (smallest < 0 || area < smallest_area ||
		    (area == smallest_area && VModes[i].viAppleMode > smallest_depth)) {
			smallest = i;
			smallest_area = area;
			smallest_depth = VModes[i].viAppleMode;
		}
	}
	return best_640 >= 0 ? best_640 : smallest;
}

static bool pause_redraw_for_mode_switch(uint32 timeout_us = 2000000u)
{
#ifndef USE_CPU_EMUL_SERVICES
	if (!redraw_thread_active || redraw_thread_cancel)
		return true;
	thread_stop_ack.store(false, std::memory_order_release);
	thread_stop_req.store(true, std::memory_order_release);
	const uint64 deadline = GetTicks_usec() + (uint64)timeout_us;
	while (!thread_stop_ack.load(std::memory_order_acquire)) {
		if (!redraw_thread_active || redraw_thread_cancel)
			return true;
		if (GetTicks_usec() >= deadline) {
			thread_stop_req.store(false, std::memory_order_release);
			return false;
		}
		Delay_usec(250);
	}
#else
	(void)timeout_us;
#endif
	return true;
}

bool SDL_monitor_desc::try_switch_to_mode(int target_mode, int prior_mode,
                                          int *out_active_mode, bool *out_target_opened)
{
	if (out_target_opened)
		*out_target_opened = false;
	if (out_active_mode)
		*out_active_mode = prior_mode;
	if (!vmode_index_valid(target_mode))
		return false;

	const uint32 prior_screen_base = screen_base;
	const uint32 preferred_depth = vmode_index_valid(prior_mode)
		? VModes[prior_mode].viAppleMode : VModes[target_mode].viAppleMode;

	LOCK_EVENTS;
	video_close();
#ifdef SHEEPSHAVER
	// Invalidate cached 2D accel and Hosted OpenGL drawables as soon as the
	// display closes, so even a reopen recovery back to prior_mode bumps gen.
	VideoBumpDisplayModeGeneration();
#endif

	// 1. Attempt requested target mode.
	cur_mode = target_mode;
	const int target_w = (int)VModes[target_mode].viXsize;
	const int target_h = (int)VModes[target_mode].viYsize;
	if (!ns_video_reopen_should_fail(target_w, target_h) && video_open() && drv != NULL) {
		UNLOCK_EVENTS;
		if (out_active_mode)
			*out_active_mode = target_mode;
		if (out_target_opened)
			*out_target_opened = true;
		return true;
	}
	video_close();

	// 2. Target reopen failed: never call QuitEmulator()/exit(). Attempt rollback
	//    to the prior working mode first.
	if (vmode_index_valid(prior_mode)) {
		cur_mode = prior_mode;
		const int prior_w = (int)VModes[prior_mode].viXsize;
		const int prior_h = (int)VModes[prior_mode].viYsize;
		if (!ns_video_reopen_should_fail(prior_w, prior_h) && video_open() && drv != NULL) {
			UNLOCK_EVENTS;
			fprintf(stderr,
			        "[VIDEO-REOPEN-RECOVERY] reopen failed for target=%dx%d"
			        "(id=0x%02x,depth=0x%02x); recovered=prior active=%dx%d"
			        "(id=0x%02x,depth=0x%02x,stride=%u)\n",
			        target_w, target_h,
			        (unsigned)VModes[target_mode].viAppleID,
			        (unsigned)VModes[target_mode].viAppleMode,
			        prior_w, prior_h,
			        (unsigned)VModes[prior_mode].viAppleID,
			        (unsigned)VModes[prior_mode].viAppleMode,
			        (unsigned)VModes[prior_mode].viRowBytes);
			fflush(stderr);
			if (out_active_mode)
				*out_active_mode = prior_mode;
			return false;
		}
		video_close();
	}

	// 3. Prior mode also failed: fall back to safe 640x480 (or smallest valid mode).
	const int safe_mode = find_safe_fallback_vmode(preferred_depth);
	if (vmode_index_valid(safe_mode)) {
		cur_mode = safe_mode;
		const int safe_w = (int)VModes[safe_mode].viXsize;
		const int safe_h = (int)VModes[safe_mode].viYsize;
		if (!ns_video_reopen_should_fail(safe_w, safe_h) && video_open() && drv != NULL) {
			UNLOCK_EVENTS;
			fprintf(stderr,
			        "[VIDEO-REOPEN-RECOVERY] reopen failed for target=%dx%d"
			        "(id=0x%02x,depth=0x%02x); recovered=safe_fallback active=%dx%d"
			        "(id=0x%02x,depth=0x%02x,stride=%u)\n",
			        target_w, target_h,
			        (unsigned)VModes[target_mode].viAppleID,
			        (unsigned)VModes[target_mode].viAppleMode,
			        safe_w, safe_h,
			        (unsigned)VModes[safe_mode].viAppleID,
			        (unsigned)VModes[safe_mode].viAppleMode,
			        (unsigned)VModes[safe_mode].viRowBytes);
			fflush(stderr);
			if (out_active_mode)
				*out_active_mode = safe_mode;
			return false;
		}
		video_close();
	}

	// 4. Even safe 640x480 reopen failed: restore prior cur_mode/screen_base and
	//    keep the emulator alive rather than calling QuitEmulator()/exit().
	cur_mode = vmode_index_valid(prior_mode) ? prior_mode : 0;
	if (prior_screen_base != 0)
		screen_base = prior_screen_base;
	UNLOCK_EVENTS;
	fprintf(stderr,
	        "[VIDEO-REOPEN-RECOVERY] reopen and safe fallback failed for "
	        "target=%dx%d(id=0x%02x,depth=0x%02x); recovered=none (staying alive)\n",
	        target_w, target_h,
	        (unsigned)VModes[target_mode].viAppleID,
	        (unsigned)VModes[target_mode].viAppleMode);
	fflush(stderr);
	if (out_active_mode)
		*out_active_mode = cur_mode;
	return false;
}

int16 video_mode_change(VidLocals *csSave, uint32 ParamPtr)
{
	const uint16 req_mode = ReadMacInt16(ParamPtr + csMode);
	const uint32 req_data = ReadMacInt32(ParamPtr + csData);

	/* return if no mode change */
	if ((csSave->saveData == req_data) &&
	    (csSave->saveMode == req_mode)) return noErr;

	/* first find and validate video mode in table without mutating csSave/cur_mode */
	for (int i=0; VModes[i].viType != DIS_INVALID; i++) {
		if ((req_mode == VModes[i].viAppleMode) &&
		    (req_data == VModes[i].viAppleID)) {
			if (!vmode_index_valid(i) || VideoMonitors.empty())
				return paramErr;

			const int prior_mode = vmode_index_valid(cur_mode)
				? cur_mode : (vmode_index_valid(s_last_working_vmode) ? s_last_working_vmode : 0);

			// Disable interrupts and pause redraw thread before mutating cur_mode or csSave.
			fprintf(stderr, "[RESIZE] driver stage=stopping-redraw-thread\n");
			fflush(stderr);
			DisableInterrupt();
			if (!pause_redraw_for_mode_switch()) {
				fprintf(stderr,
				        "[VIDEO-REOPEN-RECOVERY] redraw thread pause timed out before "
				        "switch to %dx%d(id=0x%02x,depth=0x%02x); refusing cleanly\n",
				        (int)VModes[i].viXsize, (int)VModes[i].viYsize,
				        (unsigned)VModes[i].viAppleID, (unsigned)VModes[i].viAppleMode);
				fflush(stderr);
				const uint32 active_bpp = vmode_index_valid(prior_mode)
					? (uint32)mac_depth_of_video_depth(VModes[prior_mode].viAppleMode) : 0;
				VideoRecordModeReopenFailure(
					controlErr, drv != NULL,
					vmode_index_valid(prior_mode) ? VModes[prior_mode].viAppleID : 0,
					vmode_index_valid(prior_mode) ? VModes[prior_mode].viAppleMode : 0,
					active_bpp, active_bpp,
					vmode_index_valid(prior_mode) ? VModes[prior_mode].viRowBytes : 0,
					vmode_index_valid(prior_mode) ? (int)VModes[prior_mode].viXsize : 0,
					vmode_index_valid(prior_mode) ? (int)VModes[prior_mode].viYsize : 0,
					screen_base);
				EnableInterrupt();
				return controlErr;
			}
			fprintf(stderr, "[RESIZE] driver stage=redraw-thread-stopped\n");
			fflush(stderr);

			SDL_monitor_desc *monitor = static_cast<SDL_monitor_desc *>(VideoMonitors[0]);
			int active_mode = prior_mode;
			bool target_opened = false;
			monitor->try_switch_to_mode(i, prior_mode, &active_mode, &target_opened);
			if (!target_opened) {
				if (drv != NULL) {
					csSave->saveBaseAddr = screen_base;
					if (active_mode != prior_mode && vmode_index_valid(active_mode)) {
						csSave->saveData = VModes[active_mode].viAppleID;
						csSave->saveMode = VModes[active_mode].viAppleMode;
					}
					video_set_palette();
					ApplyGammaRamp();
					drv->update_palette();
				}
				const uint32 active_bpp = vmode_index_valid(active_mode)
					? (uint32)mac_depth_of_video_depth(VModes[active_mode].viAppleMode) : 0;
				VideoRecordModeReopenFailure(
					controlErr, drv != NULL,
					vmode_index_valid(active_mode) ? VModes[active_mode].viAppleID : 0,
					vmode_index_valid(active_mode) ? VModes[active_mode].viAppleMode : 0,
					active_bpp, active_bpp,
					vmode_index_valid(active_mode) ? VModes[active_mode].viRowBytes : 0,
					vmode_index_valid(active_mode) ? (int)VModes[active_mode].viXsize : 0,
					vmode_index_valid(active_mode) ? (int)VModes[active_mode].viYsize : 0,
					screen_base);
#ifndef USE_CPU_EMUL_SERVICES
				thread_stop_req.store(false, std::memory_order_release);
#endif
				EnableInterrupt();
				return controlErr;
			}

			fprintf(stderr, "[RESIZE] driver stage=mode-reopened %dx%d\n",
			        (int)VModes[cur_mode].viXsize, (int)VModes[cur_mode].viYsize);
			fflush(stderr);

			WriteMacInt32(ParamPtr + csBaseAddr, screen_base);
			csSave->saveBaseAddr = screen_base;
			csSave->saveData = VModes[cur_mode].viAppleID;
			csSave->saveMode = VModes[cur_mode].viAppleMode;
			csSave->savePage = ReadMacInt16(ParamPtr + csPage);

			if (drv != NULL) {
				video_set_palette();
				ApplyGammaRamp();
				drv->update_palette();
			}
			{
				const uint32 bpp = (uint32)mac_depth_of_video_depth(VModes[cur_mode].viAppleMode);
				VideoRecordConfirmedModeSwitch(VModes[cur_mode].viAppleID,
				                               VModes[cur_mode].viAppleMode,
				                               bpp, bpp,
				                               VModes[cur_mode].viRowBytes,
				                               (int)VModes[cur_mode].viXsize,
				                               (int)VModes[cur_mode].viYsize,
				                               screen_base);
			}

			// Enable interrupts and resume redraw thread
#ifndef USE_CPU_EMUL_SERVICES
			thread_stop_req.store(false, std::memory_order_release);
#endif
			EnableInterrupt();
			return noErr;
		}
	}
	return paramErr;
}
#endif

#ifdef SHEEPSHAVER
static bool is_cursor_in_mac_screen()
{
	int windowX, windowY;
	int windowWidth, windowHeight;
	float cursorX, cursorY;
	int deltaX, deltaY;
	bool out;
	
	// TODO figure out a check for full screen mode
	if (display_type == DISPLAY_SCREEN)
		return true; 

	if (display_type == DISPLAY_WINDOW) {

		if (sdl_window == NULL || SDL_GetMouseFocus() != sdl_window)
			return false;

		if (sdl_video_driver_is_wayland())
			return true;

		if (!SDL_GetWindowPosition(sdl_window, &windowX, &windowY) ||
		    !SDL_GetWindowSize(sdl_window, &windowWidth, &windowHeight))
			return false;
		SDL_GetGlobalMouseState(&cursorX, &cursorY);
		deltaX = (int)cursorX - windowX;
		deltaY = (int)cursorY - windowY;
		D(bug("cursor relative {%d,%d}\n", deltaX, deltaY));
		out = deltaX >= 0 && deltaX < windowWidth &&
				deltaY >= 0 && deltaY < windowHeight;
		D(bug("cursor in window? %s\n", out? "yes" : "no"));
		return out;
	}

	return false;
}
#endif
	
void SDL_monitor_desc::switch_to_current_mode(void)
{
#ifdef SHEEPSHAVER
	const int prior_mode = vmode_index_valid(s_last_working_vmode)
		? s_last_working_vmode : cur_mode;
	int active_mode = prior_mode;
	bool target_opened = false;
	try_switch_to_mode(cur_mode, prior_mode, &active_mode, &target_opened);
#else
	// Close and reopen display
	LOCK_EVENTS;
	video_close();
#ifdef SHEEPSHAVER
	// Invalidate cached 2D accel and Hosted OpenGL drawables as soon as the
	// display closes, so even a reopen recovery back to prior_mode bumps gen.
	VideoBumpDisplayModeGeneration();
#endif
	video_open();
	UNLOCK_EVENTS;

	if (drv == NULL) {
		ErrorAlert(STR_OPEN_WINDOW_ERR);
		QuitEmulator();
	}
#endif
}

bool VideoSwitchToCurrentModeForSnapshot(void)
{
	if (VideoMonitors.empty())
		return false;
#ifdef SHEEPSHAVER
	const int requested_mode = cur_mode;
	const int prior_mode = vmode_index_valid(s_last_working_vmode)
		? s_last_working_vmode : cur_mode;
	const bool had_redraw = redraw_thread_active;
	if (had_redraw && !pause_redraw_for_mode_switch()) {
		cur_mode = prior_mode;
		return false;
	}
	SDL_monitor_desc *monitor = static_cast<SDL_monitor_desc *>(VideoMonitors[0]);
	int active_mode = prior_mode;
	bool target_opened = false;
	monitor->try_switch_to_mode(requested_mode, prior_mode, &active_mode, &target_opened);
	if (target_opened && drv != NULL) {
		const uint32 bpp = (uint32)mac_depth_of_video_depth(VModes[cur_mode].viAppleMode);
		VideoRecordConfirmedModeSwitch(VModes[cur_mode].viAppleID,
		                               VModes[cur_mode].viAppleMode,
		                               bpp, bpp,
		                               VModes[cur_mode].viRowBytes,
		                               (int)VModes[cur_mode].viXsize,
		                               (int)VModes[cur_mode].viYsize,
		                               screen_base);
	} else {
		const uint32 active_bpp = vmode_index_valid(active_mode)
			? (uint32)mac_depth_of_video_depth(VModes[active_mode].viAppleMode) : 0;
		VideoRecordModeReopenFailure(
			controlErr, drv != NULL,
			vmode_index_valid(active_mode) ? VModes[active_mode].viAppleID : 0,
			vmode_index_valid(active_mode) ? VModes[active_mode].viAppleMode : 0,
			active_bpp, active_bpp,
			vmode_index_valid(active_mode) ? VModes[active_mode].viRowBytes : 0,
			vmode_index_valid(active_mode) ? (int)VModes[active_mode].viXsize : 0,
			vmode_index_valid(active_mode) ? (int)VModes[active_mode].viYsize : 0,
			screen_base);
	}
	if (had_redraw || redraw_thread_active) {
#ifndef USE_CPU_EMUL_SERVICES
		thread_stop_req.store(false, std::memory_order_release);
#endif
	}
	return target_opened && drv != NULL;
#else
	const bool had_redraw = redraw_thread_active;
	if (had_redraw) {
		thread_stop_ack = false;
		thread_stop_req = true;
		while (!thread_stop_ack) ;
	}
	VideoMonitors[0]->switch_to_current_mode();
	if (had_redraw) {
		thread_stop_req = false;
	}
	return drv != NULL;
#endif
}


/*
 *  Can we set the MacOS cursor image into the window?
 */

#ifdef SHEEPSHAVER
bool video_can_change_cursor(void)
{
	return PrefsFindBool("hardcursor");
}
#endif


/*
 *  Set cursor image for window
 */

#ifdef SHEEPSHAVER
/* #431 host-side cursor triage.
 *
 * The guest side is already exonerated by measurement: cscSetHardwareCursor is
 * called and ACCEPTED every time (40/40, zero rejections on any of its five
 * controlErr paths), so the invisible cursor is somewhere below this line. The
 * candidates here are equally indistinguishable from the symptom alone, so they
 * are counted rather than guessed:
 *
 *   no_sdl_cursor  the early-return below. sdl_cursor is only ever created in
 *                  adapt_to_video_mode(), which runs BEFORE the guest supplies a
 *                  cursor image; if that creation failed, every later call here
 *                  is a permanent no-op and nothing is ever displayed.
 *   mag_failed     MagCursor() returned NULL (allocation failure).
 *   hidden         we reached SDL_SetCursor but chose SDL_HideCursor because the
 *                  guest said the cursor is invisible -- a correct behaviour that
 *                  looks identical to a bug from the outside.
 *   shown          the good path: a cursor was created and shown.
 */
static uint64 vsc_calls = 0, vsc_no_sdl_cursor = 0, vsc_mag_failed = 0;
static uint64 vsc_hidden = 0, vsc_shown = 0;
static bool vsc_report_armed = false;

static void vsc_report(void)
{
	fprintf(stderr, "[HWCURSOR-HOST] video_set_cursor: calls=%llu shown=%llu hidden=%llu "
	        "no-op={sdl_cursor-null=%llu MagCursor-failed=%llu}\n",
	        (unsigned long long)vsc_calls, (unsigned long long)vsc_shown,
	        (unsigned long long)vsc_hidden, (unsigned long long)vsc_no_sdl_cursor,
	        (unsigned long long)vsc_mag_failed);
	fprintf(stderr, "[HWCURSOR-HOST] MagCursor: calls=%llu size=[%d..%d] "
	        "all-zero-bits=%llu create-failed=%llu  (size 1 or all-zero bits is an "
	        "INVISIBLE cursor that every other counter reports as success)\n",
	        (unsigned long long)mag_calls,
	        mag_calls ? mag_min_size : 0, mag_calls ? mag_max_size : 0,
	        (unsigned long long)mag_empty_bits, (unsigned long long)mag_create_failed);
}

/* #636. Separate from video_set_cursor() because the guest changes SHAPE and POSITION
 * independently and at very different rates -- a boot logs ~40 shape changes against
 * hundreds of position updates -- so pushing a whole cursor image per move would be
 * wasteful. Position-only updates are cheap.
 *
 * Technical reason: video_set_cursor_position is invoked from the PPC emulation thread
 * when guest MMIO writes or hardware cursor calls update position. macOS Cocoa/AppKit
 * requires window/cursor manipulation calls (such as SDL_WarpMouseInWindow) to run
 * strictly on the main thread; calling them directly on the emulation thread triggers
 * an AppKit thread assertion SIGTRAP (exit 133).
 *
 * No Cocoa operation is legal here. SDL publishes the cursor position and dirty
 * rectangle together under sdl_update_video_mutex, then schedules the existing
 * main-thread presenter. In plain terms: record the move here, but let the main
 * thread touch the macOS window.
 */
void video_set_cursor_position(int x, int y, bool visible)
{
	/* Map only the guest cursor anchor; its 16x16 bitmap remains host-sized. */
	if (guest_surface) {
		int host_width = 0, host_height = 0;
		ati_published_host_extent(host_width, host_height);
		if (host_width > 0)
			ati_guest_to_host_point(x, y, host_width, host_height);
	}

	const int old_x = last_cursor_x;
	const int old_y = last_cursor_y;
	const int old_w = last_cursor_w;
	const int old_h = last_cursor_h;
	const int old_hot_x = last_cursor_hot_x;
	const int old_hot_y = last_cursor_hot_y;
	const bool old_visible = last_cursor_visible;
	int hot_x = 1, hot_y = 1, cw = 16, ch = 16;
	{
		VideoCursorImage img = {};
		uint8 bw_cur[68] = {};
		VideoSnapshotCursorState(&img, bw_cur);
		const bool blank = cursor_image_is_blank(img, bw_cur);
		cursor_image_hotspot(img, bw_cur, blank, hot_x, hot_y);
		cursor_image_dimensions(img, blank, cw, ch);
	}
	if (!visible) {
		/* This shared API also serves the generic video driver, where false is a
		 * real hide request. ATI transient parks are filtered at nw_ati_cursor_edge,
		 * so honoring false here cannot reintroduce the park flicker. */
		if (sdl_update_video_mutex && guest_surface && old_visible) {
			const SDL_Rect cursor = {old_x - old_hot_x, old_y - old_hot_y, old_w, old_h};
			SDL_LockMutex(sdl_update_video_mutex);
			/* Read the extent under the mutex: the ATI tick may replace the
			 * staging surface when the guest changes mode (#2660). */
			const SDL_Rect bounds = {0, 0, guest_surface->w, guest_surface->h};
			last_cursor_visible = false;
			SDL_Rect clipped;
			if (SDL_GetRectIntersection(&cursor, &bounds, &clipped))
				SDL_GetRectUnion(&sdl_update_video_rect, &clipped,
				                 &sdl_update_video_rect);
			SDL_UnlockMutex(sdl_update_video_mutex);
			schedule_refresh_present();
		} else {
			last_cursor_visible = false;
		}
		return;
	}
	static const bool trace = [] {
		const char *e = getenv("NS_M18_SDL_CURSOR_TRACE");
		return e && e[0] && e[0] != '0';
	}();
	static unsigned trace_count = 0;
	if (trace && trace_count++ < 4096)
		fprintf(stderr, "[SDL-CURSOR] #%u %d,%d -> %d,%d delta=%d,%d\n",
		        trace_count, old_x, old_y, x, y, x - old_x, y - old_y);
	/* The ATI cursor observer can report each stable coordinate twice. Do not
	 * queue another host present for unchanged state: that gives evenly spaced
	 * guest motion an alternating amount of compositor work. Keep this after
	 * the trace so a no-op callback remains observable to diagnostics. */
	if (x == old_x && y == old_y &&
	    cw == old_w && ch == old_h &&
	    hot_x == old_hot_x && hot_y == old_hot_y &&
	    old_visible)
		return;
	/* Native ATI does not dirty VRAM for a host-composited cursor. Publish the
	 * old and new cursor regions (up to 32x32) ourselves, then queue the normal
	 * main-thread present. Without this, cursor-only moves wait for unrelated
	 * guest drawing. The position and dirty rectangle are one mutex transaction
	 * because the compositor reads both under this mutex; publishing the coordinate
	 * first can pair a new sprite position with an old dirty rectangle and leave a
	 * transient stale cursor. The compositor receives a sub-rectangle, so it must
	 * use its local origin. */
	if (sdl_update_video_mutex && guest_surface) {
		const SDL_Rect old_cursor = {old_x - old_hot_x, old_y - old_hot_y, old_w, old_h};
		const SDL_Rect new_cursor = {x - hot_x, y - hot_y, cw, ch};
		SDL_LockMutex(sdl_update_video_mutex);
		/* Under the mutex for the same reason as the hide path above. */
		const SDL_Rect bounds = {0, 0, guest_surface->w, guest_surface->h};
		last_cursor_x = x;
		last_cursor_y = y;
		last_cursor_w = cw;
		last_cursor_h = ch;
		last_cursor_hot_x = hot_x;
		last_cursor_hot_y = hot_y;
		last_cursor_visible = true;
		const SDL_Rect cursors[] = {old_cursor, new_cursor};
		for (int i = old_visible ? 0 : 1; i < 2; ++i) {
			SDL_Rect clipped;
			if (SDL_GetRectIntersection(&cursors[i], &bounds, &clipped))
				SDL_GetRectUnion(&sdl_update_video_rect, &clipped,
				                 &sdl_update_video_rect);
		}
		SDL_UnlockMutex(sdl_update_video_mutex);
		schedule_refresh_present();
	} else {
		/* Startup/headless fallback: no SDL compositor can race this state yet,
		 * but retain the last real position for the first available surface. */
		last_cursor_x = x;
		last_cursor_y = y;
		last_cursor_w = cw;
		last_cursor_h = ch;
		last_cursor_hot_x = hot_x;
		last_cursor_hot_y = hot_y;
		last_cursor_visible = true;
	}
}

void video_set_cursor(void)
{
	if (!vsc_report_armed) { vsc_report_armed = true; atexit(vsc_report); }
	vsc_calls++;

	VideoCursorImage cur_img = {};
	uint8 bw_cur[68] = {};
	VideoSnapshotCursorState(&cur_img, bw_cur);

	if (s_ati_native_scanout_active && sdl_update_video_mutex && guest_surface &&
	    last_cursor_visible) {
		int hot_x = 1, hot_y = 1, cw = 16, ch = 16;
		const bool blank = cursor_image_is_blank(cur_img, bw_cur);
		cursor_image_hotspot(cur_img, bw_cur, blank, hot_x, hot_y);
		cursor_image_dimensions(cur_img, blank, cw, ch);
		const SDL_Rect old_cursor = {last_cursor_x - last_cursor_hot_x,
		                             last_cursor_y - last_cursor_hot_y,
		                             last_cursor_w, last_cursor_h};
		const SDL_Rect new_cursor = {last_cursor_x - hot_x,
		                             last_cursor_y - hot_y, cw, ch};
		SDL_LockMutex(sdl_update_video_mutex);
		const SDL_Rect bounds = {0, 0, guest_surface->w, guest_surface->h};
		last_cursor_w = cw;
		last_cursor_h = ch;
		last_cursor_hot_x = hot_x;
		last_cursor_hot_y = hot_y;
		const SDL_Rect cursors[] = {old_cursor, new_cursor};
		for (int i = 0; i < 2; ++i) {
			SDL_Rect clipped;
			if (SDL_GetRectIntersection(&cursors[i], &bounds, &clipped))
				SDL_GetRectUnion(&sdl_update_video_rect, &clipped,
				                 &sdl_update_video_rect);
		}
		SDL_UnlockMutex(sdl_update_video_mutex);
		schedule_refresh_present();
	}

	// Set new cursor image on the SDL main thread (keeps Cocoa cursor ops and
	// sdl_cursor ownership on thread 0, matching adapt_to_video_mode()).
	const bool want_visible = (private_data == NULL || private_data->cursorVisible);
	run_sdl_main_sync([want_visible]() {
		if (!sdl_cursor) {
			vsc_no_sdl_cursor++;
			return;
		}
		SDL_DestroyCursor(sdl_cursor);
		sdl_cursor = MagCursor(true);
		if (!sdl_cursor) {
			vsc_mag_failed++;
			return;
		}
		if (want_visible) vsc_shown++; else vsc_hidden++;
		want_visible ? SDL_ShowCursor() : SDL_HideCursor();
		SDL_SetCursor(sdl_cursor);

		// XXX Windows apparently needs an extra mouse event to
		// make the new cursor image visible.
		// On Mac, if mouse is grabbed, SDL_ShowCursor() recenters the
		// mouse, we have to put it back.
		bool move = false;
#ifdef WIN32
		move = true;
#elif defined(__APPLE__)
		move = mouse_grabbed;
#endif
		if (move && SDL_CursorVisible()) {
			if (is_cursor_in_mac_screen()) {
				float x, y;
				SDL_GetMouseState(&x, &y);
				D(bug("WarpMouse to {%d,%d} via video_set_cursor\n", x, y));
				SDL_WarpMouseInWindow(sdl_window, x, y);
			}
		}
	});
}
#endif


/*
 *  Keyboard-related utilify functions
 */

static bool is_hotkey_down(SDL_KeyboardEvent const &key)
{
	int hotkey = PrefsFindInt32("hotkey");
	if (!hotkey) hotkey = 1;
	return (ctrl_down || (key.mod & SDL_KMOD_CTRL) || !(hotkey & 1)) &&
			(opt_down || (key.mod & SDL_KMOD_ALT) || !(hotkey & 2)) &&
			(cmd_down || (key.mod & SDL_KMOD_GUI) || !(hotkey & 4));
}

static int modify_opt_cmd(int code) {
	static bool f, c;
	if (!f) {
		f = true;
		c = PrefsFindBool("swap_opt_cmd");
	}
	if (c) {
		// Both Option keys swap to Command; Command has only one code to swap back
		// to, so it becomes the left Option. Omitting the right-hand Option here
		// would leave that one key un-swapped once the two sides became distinct.
		switch (code) {
			case 0x37: return ADBModifierKeycode(ADB_MODIFIER_OPTION_LEFT);
			case 0x3a: case 0x7c: return ADBModifierKeycode(ADB_MODIFIER_COMMAND);
		}
	}
	return code;
}

/*
 *  Translate key event to Mac keycode, returns CODE_INVALID if no keycode was found
 *  and CODE_HOTKEY if the key was recognized as a hotkey
 */

static int event2keycode(SDL_KeyboardEvent const &key, bool key_down)
{
	// Physical JIS and ISO keys: match USB HID scancodes before SDLK_* keysyms
	// so host layouts (and SDL3 Cocoa/IME reporting SDLK_UNKNOWN or colliding
	// keysyms such as SDLK_GRAVE / SDLK_BACKSLASH / SDLK_LESS / SDLK_UNDERSCORE /
	// SDLK_COMMA) land on the exact Apple Extended Keyboard II / JIS / ISO raw
	// ADB keycodes instead of returning CODE_INVALID or colliding with ANSI keys.
	// Original fix verified against SDL3 SDL_scancode.h / SDL_keycode.h and
	// kanjitalk755/macemu 78c5a920df (absent upstream too).
	switch (key.scancode) {
	case SDL_SCANCODE_NONUSBACKSLASH: return 0x0a; // ISO section/tilde/backslash key between Left Shift and Z
	case SDL_SCANCODE_KP_COMMA:       return 0x5f; // JIS keypad comma
	case SDL_SCANCODE_INTERNATIONAL1: return 0x5e; // JIS underscore / ro
	case SDL_SCANCODE_INTERNATIONAL3: return 0x5d; // JIS yen / pipe
	case SDL_SCANCODE_LANG1:          return 0x68; // JIS kana
	case SDL_SCANCODE_LANG2:          return 0x66; // JIS eisu
	default: break;
	}

	switch (key.key) {
	case SDLK_A: return 0x00;
	case SDLK_B: return 0x0b;
	case SDLK_C: return 0x08;
	case SDLK_D: return 0x02;
	case SDLK_E: return 0x0e;
	case SDLK_F: return 0x03;
	case SDLK_G: return 0x05;
	case SDLK_H: return 0x04;
	case SDLK_I: return 0x22;
	case SDLK_J: return 0x26;
	case SDLK_K: return 0x28;
	case SDLK_L: return 0x25;
	case SDLK_M: return 0x2e;
	case SDLK_N: return 0x2d;
	case SDLK_O: return 0x1f;
	case SDLK_P: return 0x23;
	case SDLK_Q: return 0x0c;
	case SDLK_R: return 0x0f;
	case SDLK_S: return 0x01;
	case SDLK_T: return 0x11;
	case SDLK_U: return 0x20;
	case SDLK_V: return 0x09;
	case SDLK_W: return 0x0d;
	case SDLK_X: return 0x07;
	case SDLK_Y: return 0x10;
	case SDLK_Z: return 0x06;

	case SDLK_1: case SDLK_EXCLAIM: return 0x12;
	case SDLK_2: case SDLK_AT: return 0x13;
	case SDLK_3: case SDLK_HASH: return 0x14;
	case SDLK_4: case SDLK_DOLLAR: return 0x15;
	case SDLK_5: return 0x17;
	case SDLK_6: return 0x16;
	case SDLK_7: return 0x1a;
	case SDLK_8: return 0x1c;
	case SDLK_9: return 0x19;
	case SDLK_0: return 0x1d;

	case SDLK_GRAVE: case 167: return 0x32;
	case SDLK_MINUS: case SDLK_UNDERSCORE: return 0x1b;
	case SDLK_EQUALS: case SDLK_PLUS: return 0x18;
	case SDLK_LEFTBRACKET: return 0x21;
	case SDLK_RIGHTBRACKET: return 0x1e;
	case SDLK_BACKSLASH: return 0x2a;
	case SDLK_SEMICOLON: case SDLK_COLON: return 0x29;
	case SDLK_APOSTROPHE: case SDLK_DBLAPOSTROPHE: return 0x27;
	case SDLK_COMMA: case SDLK_LESS: return 0x2b;
	case SDLK_PERIOD: case SDLK_GREATER: return 0x2f;
	case SDLK_SLASH: case SDLK_QUESTION: return 0x2c;

	case SDLK_TAB: if (is_hotkey_down(key)) {if (!key_down) drv->suspend(); return CODE_HOTKEY;} else return 0x30;
	case SDLK_RETURN: if (is_hotkey_down(key)) {if (!key_down) toggle_fullscreen = true; return CODE_HOTKEY;} else return 0x24;
	case SDLK_SPACE: return 0x31;
	case SDLK_BACKSPACE: return 0x33;

	case SDLK_DELETE: return 0x75;
	case SDLK_INSERT: return 0x72;
	case SDLK_HOME: case SDLK_HELP: return 0x73;
	case SDLK_END: return 0x77;
	case SDLK_PAGEUP: return 0x74;
	case SDLK_PAGEDOWN: return 0x79;

	// Right-hand modifiers carry their own Apple Extended Keyboard II codes: the
	// guest's KeyMap can tell the two sides apart, so folding them onto the
	// left-hand codes threw away information the keyboard we advertise really has.
	// Command is the one genuine exception -- the ADB bus has a single Command
	// code for both physical keys. See shared/include/adb_keycodes.h.
	case SDLK_LCTRL: return ADBModifierKeycode(ADB_MODIFIER_CONTROL_LEFT);
	case SDLK_RCTRL: return ADBModifierKeycode(ADB_MODIFIER_CONTROL_RIGHT);
	case SDLK_LSHIFT: return ADBModifierKeycode(ADB_MODIFIER_SHIFT_LEFT);
	case SDLK_RSHIFT: return ADBModifierKeycode(ADB_MODIFIER_SHIFT_RIGHT);
	case SDLK_LALT: return ADBModifierKeycode(ADB_MODIFIER_OPTION_LEFT);
	case SDLK_RALT: return ADBModifierKeycode(ADB_MODIFIER_OPTION_RIGHT);
	case SDLK_LGUI: case SDLK_RGUI: return ADBModifierKeycode(ADB_MODIFIER_COMMAND);
	case SDLK_MENU: return 0x32;
	case SDLK_CAPSLOCK: return ADBModifierKeycode(ADB_MODIFIER_CAPS_LOCK);
	case SDLK_NUMLOCKCLEAR: return 0x47;

	case SDLK_UP: return 0x3e;
	case SDLK_DOWN: return 0x3d;
	case SDLK_LEFT: return 0x3b;
	case SDLK_RIGHT: return 0x3c;

	case SDLK_ESCAPE:
		if (is_hotkey_down(key)) {
			if (!key_down) {
				quit_full_screen = true;
				if (ns_should_trigger_emerg_quit(console_managed())) {
					emerg_quit = true;
				} else {
					static bool logged_ctrl_esc_disabled = false;
					if (!logged_ctrl_esc_disabled) {
						logged_ctrl_esc_disabled = true;
						fprintf(stderr, "[SDL3] Ctrl+Esc emergency quit disabled in managed mode\n");
					}
				}
			}
			return CODE_HOTKEY;
		} else {
			return 0x35;
		}

	case SDLK_F1: if (is_hotkey_down(key)) {if (!key_down) SysMountFirstFloppy(); return CODE_HOTKEY;} else return 0x7a;
	case SDLK_F2: return 0x78;
	case SDLK_F3: return 0x63;
	case SDLK_F4: return 0x76;
	case SDLK_F5: return 0x60;
	case SDLK_F6: return 0x61;
	case SDLK_F7: return 0x62;
	case SDLK_F8: return 0x64;
	case SDLK_F9: return 0x65;
	case SDLK_F10: return 0x6d;
	case SDLK_F11: return 0x67;
	case SDLK_F12: return 0x6f;

	case SDLK_PRINTSCREEN: return 0x69;
	case SDLK_SCROLLLOCK: return 0x6b;
	case SDLK_PAUSE: return 0x71;

	case SDLK_KP_0: return 0x52;
	case SDLK_KP_1: return 0x53;
	case SDLK_KP_2: return 0x54;
	case SDLK_KP_3: return 0x55;
	case SDLK_KP_4: return 0x56;
	case SDLK_KP_5: return 0x57;
	case SDLK_KP_6: return 0x58;
	case SDLK_KP_7: return 0x59;
	case SDLK_KP_8: return 0x5b;
	case SDLK_KP_9: return 0x5c;
	case SDLK_KP_PERIOD: return 0x41;
	case SDLK_KP_PLUS: return 0x45;
	case SDLK_KP_MINUS: return 0x4e;
	case SDLK_KP_MULTIPLY: return 0x43;
	case SDLK_KP_DIVIDE: return 0x4b;
	case SDLK_KP_ENTER: return 0x4c;
	case SDLK_KP_EQUALS: return 0x51;
	}
	D(bug("Unhandled SDL keysym: %d\n", key.sym));
	return CODE_INVALID;
}

static void force_complete_window_refresh()
{
	if (display_type == DISPLAY_WINDOW) {
#ifdef ENABLE_VOSF
		if (use_vosf) {	// VOSF refresh
			LOCK_VOSF;
			PFLAG_SET_ALL;
			UNLOCK_VOSF;
		}
#endif
		// Ensure each byte of the_buffer_copy differs from the_buffer to force a full update.
		const VIDEO_MODE &mode = VideoMonitors[0]->get_current_mode();
		const int len = VIDEO_MODE_ROW_BYTES * VIDEO_MODE_Y;
		for (int i = 0; i < len; i++)
			the_buffer_copy[i] = !the_buffer[i];
	}
}

/*
 *  SDL event handling
 */

// Return values for our SDL_SetEventFilter() callback.
// NOTE (#3335): SDL_AddEventWatch() ignores callback return values; only
// SDL_SetEventFilter() honors false (EVENT_DROP_FROM_QUEUE) to prevent events
// from entering SDL's queue.
static constexpr bool EVENT_DROP_FROM_QUEUE = false;
static constexpr bool EVENT_ADD_TO_QUEUE    = true;

static void install_sdl_event_filter()
{
	if (did_install_event_filter)
		return;
	SDL_EventFilter existing = NULL;
	void *existing_userdata = NULL;
	if (SDL_GetEventFilter(&existing, &existing_userdata) && existing != &on_sdl_event_generated) {
		prev_event_filter = existing;
		prev_event_filter_userdata = existing_userdata;
	} else {
		prev_event_filter = NULL;
		prev_event_filter_userdata = NULL;
	}
	SDL_SetEventFilter(&on_sdl_event_generated, NULL);
	did_install_event_filter = true;
}

static void uninstall_sdl_event_filter()
{
	if (!did_install_event_filter)
		return;
	SDL_EventFilter current = NULL;
	void *current_userdata = NULL;
	if (SDL_GetEventFilter(&current, &current_userdata) && current == &on_sdl_event_generated) {
		SDL_EventFilter prev = prev_event_filter;
		void *prev_userdata = prev_event_filter_userdata;
		SDL_SetEventFilter(prev, prev_userdata);
		prev_event_filter = NULL;
		prev_event_filter_userdata = NULL;
	}
	did_install_event_filter = false;
}

#ifdef SHEEPSHAVER
static std::mutex s_drop_batch_mutex;
static bool s_drop_batch_active = false;
static std::vector<std::string> s_drop_batch_paths;
#endif

// Some events need to be processed or dropped as SDL generates them.
// Registered via SDL_SetEventFilter() so returning EVENT_DROP_FROM_QUEUE (false)
// actually prevents the event from being added to SDL's event queue.
#ifdef SHEEPSHAVER
static std::atomic<uint32_t> s_sleep_swallow_scancode{0};
static std::atomic<uint32_t> s_sleep_swallow_mouse_button{0};
#endif

static bool SDLCALL on_sdl_event_generated(void *userdata, SDL_Event *event)
{
	(void)userdata;

	// Host-input lockout: drop all non-synthetic mouse/keyboard/text/drop events before
	// they enter SDL's queue so an automated test cannot be disturbed by physical host
	// input. Synthetic events carry VNC_SYNTHETIC_INPUT_ID in `which` and fall through.
	if (ns_input_lockout_should_drop_event(event, ns_input_lockout_enabled()))
		return EVENT_DROP_FROM_QUEUE;

#ifdef SHEEPSHAVER
	if (ns_vm_sleep_is_active()) {
		switch (event->type) {
		case SDL_EVENT_KEY_DOWN:
			if (!event->key.repeat) {
				if (event->key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID)
					ns_rpc_emit_user_input_observed("keyboard");
				if (event->key.scancode != 0)
					s_sleep_swallow_scancode.store((uint32_t)event->key.scancode,
					                               std::memory_order_release);
				ns_vm_sleep_request_wake("sdl-key");
			}
			return EVENT_DROP_FROM_QUEUE;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
			if (event->button.which != VNC_SYNTHETIC_INPUT_ID)
				ns_rpc_emit_user_input_observed("mouse");
			if (event->button.button != 0)
				s_sleep_swallow_mouse_button.store((uint32_t)event->button.button,
				                                   std::memory_order_release);
			ns_vm_sleep_request_wake("sdl-mouse");
			return EVENT_DROP_FROM_QUEUE;
		case SDL_EVENT_KEY_UP:
		case SDL_EVENT_TEXT_INPUT:
		case SDL_EVENT_TEXT_EDITING:
		case SDL_EVENT_MOUSE_MOTION:
		case SDL_EVENT_MOUSE_BUTTON_UP:
		case SDL_EVENT_MOUSE_WHEEL:
			return EVENT_DROP_FROM_QUEUE;
		default:
			break;
		}
	} else {
		if (event->type == SDL_EVENT_KEY_UP) {
			const uint32_t sc = (uint32_t)event->key.scancode;
			uint32_t expected = sc;
			if (sc != 0 && s_sleep_swallow_scancode.compare_exchange_strong(
			                   expected, 0, std::memory_order_acq_rel)) {
				return EVENT_DROP_FROM_QUEUE;
			}
		} else if (event->type == SDL_EVENT_MOUSE_BUTTON_UP) {
			const uint32_t btn = (uint32_t)event->button.button;
			uint32_t expected = btn;
			if (btn != 0 && s_sleep_swallow_mouse_button.compare_exchange_strong(
			                    expected, 0, std::memory_order_acq_rel)) {
				return EVENT_DROP_FROM_QUEUE;
			}
		}
	}
#endif

	switch (event->type) {
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
			if (event->button.button == SDL_BUTTON_LEFT && !mouse_grabbed &&
			    !PrefsFindBool("hardcursor") &&
			    event->button.which != VNC_SYNTHETIC_INPUT_ID) {
				// This callback is SDL's native event-generation seam. Capture
				// here so Cocoa window work stays on the application main thread,
				// and swallow the host activation click before the redraw thread.
				if (request_mouse_grab_on_main_thread(true, "click")) {
#ifdef SHEEPSHAVER
					ns_rpc_emit_user_input_observed("mouse");
#endif
					suppress_capture_click_release.store(true, std::memory_order_release);
					// This click never reaches handle_events, so the edge
					// gesture would not know a button is down. Click-to-capture
					// and KEEP HOLDING is an ordinary drag, and it must suspend
					// the gesture like any other (#430).
					edge_release_lock_acquire();
					if (!ns_input_lockout_enabled()) {
						edge_release_buttons |= 1u << SDL_BUTTON_LEFT;
						edge_release.set_buttons_down(true);
					}
					edge_release_lock_release();
					return EVENT_DROP_FROM_QUEUE;
				}
			}
			break;

		case SDL_EVENT_MOUSE_BUTTON_UP:
			if (event->button.button == SDL_BUTTON_LEFT &&
			    event->button.which != VNC_SYNTHETIC_INPUT_ID &&
			    suppress_capture_click_release.exchange(false, std::memory_order_acq_rel)) {
				edge_release_lock_acquire();
				edge_release_buttons &= ~(1u << SDL_BUTTON_LEFT);
				edge_release.set_buttons_down((edge_release_buttons | edge_release_vnc_buttons) != 0);
				edge_release_lock_release();
				return EVENT_DROP_FROM_QUEUE;
			}
			break;

		case SDL_EVENT_WINDOW_FOCUS_GAINED:
			if (sdl_window && event->window.windowID == SDL_GetWindowID(sdl_window)) {
				s_sdl3_window_focused.store(true, std::memory_order_release);
#ifdef SHEEPSHAVER
				ns_rpc_emit_focus_changed(true);
#endif
			}
			break;

		case SDL_EVENT_WINDOW_FOCUS_LOST:
			if (sdl_window && event->window.windowID == SDL_GetWindowID(sdl_window)) {
				s_sdl3_window_focused.store(false, std::memory_order_release);
#ifdef SHEEPSHAVER
				ns_rpc_emit_focus_changed(false);
			s_sleep_swallow_scancode.store(0, std::memory_order_release);
			s_sleep_swallow_mouse_button.store(0, std::memory_order_release);
#endif
			}
			suppress_capture_click_release.store(false, std::memory_order_release);
			suppress_hotkey_f5_release.store(false, std::memory_order_release);
			// A button-up delivered to another window never reaches us, and a
			// mask stuck non-zero suspends the gesture for the rest of the
			// session -- silently, leaving the hotkey as the only way out, which
			// is the thing this feature exists to remove.
			edge_release_lock_acquire();
			edge_release_buttons = 0;
			edge_release.set_buttons_down(edge_release_vnc_buttons != 0);
			edge_release_lock_release();
			// Queue release even if an off-main-thread click's capture callback
			// has not executed yet; SDL preserves main-thread callback order.
			request_mouse_grab_on_main_thread(false, "focus-lost");
			break;

		case SDL_EVENT_KEY_DOWN: {
			SDL_KeyboardEvent const &key = event->key;
			if (key.key == SDLK_F5 &&
			    key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID &&
			    !PrefsFindBool("hardcursor")) {
				if (key.repeat) {
					if (suppress_hotkey_f5_release.load(std::memory_order_acquire))
						return EVENT_DROP_FROM_QUEUE;
				} else if (is_hotkey_down(key)) {
#ifdef SHEEPSHAVER
					ns_rpc_emit_user_input_observed("keyboard");
#endif
					suppress_hotkey_f5_release.store(true, std::memory_order_release);
					return EVENT_DROP_FROM_QUEUE;
				}
			}
		} break;

		case SDL_EVENT_KEY_UP: {
			SDL_KeyboardEvent const &key = event->key;
			if (key.key == SDLK_F5 &&
			    key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID &&
			    suppress_hotkey_f5_release.exchange(false, std::memory_order_acq_rel)) {
				if (drv && sdl_window && !PrefsFindBool("hardcursor"))
					request_mouse_grab_on_main_thread(!mouse_grabbed, "hotkey");
				return EVENT_DROP_FROM_QUEUE;
			}
		} break;

		case SDL_EVENT_DROP_BEGIN:
#ifdef SHEEPSHAVER
			if (console_managed()) {
				std::lock_guard<std::mutex> lock(s_drop_batch_mutex);
				s_drop_batch_active = true;
				s_drop_batch_paths.clear();
				return EVENT_DROP_FROM_QUEUE;
			}
#endif
			break;

		case SDL_EVENT_DROP_FILE:
#ifdef SHEEPSHAVER
			if (console_managed()) {
				std::string normalized;
				if (ns_normalize_drop_path(event->drop.data, normalized)) {
					bool emit_now = false;
					{
						std::lock_guard<std::mutex> lock(s_drop_batch_mutex);
						if (s_drop_batch_active) {
							if (s_drop_batch_paths.size() < 256)
								s_drop_batch_paths.push_back(std::move(normalized));
						} else {
							emit_now = true;
						}
					}
					if (emit_now) {
						const char *ptr = normalized.c_str();
						ns_rpc_emit_files_dropped(&ptr, 1);
					}
				}
				return EVENT_DROP_FROM_QUEUE;
			}
#endif
			CDROMDrop(event->drop.data);
			return EVENT_DROP_FROM_QUEUE;
			break;

		case SDL_EVENT_DROP_COMPLETE:
#ifdef SHEEPSHAVER
			if (console_managed()) {
				std::vector<std::string> batch;
				{
					std::lock_guard<std::mutex> lock(s_drop_batch_mutex);
					batch.swap(s_drop_batch_paths);
					s_drop_batch_active = false;
				}
				if (!batch.empty()) {
					std::vector<const char *> ptrs;
					ptrs.reserve(batch.size());
					for (const std::string &p : batch)
						ptrs.push_back(p.c_str());
					ns_rpc_emit_files_dropped(ptrs.data(), ptrs.size());
				}
				return EVENT_DROP_FROM_QUEUE;
			}
#endif
			break;
	}

	SDL_EventFilter prev = prev_event_filter;
	void *prev_userdata = prev_event_filter_userdata;
	if (prev)
		return prev(prev_userdata, event);
	return EVENT_ADD_TO_QUEUE;
}


#ifdef SHEEPSHAVER
/*
 *  #632: drag the window, the guest desktop follows.
 *
 *  A window drag is a continuum; the guest's mode list is not. Resize events
 *  are recorded here on the SDL thread and only PUBLISHED once the drag has
 *  settled, so a continuous drag produces exactly ONE guest mode change rather
 *  than one per frame.
 *
 *  The guest half deliberately does NOT live here. Switching resolution means
 *  asking the guest's own Display Manager to do it -- so QuickDraw, the Finder
 *  desktop and every open window are reconfigured exactly as they would be
 *  after a Monitors change -- and Display Manager may only be called at task
 *  time. See VideoServiceDynamicMode() in video.cpp, which runs on the
 *  sanctioned OP_IDLE_TIME seam.
 */
static bool dynamic_resize_enabled(void)
{
	// Default ON through the dynamic_resize preference. The environment remains
	// an explicit diagnostic override, shared with SiliconSheep's RPC path.
	static int on = -1;
	if (on < 0) {
		on = VideoDynamicModeEnabled() ? 1 : 0;
		fprintf(stderr, "[RESIZE] drag-resize -> guest mode change %s\n",
		        on ? "enabled" : "disabled by preference/NS_DYNAMIC_RESIZE");
	}
	return on == 1;
}

// How long the window size must hold still before we act on it.
static uint32 dynamic_resize_settle_ms(void)
{
	static uint32 ms = 0;
	if (ms == 0) {
		const char *e = getenv("NS_DYNAMIC_RESIZE_SETTLE_MS");
		long v = (e && *e) ? strtol(e, NULL, 0) : 350;
		if (v < 50) v = 50;
		if (v > 5000) v = 5000;
		ms = (uint32)v;
	}
	return ms;
}

static void note_window_resize(int w, int h, uint64_t event_time)
{
	if (w <= 0 || h <= 0 || w > 0xffff || h > 0xffff) return;
	if (!ns_should_emit_resize_request(console_managed(),
	                                   s_resolution_locked.load(std::memory_order_relaxed))) {
		resize_pending_wh.store(0, std::memory_order_relaxed);
		return;
	}
	const uint64_t suppress_until = s_chrome_resize_suppress_until_ns.load(std::memory_order_relaxed);
	if (suppress_until != 0 && (SDL_GetTicksNS() < suppress_until || (event_time != 0 && event_time < suppress_until))) {
		resize_pending_wh.store(0, std::memory_order_relaxed);
		return;
	}
	if (s_ati_window_fit_echo.consume(w, h, event_time)) {
		fprintf(stderr,"[ATI-RESIZE] ignored programmatic window-fit echo %dx%d\n",w,h);
		return;
	}
	if (!dynamic_resize_enabled() || display_type != DISPLAY_WINDOW)
		return;
	resize_pending_wh.store(((uint32_t)w << 16) | (uint32_t)h,
	                        std::memory_order_relaxed);
	resize_last_event_ms.store((uint64_t)SDL_GetTicks(), std::memory_order_relaxed);
}

// Called once per redraw tick. Publishes a settled size to the guest-side
// service, which picks the matching mode and drives Display Manager.
static void publish_settled_resize(void)
{
	if (!ns_should_emit_resize_request(console_managed(),
	                                   s_resolution_locked.load(std::memory_order_relaxed))) {
		resize_pending_wh.store(0, std::memory_order_relaxed);
		return;
	}
	if (!dynamic_resize_enabled())
		return;
	const uint32_t wh = resize_pending_wh.load(std::memory_order_relaxed);
	if (wh == 0)
		return;
	const uint64_t last = resize_last_event_ms.load(std::memory_order_relaxed);
	const uint64_t now = (uint64_t)SDL_GetTicks();
	if (now - last < dynamic_resize_settle_ms())
		return;
	resize_pending_wh.store(0, std::memory_order_relaxed);
	const int settled_w = (int)(wh >> 16);
	const int settled_h = (int)(wh & 0xffff);
	if (console_managed())
		ns_rpc_emit_resize_requested(settled_w, settled_h);
	else
		VideoRequestDynamicMode(settled_w, settled_h);
}

/*
 *  NS_DYNAMIC_RESIZE_TEST=WxH[@SECONDS] -- inject one settled resize request
 *  SECONDS after video init (default 60), without a physical window drag.
 *
 *  This exists because the interesting half of the feature is the guest-side
 *  Display Manager call, and a headless slot boot has no one to drag a window.
 *  It publishes through exactly the same entry point a real drag uses, so what
 *  it exercises is the real path and not a parallel one.
 */
static void inject_test_resize(void)
{
	static int parsed = -1;
	static int test_w = 0, test_h = 0;
	static uint64_t due_ms = 0;

	if (parsed < 0) {
		parsed = 0;
		const char *e = getenv("NS_DYNAMIC_RESIZE_TEST");
		if (e && *e) {
			int w = 0, h = 0;
			double after = 60.0;
			if (sscanf(e, "%dx%d@%lf", &w, &h, &after) >= 2 && w > 0 && h > 0) {
				parsed = 1;
				test_w = w;
				test_h = h;
				due_ms = (uint64_t)SDL_GetTicks() + (uint64_t)(after * 1000.0);
				fprintf(stderr, "[RESIZE] test armed: %dx%d at +%.1fs (direct injection; "
				        "the SDL event path is NOT exercised by this)\n", w, h, after);
			} else {
				fprintf(stderr, "[RESIZE] NS_DYNAMIC_RESIZE_TEST ignored: expected WxH[@SECONDS], got '%s'\n", e);
			}
		}
	}
	if (parsed != 1 || (uint64_t)SDL_GetTicks() < due_ms)
		return;
	parsed = 2;						// fire once

	// NOTE (#632 red team): an earlier version of this hook called
	// SDL_SetWindowSize() here to drive the real event path. Do NOT reinstate
	// it -- on macOS that HANGS the redraw thread, because window operations
	// belong to the main thread. It took the whole display with it and looked
	// like a feature bug rather than a test-harness bug.
	fprintf(stderr, "[RESIZE] test injection firing: %dx%d\n", test_w, test_h);
	VideoRequestDynamicMode(test_w, test_h);
}
#endif

static std::atomic<int> s_quit_dialog_choice{0};
static std::atomic<bool> s_quit_dialog_queued{false};

static void show_quit_dialog_on_main(void *)
{
	const SDL_MessageBoxButtonData buttons[] = {
		{ SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel" },
		{ SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Send Shutdown Signal" },
		{ 0, 2, "Force Quit" },
	};
	const SDL_MessageBoxData box = {
		SDL_MESSAGEBOX_WARNING, sdl_window,
		"Close this Mac?",
		"\"Send Shutdown Signal\" asks the guest to shut down normally "
		"(same as pressing a real Mac's power key) -- it may show its own "
		"dialog, or do nothing if the guest is unresponsive.\n\n"
		"\"Force Quit\" ends the emulator immediately. Anything the guest "
		"hasn't already saved will be lost.",
		SDL_arraysize(buttons), buttons, nullptr,
	};
	int choice = 0;
	if (SDL_ShowMessageBox(&box, &choice))
		s_quit_dialog_choice.store(choice, std::memory_order_release);
	/* Publish the choice before reopening the request gate. The redraw thread
	 * may consume the choice immediately, while keeping queued true for the
	 * modal box's lifetime prevents repeated quit events from opening
	 * overlapping AppKit dialogs. */
	s_quit_dialog_queued.store(false, std::memory_order_release);
}

static void request_quit_dialog_on_main(void)
{
	bool expected = false;
	if (!s_quit_dialog_queued.compare_exchange_strong(
			expected, true, std::memory_order_acq_rel))
		return;
	/* Cocoa requires the message box to run on the SDL main thread. The result
	 * is consumed by handle_events() on the redraw thread. Guest-shutdown input
	 * remains there, while Force Quit only publishes a CPU-unwind request; the
	 * emulation/main thread owns teardown after execute() returns. */
	if (!SDL_RunOnMainThread(show_quit_dialog_on_main, nullptr, false)) {
		fprintf(stderr, "[VIDEO] failed to schedule quit dialog: %s\n", SDL_GetError());
		s_quit_dialog_queued.store(false, std::memory_order_release);
	}
}

static void handle_quit_dialog_choice(void)
{
	switch (s_quit_dialog_choice.exchange(0, std::memory_order_acq_rel)) {
	case 1:
		ADBKeyDown(0x7f);
		ADBKeyUp(0x7f);
		break;
	case 2:
		RequestHostForceQuit();
		break;
	default:
		break;
	}
}

static void sync_hotkey_modifiers()
{
	ctrl_down = guest_keys.held(ADBModifierKeycode(ADB_MODIFIER_CONTROL_LEFT)) ||
	            guest_keys.held(ADBModifierKeycode(ADB_MODIFIER_CONTROL_RIGHT));
	opt_down = guest_keys.held(ADBModifierKeycode(ADB_MODIFIER_OPTION_LEFT)) ||
	           guest_keys.held(ADBModifierKeycode(ADB_MODIFIER_OPTION_RIGHT));
	cmd_down = guest_keys.held(ADBModifierKeycode(ADB_MODIFIER_COMMAND));
}

static void release_locked_out_input()
{
	if (!s_input_lockout.take_release())
		return;

	// Already delivered presses need a matching release. Run on the redraw
	// consumer so RPC cannot race a dequeued press or call into guest input.
	guest_keys.release_host([](unsigned code) {
		ADBKeyUp(code);
	});
	guest_buttons.release_host([](unsigned button) {
		HostMouseUp(button);
	});
	sync_hotkey_modifiers();
	edge_release_lock_acquire();
	edge_release_buttons = 0;
	edge_release.set_buttons_down(edge_release_vnc_buttons != 0);
	edge_release_lock_release();
}

static void deliver_mouse_wheel(bool down)
{
	const bool reverse = down ^ mouse_wheel_reverse;
	const int key = !mouse_wheel_mode ? (reverse ? 0x79 : 0x74) :
	                                   (reverse ? 0x3d : 0x3e);
	const int lines = mouse_wheel_mode ? mouse_wheel_lines : 1;
	for (int i = 0; i < lines; ++i) {
		ADBKeyDown(key);
		ADBKeyUp(key);
	}
}

// Turn SDL3's fractional wheel deltas into whole guest scroll steps.
// A trackpad reports many small deltas (0.1 and less) per gesture; sending one
// guest step per event regardless of size made a gentle two-finger swipe
// scroll dozens of lines. The remainder carries over to the next event, and a
// change of direction drops the leftover so the first step the other way is
// not delayed. The 1e-3 epsilon absorbs float rounding, so a run of deltas that
// should total a whole step (three of 1/3, ten of 0.1) is not left a hair short.
// Steps per event are capped at NS_WHEEL_MAX_STEPS_PER_EVENT = 1 (excess
// dropped), so no event scrolls further than the old one-step-per-event code
// did: an accelerated wheel or a trackpad flick reports deltas of 3-10 per
// event, and each step already sends mouse_wheel_lines key pairs (or one
// Page Up/Down). Raising the cap would be a behaviour change, not a fix.
// SDL3's own integer_y accumulator needs 3.2.12, newer than configure's
// `sdl3 >= 3.0` floor, so this is a local accumulator. Credit: carbjo,
// PocketShaver 761d66fcb1 (accumulate fractional wheel deltas); reimplemented
// here (upstream's is Swift, for Mac Catalyst).
enum { NS_WHEEL_MAX_STEPS_PER_EVENT = 1 };
static int ns_wheel_accumulate_steps(double &accum, float delta)
{
	// A NaN or infinite delta would poison the accumulator for the rest of the
	// session (every later sum stays non-finite), so it is ignored.
	if (!std::isfinite(delta))
		return 0;
	if ((accum > 0 && delta < 0) || (accum < 0 && delta > 0))
		accum = 0;
	accum += delta;
	// Saturate before the int conversion: converting a double outside int's
	// range is undefined behaviour, and SDL does not bound event.wheel.y. A
	// capped event drops its excess, remainder included.
	if (accum >= NS_WHEEL_MAX_STEPS_PER_EVENT) { accum = 0; return NS_WHEEL_MAX_STEPS_PER_EVENT; }
	if (accum <= -NS_WHEEL_MAX_STEPS_PER_EVENT) { accum = 0; return -NS_WHEEL_MAX_STEPS_PER_EVENT; }
	const double eps = 1e-3;
	const int steps = (int)(accum + (accum > 0 ? eps : -eps));
	accum -= steps;
	return steps;
}
static double ns_wheel_accum_y = 0;

static void handle_events(void)
{
#if defined(SHEEPSHAVER) && !defined(WIN32)
	if (native_pointer_trace) NsNativePointerTraceDrain();
#endif
	release_locked_out_input();
	handle_quit_dialog_choice();
	SDL_Event events[10];
	const int n_max_events = sizeof(events) / sizeof(events[0]);
	int n_events;

	while ((n_events = SDL_PeepEvents(events, n_max_events, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST)) > 0) {
		for (int i = 0; i < n_events; i++) {
			release_locked_out_input();
			SDL_Event & event = events[i];
			// Defense-in-depth (#3335): drop any physical host input that was
			// already queued before a dynamic input_lockout toggle took effect.
			if (ns_input_lockout_should_drop_event(&event, ns_input_lockout_enabled()))
				continue;
			
			switch (event.type) {

			// Mouse button
			case SDL_EVENT_MOUSE_BUTTON_DOWN:
			case SDL_EVENT_MOUSE_BUTTON_UP: {
				const unsigned button = event.button.button;
				const bool vnc = event.button.which == VNC_SYNTHETIC_INPUT_ID;
				const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
#ifdef SHEEPSHAVER
				// Physical user input invariant (#160 D1 §7): RPC_METHOD_INPUT_*
				// inject directly into HostMouse*/ADBKey* without SDL_PushEvent,
				// and VNC events carry VNC_SYNTHETIC_INPUT_ID. Locked-out events
				// were already dropped above, so non-VNC SDL events here are
				// exclusively real physical user input.
				if (down && !vnc)
					ns_rpc_emit_user_input_observed("mouse");
#endif
				const unsigned guest_button = button == SDL_BUTTON_LEFT ? 0 :
				                              button == SDL_BUTTON_RIGHT ? 1 :
				                              button == SDL_BUTTON_MIDDLE ? 2 : 3;
				const bool dispatched = guest_buttons.update(guest_button, vnc, down);
				host_pointer_trace_button(event.button, guest_button, down, mouse_grabbed, dispatched);
				if (dispatched) {
					// Trace the handoff to ADB/USB. A received RFB event alone
					// does not show that its transition reached the guest.
					#ifdef SHEEPSHAVER
					if (vnc)
						NSATIRepaintLedgerMarkAction(down ? "mouse-down" : "mouse-up", button);
					#endif
					if (vnc && vnc_input_trace)
						fprintf(stderr, "[input] %s mouse %s sdl=%u mac=%u\n",
						        vnc ? "VNC" : "SDL", down ? "down" : "up", button, guest_button);
					(down ? HostMouseDown : HostMouseUp)(guest_button);
				}
				edge_release_lock_acquire();
				if (button < 32) {
					unsigned &buttons = vnc ? edge_release_vnc_buttons : edge_release_buttons;
					if (down)
						buttons |= 1u << button;
					else
						buttons &= ~(1u << button);
				}
				edge_release.set_buttons_down((edge_release_buttons | edge_release_vnc_buttons) != 0);
				edge_release_lock_release();
				break;
			}

			// Mouse moved
			case SDL_EVENT_MOUSE_MOTION: {
				// I1/I2 (2026-07-23): I1 forced VNC-synthetic motion onto the relative-delta
				// path as a workaround for the frozen cursor; I2 found the real cause (the
				// two-bases split -- see adb.cpp) and fixed it at the write level instead,
				// so synthetic motion uses the same mouse_grabbed-gated branch as real host
				// input.
				//
				// 2026-07-26: the conversion below used to sit inside the
				// ungrabbed branch only, so captured motion was fed to the guest
				// in raw WINDOW units while the ungrabbed path used guest pixels.
				// With SDL_WINDOW_HIGH_PIXEL_DENSITY plus a logical-presentation
				// renderer those two spaces differ by the render scale. SDL3
				// converts xrel/yrel as well as x/y (SDL_render.h: "Relative mouse
				// coordinates ... are _also_ converted"), so hoisting the one call
				// above the branch is all that is needed -- and it leaves the
				// ungrabbed path byte-identical.
				//
				// Conversion divides by the render scale, which makes deltas MORE
				// often fractional -- hence the accumulators below are not
				// optional: hoisting without them would deepen the very loss this
				// change exists to fix.
				const float raw_x = event.motion.x;
				const float raw_y = event.motion.y;
				const float raw_xrel = event.motion.xrel;
				const float raw_yrel = event.motion.yrel;
				// #2660: VNC motion is already in staging-surface pixels (the
				// RFB framebuffer is sized from that surface), so only host
				// window motion takes the window -> logical conversion. Before
				// the ATI surface followed the guest, window, logical size and
				// framebuffer were all 800x600 and the conversion happened to be
				// the identity; with a 640x480 surface and a hidden or stale
				// 800x600 window it shrank every VNC point by 0.8.
				const AtiPointerSpace motion_space =
					event.motion.which == VNC_SYNTHETIC_INPUT_ID
						? ATI_POINTER_STAGING_PIXELS : ATI_POINTER_WINDOW_POINTS;
				if (ati_pointer_needs_window_to_render(motion_space))
					SDL_ConvertEventToRenderCoordinates(sdl_renderer, &event);
				if (mouse_grabbed) {
					// Carry the sub-pixel remainder instead of truncating it
					// away per event (HostMouseMoved takes int; xrel is float).
					int dx = motion_accum_x.accumulate(event.motion.xrel);
					int dy = motion_accum_y.accumulate(event.motion.yrel);
					motion_trace_record(event.motion.timestamp,
					                    raw_xrel, raw_yrel,
					                    event.motion.xrel, event.motion.yrel, dx, dy);
					host_pointer_trace_moved(event.motion, raw_x, raw_y, raw_xrel, raw_yrel,
					                         true, dx, dy, dx || dy);
					// Most events now carry pure fraction; delivering (0,0) would
					// only cost a needless ADB interrupt per event.
					if (dx || dy) {
#ifdef SHEEPSHAVER
						if (event.motion.which != VNC_SYNTHETIC_INPUT_ID &&
						    SDL_GetTicksNS() >= s_suppress_motion_observe_until_ns.load(
						        std::memory_order_acquire)) {
							ns_rpc_emit_user_input_observed("mouse");
						}
#endif
						drv->mouse_moved(dx, dy);
					}

					// #430: re-anchor to the guest cursor on every fresh sample --
					// including one that reports it has NOT moved, which is the
					// normal state during the gesture and still proves the feed
					// is alive. The deltas below only interpolate
					// between these samples -- they cannot be the authority,
					// because the ADB Talk clamp drops motion by design and an
					// integrating model races ahead of the visible pointer.
					// Everything that touches the tracker happens under the
					// lock; everything that can BLOCK happens after it. The
					// values needed for the log line and the warp are copied
					// out first, because request_edge_release_on_main_thread()
					// can wait on the main thread and must never be called
					// while holding a lock the main thread may want (#577).
					int gx = 0, gy = 0;
					uint32 seq = 0;
					static uint32 last_seq = 0;
					const bool have_guest = ADBGetGuestCursor(&gx, &gy, &seq);

					bool broke = false;
					int broke_x = 0, broke_y = 0;
					unsigned broke_edge = 0;
					int source = -1;

					edge_release_lock_acquire();
					if (have_guest && seq != last_seq) {
						last_seq = seq;
						edge_release.sync_position(gx, gy, SDL_GetTicks());
					}
					source = edge_release.position_is_from_guest() ? 1 : 0;

					// The same delta the guest just got, fed to the edge
					// gesture. Deliberately AFTER delivery -- the motion that
					// breaks through the edge is still real motion, and the
					// guest keeps it; only the capture ends.
					//
					// edge_release_pending suppresses a SECOND queued release
					// while the first is still in flight: mouse_grabbed only
					// flips on the main thread, so a stalled main thread would
					// otherwise let continued pushing queue another, and the
					// second warp teleports the host pointer back to the guest
					// edge after the user has moved on.
					if ((dx || dy) && !edge_release_pending &&
					    edge_release.motion(dx, dy, SDL_GetTicks())) {
						broke = true;
						broke_edge = edge_release.broke_edge();
						broke_x = edge_release.x();
						broke_y = edge_release.y();
						edge_release_pending = true;
					}
					edge_release_lock_release();

					// Report every change of position source. Silent fallback
					// to integration is this feature's known regression shape
					// (twice), and it is undetectable by hand until the gesture
					// already feels wrong.
					static int reported_source = -1;
					if (source != reported_source) {
						reported_source = source;
						fprintf(stderr, "[input] edge release: position source=%s%s\n",
						        source ? "guest-cursor" : "integrated",
						        source ? "" : " (no guest cursor feed -- the gesture "
						                      "will drift ahead of the visible pointer "
						                      "on fast motion)");
					}

					if (broke) {
						static const char *edge_name[] = { "left", "right", "top", "bottom" };
						fprintf(stderr, "[input] edge release: pushed through the %s edge "
						        "at guest (%d,%d)\n",
						        edge_name[broke_edge == kEdgeLeft ? 0 :
						                  broke_edge == kEdgeRight ? 1 :
						                  broke_edge == kEdgeTop ? 2 : 3],
						        broke_x, broke_y);
						request_edge_release_on_main_thread(broke_x, broke_y, broke_edge);
					}
				} else {
#ifdef VIDEO_CHROMAKEY
					if (display_type == DISPLAY_CHROMAKEY) {
						int xl, yl;
						ADBGetPosition(xl, yl);
						uint8 *p = (uint8 *)host_surface->pixels;
						const int OFS = 2;
						if (xl >= OFS) p += (xl - OFS) * SDL_GetPixelFormatDetails(host_surface->format)->bytes_per_pixel;
						if (yl >= OFS) p += (yl - OFS) * host_surface->pitch;
						set_mouse_ignore(sdl_window, *(uint32 *)p == VIDEO_CHROMAKEY);
					}
#endif
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
					if (s_seamless_enabled && sdl_window &&
					    !s_seamless_in_fullscreen.load(std::memory_order_acquire) &&
					    event.motion.which != VNC_SYNTHETIC_INPUT_ID) {
						seamless_schedule_mouse_ignore_poll_on_main();
					}
#endif
					/* SDL has converted window coordinates to the renderer, but
					 * native ATI can scale an 800x600 guest PixMap into the legacy
					 * 640x480 surface. Convert that absolute host point back to guest
					 * space; relative/captured input must remain unscaled. */
					int target_x = (int)event.motion.x;
					int target_y = (int)event.motion.y;
					SDLVideoConvertHostPointToGuest(&target_x, &target_y);
#ifdef SHEEPSHAVER
					if (event.motion.which != VNC_SYNTHETIC_INPUT_ID) {
						static bool have_last_phys = false;
						static int last_phys_x = 0;
						static int last_phys_y = 0;
						if (s_reset_last_phys_motion.exchange(false, std::memory_order_acq_rel))
							have_last_phys = false;
						const bool motion_suppressed =
							SDL_GetTicksNS() < s_suppress_motion_observe_until_ns.load(
								std::memory_order_acquire);
						// Ignore 0px synthetic/cursor-warp jitter where both relative
						// delta and guest pixel coordinate are unchanged.
						const bool meaningful_motion =
							(fabsf(raw_xrel) >= 1.0f || fabsf(raw_yrel) >= 1.0f) ||
							(have_last_phys &&
							 (target_x != last_phys_x || target_y != last_phys_y) &&
							 (raw_xrel != 0.0f || raw_yrel != 0.0f));
						last_phys_x = target_x;
						last_phys_y = target_y;
						have_last_phys = true;
						if (!motion_suppressed && meaningful_motion)
							ns_rpc_emit_user_input_observed("mouse");
					}
#endif
					host_pointer_trace_moved(event.motion, raw_x, raw_y, raw_xrel, raw_yrel,
					                         false, target_x, target_y, true);
#if defined(SHEEPSHAVER) && !defined(WIN32)
					if (native_pointer_trace && event.motion.which != VNC_SYNTHETIC_INPUT_ID) {
						uint64_t sequence = native_pointer_sequence.load(std::memory_order_relaxed);
						while (sequence != UINT64_MAX && !native_pointer_sequence.compare_exchange_weak(
							sequence, sequence + 1, std::memory_order_relaxed)) { }
						if (sequence == UINT64_MAX) sequence = 0;
						const NsNativePointerToken token = { sequence, event.motion.timestamp,
							event.motion.windowID, event.motion.which, sequence != 0 };
						NsNativePointerScope scope(token);
						drv->mouse_moved(target_x, target_y);
					} else
#endif
						drv->mouse_moved(target_x, target_y);
					SDLVideoRecordAbsoluteMotionTrace(target_x, target_y);
				}
				break;
			}

			case SDL_EVENT_MOUSE_WHEEL: {
#ifdef SHEEPSHAVER
				if (event.wheel.which != VNC_SYNTHETIC_INPUT_ID &&
				    ((std::isfinite(event.wheel.y) && event.wheel.y != 0.0f) ||
				     (std::isfinite(event.wheel.x) && event.wheel.x != 0.0f))) {
					ns_rpc_emit_user_input_observed("mouse");
				}
#endif
				// Positive y scrolls up, matching the old `y < 0` == down test.
				const int steps = ns_wheel_accumulate_steps(ns_wheel_accum_y, event.wheel.y);
				for (int i = 0; i < (steps < 0 ? -steps : steps); ++i)
					deliver_mouse_wheel(steps < 0);
				break;
			}

			// Keyboard
			case SDL_EVENT_KEY_DOWN: {
#ifdef SHEEPSHAVER
				if (event.key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID)
					ns_rpc_emit_user_input_observed("keyboard");
#endif
                if (event.key.repeat) {
                    break;
                }
				int code = CODE_INVALID;
				if (use_keycodes && event2keycode(event.key, true) != CODE_HOTKEY)
					code = keycode_table[event.key.scancode & 0xff];
				if (code == CODE_INVALID)
					code = event2keycode(event.key, true);
				const bool vnc = event.key.which == (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID;
				if (code >= 0)
					code = modify_opt_cmd(code);
				const bool delivered = !emul_suspended && code >= 0 && code != 0x39 &&
				                       guest_keys.update(code, vnc, true);
				if (code >= 0 && code < 128) {
					if (!emul_suspended && (delivered || code == 0x39)) {
						#ifdef SHEEPSHAVER
						if (event.key.which == (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID)
							NSATIRepaintLedgerMarkAction("key-down", (uint32)code);
						#endif
						if (vnc_input_trace && event.key.which == (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID)
							fprintf(stderr, "[input] VNC key down sdl=0x%x mac=0x%02x mods=0x%x\n",
							        (unsigned)event.key.key, code, (unsigned)event.key.mod);
						if (host_input_trace && event.key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID)
							fprintf(stderr, "[input] SDL key down sdl=0x%x mac=0x%02x mods=0x%x\n",
							        (unsigned)event.key.key, code, (unsigned)event.key.mod);
						if (code == 0x39)
							(SDL_GetModState() & SDL_KMOD_CAPS ? ADBKeyDown : ADBKeyUp)(code);
						else if (delivered)
							ADBKeyDown(code);
						if (delivered)
							sync_hotkey_modifiers();
						
					} else if (emul_suspended) {
						if (code == 0x31)
							drv->resume();	// Space wakes us up
					}
				}
				break;
			}
			case SDL_EVENT_KEY_UP: {
				int code = CODE_INVALID;
				if (use_keycodes && event2keycode(event.key, false) != CODE_HOTKEY)
					code = keycode_table[event.key.scancode & 0xff];
				if (code == CODE_INVALID)
					code = event2keycode(event.key, false);
				if (code >= 0)
					code = modify_opt_cmd(code);
				const bool vnc = event.key.which == (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID;
				const bool delivered = code >= 0 && code != 0x39 && guest_keys.update(code, vnc, false);
				if (delivered) {
					#ifdef SHEEPSHAVER
					if (event.key.which == (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID)
						NSATIRepaintLedgerMarkAction("key-up", (uint32)code);
					#endif
					if (vnc_input_trace && event.key.which == (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID)
						fprintf(stderr, "[input] VNC key up sdl=0x%x mac=0x%02x mods=0x%x\n",
						        (unsigned)event.key.key, code, (unsigned)event.key.mod);
					if (host_input_trace && event.key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID)
						fprintf(stderr, "[input] SDL key up sdl=0x%x mac=0x%02x mods=0x%x\n",
						        (unsigned)event.key.key, code, (unsigned)event.key.mod);
					ADBKeyUp(code);
					sync_hotkey_modifiers();
				}
				break;
			}
			
			case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
				suppress_programmatic_resize_echoes();
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
				s_seamless_in_fullscreen.store(true, std::memory_order_release);
#endif
#ifdef SHEEPSHAVER
				ns_guest_settings_set_live_flag(NS_GS_FLAG_FULLSCREEN, 1);
#endif
				break;

			case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
				suppress_programmatic_resize_echoes();
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
				s_seamless_in_fullscreen.store(false, std::memory_order_release);
#endif
#ifdef SHEEPSHAVER
				ns_guest_settings_set_live_flag(NS_GS_FLAG_FULLSCREEN, 0);
#endif
				break;

			case SDL_EVENT_WINDOW_EXPOSED:
				// Hidden parts exposed, force complete refresh of window
				force_complete_window_refresh();
				break;
					
			case SDL_EVENT_WINDOW_RESTORED:
				// Force a complete window refresh when activating, to avoid redraw artifacts otherwise.
				force_complete_window_refresh();
				break;

			case SDL_EVENT_WINDOW_RESIZED:
			case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
				// Reapply the logical presentation so SDL's event-coordinate
				// converter adopts the new output transform immediately. Without
				// this, a resized window can render at its new size while mouse
				// coordinates remain pinned to the startup scale.
				if (sdl_renderer && guest_surface &&
				    apply_logical_presentation(guest_surface->w, guest_surface->h) &&
				    motion_trace_on) {
					int output_width = 0, output_height = 0;
					SDL_FRect logical_rect = {0, 0, 0, 0};
					SDL_GetRenderOutputSize(sdl_renderer, &output_width, &output_height);
					SDL_GetRenderLogicalPresentationRect(sdl_renderer, &logical_rect);
					fprintf(stderr,
					        "[MOTION] resize event=%s host=(%d,%d) output=(%d,%d) "
					        "logical=(%.1f,%.1f %.1fx%.1f)\n",
					        event.type == SDL_EVENT_WINDOW_RESIZED ? "window" : "pixels",
					        event.window.data1, event.window.data2,
					        output_width, output_height,
					        logical_rect.x, logical_rect.y,
					        logical_rect.w, logical_rect.h);
				}
				// Dirty the complete guest surface so a resize cannot leave stale
				// edges when the guest framebuffer itself is idle.
				force_complete_window_refresh();
#ifdef SHEEPSHAVER
				// #632: remember the size; publish it once the drag settles.
				// Only the window-geometry event is used -- the pixel-size
				// event fires again for the same drag on HiDPI displays and
				// reports backing-store pixels, not the guest geometry we want.
				if (event.type == SDL_EVENT_WINDOW_RESIZED) {
					// First few only -- a live drag emits dozens per second.
					static int resize_logged = 0;
					if (resize_logged < 3) {
						resize_logged++;
						fprintf(stderr, "[RESIZE] sdl event WINDOW_RESIZED %dx%d "
						        "(display_type=%d enabled=%d)\n",
						        (int)event.window.data1, (int)event.window.data2,
						        display_type, dynamic_resize_enabled() ? 1 : 0);
						fflush(stderr);
					}
					note_window_resize(event.window.data1, event.window.data2, event.window.timestamp);
				}
#endif
				break;

			// Window "close" widget clicked. A bare ADB power-key press is faithful
			// to real hardware (it raises the guest's own Shut Down/Restart/Cancel
			// dialog) but gives the user no way out if the guest is unresponsive --
			// exactly what a hung/black-screened guest looks like from outside.
			// Ask first, with an explicit way to actually terminate.
			case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
				if (sdl_window && event.window.windowID != SDL_GetWindowID(sdl_window))
					break;
#ifdef SHEEPSHAVER
				if (console_managed() && ns_rpc_emit_close_requested())
					break;
#endif
				request_quit_dialog_on_main();
				break;
			}

			case SDL_EVENT_QUIT: {
				if (SDL_GetModState() & (SDL_KMOD_LALT | SDL_KMOD_RALT)) break;
#ifdef SHEEPSHAVER
				if (console_managed() && ns_rpc_emit_close_requested())
					break;
#endif
				request_quit_dialog_on_main();
				break;
			}

			case SDL_EVENT_GAMEPAD_ADDED:
				open_sdl_gamepad(event.gdevice.which);
				break;

			case SDL_EVENT_GAMEPAD_REMOVED:
				if (s_active_gamepad != nullptr &&
				    event.gdevice.which == s_active_gamepad_id)
					close_active_gamepad(true);
				break;

			case SDL_EVENT_GAMEPAD_AXIS_MOTION:
				if (!emul_suspended && s_active_gamepad != nullptr &&
				    event.gaxis.which == s_active_gamepad_id) {
					switch (event.gaxis.axis) {
					case SDL_GAMEPAD_AXIS_LEFTX:
						s_gamepad_axes[0] = normalize_gamepad_axis(event.gaxis.value);
						break;
					case SDL_GAMEPAD_AXIS_LEFTY:
						s_gamepad_axes[1] = normalize_gamepad_axis(event.gaxis.value);
						break;
					case SDL_GAMEPAD_AXIS_RIGHTX:
						s_gamepad_axes[2] = normalize_gamepad_axis(event.gaxis.value);
						break;
					case SDL_GAMEPAD_AXIS_RIGHTY:
						s_gamepad_axes[3] = normalize_gamepad_axis(event.gaxis.value);
						break;
					case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
						s_gamepad_triggers[0] = normalize_gamepad_trigger(event.gaxis.value);
						break;
					case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
						s_gamepad_triggers[1] = normalize_gamepad_trigger(event.gaxis.value);
						break;
					default:
						break;
					}
					push_gamepad_state();
				}
				break;

			case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
			case SDL_EVENT_GAMEPAD_BUTTON_UP: {
				const bool down = (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
				if ((!emul_suspended || !down) && s_active_gamepad != nullptr &&
				    event.gbutton.which == s_active_gamepad_id) {
					apply_gamepad_button_state(event.gbutton.button, down);
					push_gamepad_state();
				}
				break;
			}
			}
		}
	}
}


/*
 *  Window display update
 */

// Static display update (fixed frame rate, but incremental)
static void update_display_static(driver_base *drv)
{
	// Incremental update code
	int wide = 0, high = 0;
	uint32 x1, x2, y1, y2;
	const VIDEO_MODE &mode = drv->mode;
	int bytes_per_row = VIDEO_MODE_ROW_BYTES;
	uint8 *p, *p2;
	uint32 x2_clipped, wide_clipped;

	// Check for first line from top and first line from bottom that have changed
	y1 = 0;
	for (uint32 j = 0; j < VIDEO_MODE_Y; j++) {
		if (memcmp(&the_buffer[j * bytes_per_row], &the_buffer_copy[j * bytes_per_row], bytes_per_row)) {
			y1 = j;
			break;
		}
	}
	y2 = y1 - 1;
	for (uint32 j = VIDEO_MODE_Y; j-- > y1; ) {
		if (memcmp(&the_buffer[j * bytes_per_row], &the_buffer_copy[j * bytes_per_row], bytes_per_row)) {
			y2 = j;
			break;
		}
	}
	high = y2 - y1 + 1;

	// Check for first column from left and first column from right that have changed
	if (high) {
		if ((int)VIDEO_MODE_DEPTH < (int)VIDEO_DEPTH_8BIT) {
			const int src_bytes_per_row = bytes_per_row;
			const int dst_bytes_per_row = drv->s->pitch;
			const int pixels_per_byte = 8/mac_depth_of_video_depth(VIDEO_MODE_DEPTH);

			const uint32 line_len = TrivialBytesPerRow(VIDEO_MODE_X, VIDEO_MODE_DEPTH);
			
			x1 = line_len;
			for (uint32 j = y1; j <= y2; j++) {
				p = &the_buffer[j * bytes_per_row];
				p2 = &the_buffer_copy[j * bytes_per_row];
				for (uint32 i = 0; i < x1; i++) {
					if (*p != *p2) {
						x1 = i;
						break;
					}
					p++; p2++;
				}
			}
			x2 = x1;
			for (uint32 j = y1; j <= y2; j++) {
				p = &the_buffer[j * bytes_per_row];
				p2 = &the_buffer_copy[j * bytes_per_row];
				p += bytes_per_row;
				p2 += bytes_per_row;
				for (uint32 i = line_len; i > x2; i--) {
					p--; p2--;
					if (*p != *p2) {
						x2 = i;
						break;
					}
				}
			}

			x1 *= pixels_per_byte;
			x2 *= pixels_per_byte;
			wide = x2 - x1;
			x2_clipped = x2 > VIDEO_MODE_X? VIDEO_MODE_X : x2;
			wide_clipped = x2_clipped - x1;

			// Update copy of the_buffer
			if (high && wide) {

				// Lock surface, if required
				if (SDL_MUSTLOCK(drv->s))
					SDL_LockSurface(drv->s);

				// Blit to screen surface
				int si = y1 * src_bytes_per_row + (x1 / pixels_per_byte);
				int di = y1 * dst_bytes_per_row + x1;
				for (uint32 j = y1; j <= y2; j++) {
					memcpy(the_buffer_copy + si, the_buffer + si, wide / pixels_per_byte);
					Screen_blit((uint8 *)drv->s->pixels + di, the_buffer + si, wide / pixels_per_byte);
					si += src_bytes_per_row;
					di += dst_bytes_per_row;
				}

				// Unlock surface, if required
				if (SDL_MUSTLOCK(drv->s))
					SDL_UnlockSurface(drv->s);

				// Refresh display
				update_sdl_video(drv->s, x1, y1, wide_clipped, high);
			}

		} else {
			const int bytes_per_pixel = VIDEO_MODE_ROW_BYTES / VIDEO_MODE_X;
			const int dst_bytes_per_row = drv->s->pitch;

			x1 = VIDEO_MODE_X;
			for (uint32 j = y1; j <= y2; j++) {
				p = &the_buffer[j * bytes_per_row];
				p2 = &the_buffer_copy[j * bytes_per_row];
				for (uint32 i = 0; i < x1 * bytes_per_pixel; i++) {
					if (*p != *p2) {
						x1 = i / bytes_per_pixel;
						break;
					}
					p++; p2++;
				}
			}
			x2 = x1;
			for (uint32 j = y1; j <= y2; j++) {
				p = &the_buffer[j * bytes_per_row];
				p2 = &the_buffer_copy[j * bytes_per_row];
				p += bytes_per_row;
				p2 += bytes_per_row;
				for (uint32 i = VIDEO_MODE_X * bytes_per_pixel; i > x2 * bytes_per_pixel; i--) {
					p--;
					p2--;
					if (*p != *p2) {
						x2 = i / bytes_per_pixel;
						break;
					}
				}
			}
			wide = x2 - x1;

			// Update copy of the_buffer
			if (high && wide) {

				// Lock surface, if required
				if (SDL_MUSTLOCK(drv->s))
					SDL_LockSurface(drv->s);

				// Blit to screen surface
				for (uint32 j = y1; j <= y2; j++) {
					uint32 i = j * bytes_per_row + x1 * bytes_per_pixel;
					int dst_i = j * dst_bytes_per_row + x1 * bytes_per_pixel;
					memcpy(the_buffer_copy + i, the_buffer + i, bytes_per_pixel * wide);
					Screen_blit((uint8 *)drv->s->pixels + dst_i, the_buffer + i, bytes_per_pixel * wide);
				}

				// Unlock surface, if required
				if (SDL_MUSTLOCK(drv->s))
					SDL_UnlockSurface(drv->s);

				// Refresh display
				update_sdl_video(drv->s, x1, y1, wide, high);
			}
		}
	}
}

// Static display update (fixed frame rate, bounding boxes based)
// XXX use NQD bounding boxes to help detect dirty areas?
static void update_display_static_bbox(driver_base *drv)
{
	const VIDEO_MODE &mode = drv->mode;
	bool blit = (int)VIDEO_MODE_DEPTH == VIDEO_DEPTH_16BIT;
	const bool stage_bar0 = s_native_bar0_staging;

	// Allocate bounding boxes for SDL_UpdateRects()
	const uint32 N_PIXELS = 64;
	const uint32 n_x_boxes = (VIDEO_MODE_X + N_PIXELS - 1) / N_PIXELS;
	const uint32 n_y_boxes = (VIDEO_MODE_Y + N_PIXELS - 1) / N_PIXELS;
	SDL_Rect *boxes = (SDL_Rect *)alloca(sizeof(SDL_Rect) * n_x_boxes * n_y_boxes);
	uint32 nr_boxes = 0;
	static uint32 ati_scanout_snapshots = 0;
	static uint32 ati_scanout_last_first = 0;
	static uint64 ati_scanout_last_nonzero = 0;

	/*
	 * Native BAR0 is written by the guest CPU while SDL presents on its main
	 * thread. Keep the dirty scan, staging copy, and dirty-rect publication
	 * under the same mutex that present_sdl_video() holds while reading the
	 * owned surface. Guest writes remain ordinary VRAM writes; only the host
	 * presentation snapshot is serialized.
	 */
	if (stage_bar0)
		SDL_LockMutex(sdl_update_video_mutex);

	// Lock surface, if required
	if (SDL_MUSTLOCK(drv->s))
		SDL_LockSurface(drv->s);

	// Update the surface from Mac screen
	const uint32 bytes_per_row = VIDEO_MODE_ROW_BYTES;
	const uint32 bytes_per_pixel = bytes_per_row / VIDEO_MODE_X;
	const uint32 dst_bytes_per_row = drv->s->pitch;
	for (uint32 y = 0; y < VIDEO_MODE_Y; y += N_PIXELS) {
		uint32 h = N_PIXELS;
		if (h > VIDEO_MODE_Y - y)
			h = VIDEO_MODE_Y - y;
		for (uint32 x = 0; x < VIDEO_MODE_X; x += N_PIXELS) {
			uint32 w = N_PIXELS;
			if (w > VIDEO_MODE_X - x)
				w = VIDEO_MODE_X - x;
			const int xs = w * bytes_per_pixel;
			const int xb = x * bytes_per_pixel;
			bool dirty = false;
			for (uint32 j = y; j < (y + h); j++) {
				const uint32 yb = j * bytes_per_row;
				const uint32 dst_yb = j * dst_bytes_per_row;
				if (memcmp(&the_buffer[yb + xb], &the_buffer_copy[yb + xb], xs) != 0) {
					memcpy(&the_buffer_copy[yb + xb], &the_buffer[yb + xb], xs);
					if (blit)
						Screen_blit((uint8 *)drv->s->pixels + dst_yb + xb,
						            the_buffer + yb + xb, xs);
					else if (stage_bar0)
						memcpy((uint8 *)drv->s->pixels + dst_yb + xb,
						       the_buffer + yb + xb, xs);
					dirty = true;
				}
			}
			if (dirty) {
				boxes[nr_boxes].x = x;
				boxes[nr_boxes].y = y;
				boxes[nr_boxes].w = w;
				boxes[nr_boxes].h = h;
				nr_boxes++;
			}
		}
	}

	// Unlock surface, if required
	if (SDL_MUSTLOCK(drv->s))
		SDL_UnlockSurface(drv->s);

	// Publish dirty rectangles. The staging path already owns the mutex so the
	// main-thread presenter cannot observe pixels without their matching rect.
	if (nr_boxes) {
		/*
		 * Timeout-driven boot probes cannot safely scan VRAM from an atexit
		 * handler: SIGTERM begins while the guest CPU may still be writing it.
		 * This is the renderer's normal, already-synchronized read path, so a
		 * a bounded nonzero census here proves that host presentation observed
		 * guest-authored ATI scanout bytes. It supplies evidence only; it does
		 * not mark pixels dirty or alter the surface.
		 */
		if (stage_bar0 && MachineAtiAperturesEnabled() &&
		    ati_scanout_snapshots < 8) {
			const size_t visible_bytes =
			    (size_t)bytes_per_row * VIDEO_MODE_Y;
			uint64 nonzero_words = 0;
			uint32 first_nonzero = 0;
			for (size_t i = 0; i + sizeof(uint32) <= visible_bytes;
			     i += sizeof(uint32)) {
				uint32 word;
				memcpy(&word, the_buffer + i, sizeof(word));
				if (word != 0) {
					if (nonzero_words == 0)
						first_nonzero = word;
					nonzero_words++;
				}
			}
			/* A bounded sequence, rather than only the first dirty frame, lets
			 * a probe correlate a later driver fill with the renderer even when
			 * firmware drew an earlier boot background. Suppress identical
			 * snapshots and cap at eight so this cannot become frame logging. */
			if (nonzero_words != 0 &&
			    (ati_scanout_snapshots == 0 ||
			     first_nonzero != ati_scanout_last_first ||
			     nonzero_words != ati_scanout_last_nonzero)) {
				ati_scanout_snapshots++;
				ati_scanout_last_first = first_nonzero;
				ati_scanout_last_nonzero = nonzero_words;
				fprintf(stderr,
				        "[ATI-SCANOUT] renderer snapshot=%u: "
				        "base=0x%08x bytes=0x%zx nonzero_words=%llu "
				        "first=0x%08x dirty_boxes=%u\n",
				        ati_scanout_snapshots, fb_scanout_base, visible_bytes,
				        (unsigned long long)nonzero_words,
				        first_nonzero, nr_boxes);
			}
		}
		if (stage_bar0) {
			for (uint32 i = 0; i < nr_boxes; ++i)
				SDL_GetRectUnion(&sdl_update_video_rect, &boxes[i],
				                 &sdl_update_video_rect);
		} else {
			update_sdl_video(drv->s, nr_boxes, boxes);
		}
	}
	if (stage_bar0)
		SDL_UnlockMutex(sdl_update_video_mutex);
}


// We suggest the compiler to inline the next two functions so that it
// may specialise the code according to the current screen depth and
// display type. A clever compiler would do that job by itself though...

// NOTE: update_display_vosf is inlined too

static inline void possibly_quit_dga_mode()
{
	// Quit DGA mode if requested (something terrible has happened and we
	// want to give control back to the user)
	if (quit_full_screen) {
		quit_full_screen = false;
		delete drv;
		drv = NULL;
	}
}

static inline void possibly_ungrab_mouse()
{
	// Ungrab mouse if requested (something terrible has happened and we
	// want to give control back to the user)
	if (quit_full_screen) {
		quit_full_screen = false;
		if (drv)
			drv->ungrab_mouse();
	}
}

static inline void handle_palette_changes(void)
{
	LOCK_PALETTE;

	if (sdl_palette_changed) {
		sdl_palette_changed = false;
		drv->update_palette();
	}

	UNLOCK_PALETTE;
}

static void video_refresh_window_static(void);

#ifdef SHEEPSHAVER
// ---------------------------------------------------------------------------
// #328 Stage-B display bridge (NS_M18_DISPLAY_BRIDGE, default-OFF).
// See docs/archive/2026-07/planning/newsheep/2026-07-23-328-display-output-plan.md, Stage B.
//
// WHY: on the HEAVY/NewWorld path the guest's COFB display driver falls back
// to a HEAP framebuffer (measured ScrnBase=0x108324d0, 640x480/8bpp) instead
// of the emulator's host-watched aperture (screen_base=0x50590000), because
// NS_M18_OFCI_DISPLAY (the faithful attach, Stage C / lever b in the plan
// doc) does not publish a `/display` AAPL,address in every configuration.
// The Finder DOES draw a fully legible desktop -- just into memory nothing
// here ever looks at (render-proof PNGs banked under
// /Users/Shared/macemu/newsheep-first-finder-20260723/). This bridge is the
// HOST reading that heap buffer and blitting it into `the_buffer` -- the
// same buffer update_display_static_bbox() below diffs against
// `the_buffer_copy` every refresh, which is what actually drives
// present_sdl_video(). That makes the desktop visible with
// ZERO guest-side change, at the cost of being a host-side peek at guest
// memory instead of the guest painting the real aperture.
//
// RETIRE-PLAN (Stage C): once NS_M18_OFCI_DISPLAY lands faithfully (the
// guest driver adopts screen_base directly -- ScrnBase == screen_base at
// READY), this whole block is dead weight and should be deleted. Per the
// plan doc's Stage-B faithfulness rating (P) / poke-ledger discipline: this
// is a DIAGNOSTIC/INTERIM lever, never the fix.
//
// Gate-off: not called from anywhere unless NS_M18_DISPLAY_BRIDGE is set in
// the environment; zero cost, byte-identical default boot.
// ---------------------------------------------------------------------------

// Validate the complete object, not just its first byte. Use wide arithmetic
// before adding field offsets so a corrupt guest pointer cannot wrap into RAM.
// This is a bounds check, not a mapping-lifetime or coherence guarantee.
static inline bool ns_bridge_span_ok(uint64_t a, uint64_t len) {
	const uint64_t end = (uint64_t)RAMBase + (uint64_t)RAMSize;
	return !(a & 1) && a >= 0x100 && a >= (uint64_t)RAMBase &&
	       a < 0x100000000ULL && end <= 0x100000000ULL &&
	       a <= end && len <= end - a;
}

// The classic Mac OS 8-bit indexed CLUT, reconstructed in code (documented
// STANDARD-PALETTE APPROXIMATION -- TODO for a later pass: read the guest's
// LIVE CLUT from gdPMap's pmTable (PixMap+0x2A) instead). Layout: a 6x6x6
// color cube at indices 0-214 (index 0 = FF,FF,FF = white; the cube's 216th
// combination -- 00,00,00 -- is skipped here, since it lives at index 255
// instead), then four 10-step ramps (red/green/blue/gray) at indices
// 215-254, then pure black at 255.
//
// Packing (round-3 FIX, verified against SDL3's actual header, not assumed):
// this file creates guest_surface/host_surface with
// SDL_GetPixelFormatForMasks(32, Rmask, Gmask, Bmask, Amask) = (32,
// 0xff000000, 0x00ff0000, 0x0000ff00, 0x000000ff) -- SDL_pixels.h's own
// signature is (bpp, Rmask, Gmask, Bmask, Amask), so R lives in the TOP byte
// here, not the bottom. An earlier version of this table packed R into bits
// 23-16 (by analogy with present_sdl_video()'s bswap32 stage, which turned
// out to be irrelevant -- see ns_display_bridge_tick()'s "round-3 fix"
// comment: present_sdl_video() never runs on this path at all, so its
// byte-order handling was never the right reference). That produced an
// all-R-zero, cyan-tinted frame in the first live VNC capture (0,238,238)
// instead of gray (238,238,238) -- proof the top byte was landing in the
// wrong channel. Fixed to (R<<24)|(G<<16)|(B<<8)|A, alpha=0xFF (opaque).
static uint32_t s_ns_bridge_clut[256];
static bool s_ns_bridge_clut_built = false;

static void ns_bridge_build_clut(void)
{
	if (s_ns_bridge_clut_built) return;
	static const uint8_t cube[6]  = {0xFF,0xCC,0x99,0x66,0x33,0x00};
	static const uint8_t ramp[10] = {0xEE,0xDD,0xBB,0xAA,0x88,0x77,0x55,0x44,0x22,0x11};
	const uint32_t A = 0xFFu;   // opaque
	int idx = 0;
	for (int r = 0; r < 6 && idx < 215; r++)
		for (int g = 0; g < 6 && idx < 215; g++)
			for (int b = 0; b < 6 && idx < 215; b++)
				s_ns_bridge_clut[idx++] = ((uint32_t)cube[r] << 24) | ((uint32_t)cube[g] << 16) | ((uint32_t)cube[b] << 8) | A;
	for (int i = 0; i < 10; i++) s_ns_bridge_clut[215 + i] = ((uint32_t)ramp[i] << 24) | A;                                                            // red ramp
	for (int i = 0; i < 10; i++) s_ns_bridge_clut[225 + i] = ((uint32_t)ramp[i] << 16) | A;                                                            // green ramp
	for (int i = 0; i < 10; i++) s_ns_bridge_clut[235 + i] = ((uint32_t)ramp[i] << 8)  | A;                                                            // blue ramp
	for (int i = 0; i < 10; i++) s_ns_bridge_clut[245 + i] = ((uint32_t)ramp[i] << 24) | ((uint32_t)ramp[i] << 16) | ((uint32_t)ramp[i] << 8) | A;     // gray ramp
	s_ns_bridge_clut[255] = 0x000000FFu;   // black, opaque
	s_ns_bridge_clut_built = true;
}

// #336: read the guest's LIVE CLUT instead of the synthetic approximation above.
//
// WHY: the synthetic table is a *canonical* Mac palette, not *this guest's* palette, so every
// 8-bit index is looked up in the wrong table -- correct indices, wrong colours. Symptom on the
// 9.2.1 Finder: blue folders render salmon and the desktop pattern fringes. Measured 2026-07-24
// (PR #335 findings doc "3k"); this is the fix that comment's own TODO asked for.
//
// LAYOUT (Inside Macintosh: Imaging With QuickDraw, PixMap + ColorTable):
//   PixMap+0x2A  pmTable    CTabHandle
//   ColorTable+0x00 ctSeed  (long)   -- changes when the guest re-writes the table
//   ColorTable+0x06 ctSize  (word)   -- entry count MINUS 1
//   ColorTable+0x08 ctTable          -- ColorSpec[], 8 bytes each:
//                                       +0 value (word, the index), +2 red, +4 green, +6 blue
//                                       (RGBColor components are 16-bit; the high byte is the 8-bit
//                                        value we want)
//
// Packing matches the synthetic table and the surface masks (R in the TOP byte) --
// SDL_GetPixelFormatForMasks(32, 0xff000000, 0x00ff0000, 0x0000ff00, 0x000000ff).
//
// Re-reads only when ctSeed changes, so the steady-state cost is one ReadMacInt32 per tick.
// Every failure path falls back to the synthetic table rather than rendering garbage; the
// [BRIDGE-CLUT] marker is positive-presence so a log proves which table is live (never infer
// from absence -- PR #335 section 3e).
static uint32 s_ns_bridge_clut_seed  = 0;
static bool   s_ns_bridge_clut_guest = false;

static void ns_bridge_refresh_clut(uint32 pm)
{
	ns_bridge_build_clut();                       // synthetic first: defines every index, and is
	                                              // the fallback if anything below is unusable

	const char *why = NULL;
	uint32 ctH = 0, ct = 0, seed = 0;
	int n = 0;

	do {
		if (!ns_bridge_span_ok((uint64_t)pm + 0x2A, 4))                      { why = "pm+0x2A"; break; }
		ctH = ReadMacInt32(pm + 0x2A);                         // pmTable (CTabHandle)
		if (!ctH || !ns_bridge_span_ok(ctH, 4))                    { why = "ctH";     break; }
		ct = ReadMacInt32(ctH);                                // -> ColorTable
		if (!ct || !ns_bridge_span_ok(ct, 8)) { why = "ct"; break; }

		seed = ReadMacInt32(ct + 0x00);
		int ctSize = (int16)ReadMacInt16(ct + 0x06);           // entries - 1
		if (ctSize < 0 || ctSize > 255)                        { why = "ctSize";  break; }
		n = ctSize + 1;

		// MID-UPDATE GUARD (measured, not theoretical). A live capture caught the table being
		// re-allocated underneath us -- the handle moved (ct 0x107c26a0 -> 0x108c7f20) and the
		// sample in between read `entries=1 seed=0x00000000`, a half-initialised table. Without
		// this guard that gets accepted and clobbers index 0 from garbage; the next tick happens
		// to correct it here, but a table that did not immediately re-settle would leave a wrong
		// colour latched. We only ever reach this code with pixelSize==8 (the caller bails
		// otherwise), and an 8bpp screen device's table is 256 entries -- so anything else, or a
		// zero seed, is a torn read and must be skipped rather than trusted.
		if (seed == 0)                                         { why = "seed=0 (torn read)"; break; }
		if (n != 256)                                          { why = "entries!=256 (torn read)"; break; }
		if (!ns_bridge_span_ok(ct, 8u + (uint64_t)n * 8u))   { why = "extent";  break; }

		if (s_ns_bridge_clut_guest && seed == s_ns_bridge_clut_seed)
			return;                                            // unchanged -- keep the built table

		for (int i = 0; i < n; i++) {
			const uint32 e = ct + 8 + (uint32)i * 8;
			const uint16 v = ReadMacInt16(e + 0);              // ColorSpec.value == the index
			const uint16 r = ReadMacInt16(e + 2);
			const uint16 g = ReadMacInt16(e + 4);
			const uint16 b = ReadMacInt16(e + 6);
			const uint32 idx = (v <= 255) ? (uint32)v : (uint32)i;   // trust value when sane
			s_ns_bridge_clut[idx] = ((uint32)(r >> 8) << 24)
			                      | ((uint32)(g >> 8) << 16)
			                      | ((uint32)(b >> 8) <<  8)
			                      | 0xFFu;
		}

		if (!s_ns_bridge_clut_guest || seed != s_ns_bridge_clut_seed)
			fprintf(stderr, "[BRIDGE-CLUT] guest CLUT LIVE: entries=%d seed=0x%08x "
			                "(ctH=0x%08x ct=0x%08x)%s\n",
			        n, seed, ctH, ct, s_ns_bridge_clut_guest ? " [reseeded]" : " [was synthetic]");
		s_ns_bridge_clut_seed  = seed;
		s_ns_bridge_clut_guest = true;
		return;
	} while (0);

	// Fallback: the synthetic table stays live. Announce once per distinct reason.
	static const char *s_last_why = NULL;
	if (why != s_last_why) {
		s_last_why = why;
		fprintf(stderr, "[BRIDGE-CLUT] guest CLUT unavailable (%s) -- using the SYNTHETIC "
		                "approximation; colours will be wrong\n", why);
	}
}

/* Read the native ATI PixMap's own QuickDraw ColorTable without borrowing the
 * bridge's synthetic fallback. Technically, pmTable and its relocatable handle
 * can move while we copy; rechecking the complete identity afterward rejects
 * a torn table. In plain terms, a plausible Mac palette must never repaint the
 * guest with colors it did not publish. */
static inline uint32 ns_bridge_read_lowmem32(uint32 addr);
extern "C" uint64 ns_m18_natmem_emu_base;

// Only native ATI metadata uses this reader. VRAM remains on the BAR0 path.
// A page's architectural generation is checked independently; published object
// identities are also checked after the complete walk below.
#if EMULATED_PPC
#include "paged_mmu.h"
#include "paged_mmu_live.h"
#include "host_mapping_probe.h"
#include "mmio_bus.h"
#include "../include/host_logical_ram_read.h"
extern "C" volatile uint32_t ns_xlate_armed __attribute__((weak));
extern "C" int ns_xlate_host_thread_pa(uint32_t, uint32_t *) __attribute__((weak));
struct NsAtiMetadataReadOps {
    bool (*is_mmio)(uint32_t, uint32_t);
    int (*xlate_host_thread_pa)(uint32_t, uint32_t *);
    bool (*try_arch_state)(void *);
    bool (*arch_state_matches)(const void *);
    bool (*read_phys_bytes)(uint32_t, uint32_t, uint8_t *);
    bool (*read_low_bytes)(uint32_t, uint32_t, uint8_t *);
};
#endif
static bool ns_ati_read_metadata_bytes(uint32 ea, uint32 len, uint8 *out)
{
    if (!out || !len || (ea & 1u) || ea < 0x100u ||
        (uint64_t)ea + len > 0x100000000ULL)
        return false;
#if EMULATED_PPC
    if (&ns_xlate_armed && ns_xlate_armed) {
        if (!ns_xlate_host_thread_pa) return false;
        const NsAtiMetadataReadOps ops = {
            [](uint32_t a, uint32_t n) {
                if (mmio_bus_active && MMIOBusSpanIntersects(a, n)) return true;
                for (uint32_t i = 0; i < n; ++i)
                    if (vm_is_mmio(a + i)) return true;
                return false;
            },
            ns_xlate_host_thread_pa,
            [](void *st) { return pml_live_try_arch_state((paged_mmu_arch_state_t *)st) != 0; },
            [](const void *st) { return pml_live_arch_state_matches((const paged_mmu_arch_state_t *)st) != 0; },
            [](uint32_t a, uint32_t n, uint8_t *dst) {
                if (!ns_host_span_readable((uintptr_t)(VMBaseDiff + vm_wrap_address(a)), n)) return false;
                for (uint32_t i = 0; i < n; ++i) dst[i] = (uint8_t)vm_phys_read_memory_1(a + i);
                return true;
            },
            [](uint32_t a, uint32_t n, uint8_t *dst) {
                const uintptr_t host = (ns_s1_low_armed != 0 && ns_m18_natmem_emu_base != 0)
                    ? (uintptr_t)(ns_m18_natmem_emu_base + a)
                    : (uintptr_t)(VMBaseDiff + vm_wrap_address(a));
                if (!ns_bridge_span_ok(a, n) || !ns_host_span_readable(host, n)) return false;
                for (uint32_t i = 0; i < n; ++i) dst[i] = *(const uint8_t *)(host + i);
                return true;
            }
        };
        uint32 done = 0;
        while (done < len) {
            const uint32 cur = ea + done;
            const uint32 n = std::min(len - done, 0x1000u - (cur & 0xfffu));
            if (!host_logical_ram_read_page<paged_mmu_arch_state_t>(
                    RAMBase, RAMSize, PagedMmuEnabled(), ops,
                    [](uint32_t a, uint32_t n) { return ns_bridge_span_ok(a, n); },
                    cur, n, out + done)) return false;
            done += n;
        }
        return true;
    }
#endif
    // Preserve the established unarmed view, including its acquired low alias.
    if (!ns_bridge_span_ok(ea, len)) return false;
    for (uint32 i = 0; i < len; ++i) out[i] = ReadMacInt8(ea + i);
    return true;
}
static uint32 ns_ati_metadata_u32(const uint8 *p)
{
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | p[3];
}
static uint16 ns_ati_metadata_u16(const uint8 *p)
{
    return ((uint16)p[0] << 8) | p[1];
}
static bool ns_ati_read_metadata_u32(uint32 ea, uint32 *out)
{
    // Keep the native path's established low-memory view before XLATE arms.
    if (ea == 0x08a4u &&
#if EMULATED_PPC
        !(&ns_xlate_armed && ns_xlate_armed)
#else
        true
#endif
    ) {
        *out = ns_bridge_read_lowmem32(ea);
        return true;
    }
    uint8 b[4];
    if (!ns_ati_read_metadata_bytes(ea, sizeof(b), b)) return false;
    *out = ns_ati_metadata_u32(b);
    return true;
}
struct NsAtiPixmapMetadata {
    uint32 gdH, gd, pmH, pm;
    uint8 header[50];
};
static bool ns_ati_read_pixmap_metadata(NsAtiPixmapMetadata *m)
{
    if (!ns_ati_read_metadata_u32(0x08a4, &m->gdH) || !m->gdH ||
        !ns_ati_read_metadata_u32(m->gdH, &m->gd) || !m->gd ||
        (uint64_t)m->gd + 0x19u > 0xffffffffu ||
        !ns_ati_read_metadata_u32(m->gd + 0x16, &m->pmH) || !m->pmH ||
        !ns_ati_read_metadata_u32(m->pmH, &m->pm) || !m->pm)
        return false;
    return ns_ati_read_metadata_bytes(m->pm, sizeof(m->header), m->header);
}
static bool ns_ati_pixmap_metadata_unchanged(const NsAtiPixmapMetadata &m)
{
    NsAtiPixmapMetadata after;
    return ns_ati_read_pixmap_metadata(&after) &&
           m.gdH == after.gdH && m.gd == after.gd &&
           m.pmH == after.pmH && m.pm == after.pm &&
           memcmp(m.header, after.header, sizeof(m.header)) == 0;
}

static bool ns_ati_read_live_clut(uint32 pm, uint32_t out[256], uint32 *seed_out)
{
    uint32 ctH = 0, ct = 0, seed = 0;
    int flags = -1, size = -1;
    auto fail = [&](const char *why) {
        static const char *last_why = NULL;
        if (last_why != why) {
            last_why = why;
            fprintf(stderr,
                    "[ATI-CLUT] unavailable: %s pm=0x%08x ctH=0x%08x "
                    "ct=0x%08x seed=0x%08x flags=0x%04x size=%d\n",
                    why, pm, ctH, ct, seed, flags & 0xffff, size);
        }
        return false;
    };
    if ((uint64_t)pm + 0x2du > 0xffffffffu ||
        !ns_ati_read_metadata_u32(pm + 0x2a, &ctH))
        return fail("pmTable-field");
    if (!ctH || !ns_ati_read_metadata_u32(ctH, &ct))
        return fail("pmTable-handle");
    uint8 header[8];
    if (!ct || !ns_ati_read_metadata_bytes(ct, sizeof(header), header))
        return fail("color-table-header");
    seed = ns_ati_metadata_u32(header);
    flags = (int16)ns_ati_metadata_u16(header + 4);
    size = (int16)ns_ati_metadata_u16(header + 6);
    if (!seed)
        return fail("zero-seed");
    if (size != 255)
        return fail("entry-count");
    if ((flags & 0x8000) == 0)
        return fail("not-device-table");
    /* QuickDraw changes ctSeed when it rewrites the table. Cache only the full
     * relocatable identity so steady 8-bit scanout requalifies metadata, not
     * 256 ColorSpec walks; ignoring the handle could reuse colors after a move. */
    static bool cached = false;
    static uint32 cached_ctH = 0, cached_ct = 0, cached_seed = 0;
    static uint32_t cached_palette[256];
    auto identity_unchanged = [&]() {
        uint32 after_ctH = 0, after_ct = 0;
        uint8 after_header[8];
        return ns_ati_read_metadata_u32(pm + 0x2a, &after_ctH) && after_ctH == ctH &&
               ns_ati_read_metadata_u32(ctH, &after_ct) && after_ct == ct &&
               ns_ati_read_metadata_bytes(ct, sizeof(after_header), after_header) &&
               memcmp(header, after_header, sizeof(header)) == 0;
    };
    if (cached && ctH == cached_ctH && ct == cached_ct && seed == cached_seed) {
        if (!identity_unchanged()) return fail("changed-during-copy");
        memcpy(out, cached_palette, sizeof(cached_palette));
        *seed_out = seed;
        return true;
    }

    uint8 table[256 * 8];
    if ((uint64_t)ct + 8u > 0xffffffffu ||
        !ns_ati_read_metadata_bytes(ct + 8u, sizeof(table), table))
        return fail("color-table-extent");
    for (unsigned i = 0; i < 256; ++i) {
        // A screen device table uses array position as index; value is matching data.
        const uint8 *entry = table + i * 8;
        const uint16 red = ns_ati_metadata_u16(entry + 2);
        const uint16 green = ns_ati_metadata_u16(entry + 4);
        const uint16 blue = ns_ati_metadata_u16(entry + 6);
        out[i] = ((uint32_t)(red >> 8) << 24) |
                 ((uint32_t)(green >> 8) << 16) |
                 ((uint32_t)(blue >> 8) << 8) | 0xffu;
    }
    if (!identity_unchanged())
        return fail("changed-during-copy");
    *seed_out = seed;
    memcpy(cached_palette, out, sizeof(cached_palette));
    cached_ctH = ctH;
    cached_ct = ct;
    cached_seed = seed;
    cached = true;
    static uint32 last_seed = 0;
    if (last_seed != seed) {
        last_seed = seed;
        fprintf(stderr,
                "[ATI-CLUT] guest palette LIVE: entries=256 seed=0x%08x "
                "ctH=0x%08x ct=0x%08x sample=%08x/%08x/%08x\n",
                seed, ctH, ct, out[0], out[1], out[255]);
    }
    return true;
}

// #328 debug (A/B result: VNC bound, boot unperturbed, frame stayed all-black
// -> the copy never ran, and the silent bails swallowed the reason).
//
// PRIME SUSPECT, CONFIRMED (partially) BUT WITH A NUANCE: CLAUDE.md's "Two
// bases on the HEAVY/B2 path" -- the 68k arena emulator direct-addresses low
// memory through NATMEM_EMU (main_unix.cpp:792-818's ns_m18_build_natmem_emu:
// "a SECOND base ... that MIRRORS NATMEM everywhere EXCEPT the first 0x3000"),
// while ReadMacInt32() always reads through the plain NATMEM view
// (VMBaseDiff=NATMEM_OFFSET, src/kpx_cpu/src/cpu/vm.hpp:212-256 -- NOT
// context-sensitive; there is no branch on which base a caller "means").
// src/ui_introspect.cpp:42-58's read_screen_depth() reads MainDevice (0x08A4)
// with a PLAIN ReadMacInt32() -- i.e. the SAME view my bridge was already
// using, not some other "correct" accessor. So ui_introspect.cpp does not
// demonstrate a working pattern here; it has simply never been exercised on
// a HEAVY 68k-arena boot with a live GDevice before today's Finder milestone.
// The actual reference for the CORRECT (NATMEM_EMU) read is
// main_unix.cpp:1104-1130's ns_m18_emu_lowmem_read_atexit(), the "NATMEM_EMU
// -aware reader" ns_bootstate.h:71 documents: `bswap32(*(EMU_BASE+addr))`.
//
// THE NUANCE (main_unix.cpp:882-916): NS_M18_LOWMEM_COHERENT is a
// MachineFrontierGate, DEFAULT-ON FOR NEWWORLD since 2026-06-22 -- when on
// (our actual default config), ns_m18_build_natmem_emu() SKIPS the private
// low-mem overlay entirely, leaving NATMEM_EMU[0..0x4000) a true copy=FALSE
// SHARED alias of NATMEM|0. So on today's exact boot recipe the two bases
// MAY already be the same physical page for low-mem globals -- the split
// CLAUDE.md describes is the legacy/non-coherent behavior, not necessarily
// live here. Rather than assume either way, ns_bridge_read_lowmem32() below
// reads through NATMEM_EMU whenever it exists (cheap, and correct regardless
// of the coherent-mode state); the [BRIDGE] diagnostic further down logs the
// raw value actually seen, so the next run PROVES which case applies instead
// of relying on this analysis.
//
// SCOPE (verified against ui_introspect.cpp, per the ask): only MainDevice
// (0x08A4) is a low-mem-globals read. Everything downstream -- the GDevice
// struct, its gdPMap handle/PixMap, baseAddr -- are ordinary Mac heap/System
// Zone allocations (e.g. the recon-measured GDevice @ 0x100d2f30), not low
// memory, so they are covered by NATMEM_EMU's "mirrors everywhere except the
// first 0x3000" guarantee either way and stay on the plain ReadMacInt32/
// ReadMacInt16/Mac2HostAddr accessors ui_introspect.cpp also uses for them.
extern "C" uint64 ns_m18_natmem_emu_base;   // main_unix.cpp:818; 0 => NATMEM_EMU not built (also read by the [BRIDGE] diagnostic below)

static inline uint32 ns_bridge_read_lowmem32(uint32 addr)
{
	if (ns_m18_natmem_emu_base) {
		volatile uint32 *p = (volatile uint32 *)(uintptr_t)(ns_m18_natmem_emu_base + addr);
		return __builtin_bswap32(*p);        // guest is big-endian; host (arm64) is little-endian
	}
	return ReadMacInt32(addr);               // NATMEM_EMU never built (LIGHT/paravirtual/HEAVY-off): one view only
}

#if EMULATED_PPC
extern "C" volatile uint32_t ns_xlate_armed __attribute__((weak));
extern "C" int ns_xlate_host_thread_pa(uint32_t ea, uint32_t *pa) __attribute__((weak));

// Coherent XLATE (ns_xlate_armed != 0) host-thread reader for the opt-in Stage-B display bridge:
// resolves each page via ns_xlate_host_thread_pa() + vm_phys_read_memory_1() so heap PixMaps,
// ColorTables, and framebuffers >= RAMSize or scattered across discontiguous physical frames are
// read faithfully without calling flat ReadMacInt* / Mac2HostAddr.
static bool ns_bridge_xlate_read_bytes(uint32_t ea, uint32_t len, uint8_t *out)
{
	if (!ns_xlate_host_thread_pa) return false;
	if (len == 0) return true;
	if ((uint64_t)ea + (uint64_t)len > 0x100000000ULL) return false;
	uint32_t done = 0;
	while (done < len) {
		const uint32_t cur = ea + done;
		const uint32_t page_left = 0x1000u - (cur & 0xfffu);
		const uint32_t chunk = (len - done) < page_left ? (len - done) : page_left;
		uint32_t pa = 0;
		const int r = ns_xlate_host_thread_pa(cur, &pa);
		if (r < 0) return false;
		if (r > 0) {
			for (uint32_t i = 0; i < chunk; ++i)
				out[done + i] = (uint8_t)vm_phys_read_memory_1(pa + i);
		} else {
			for (uint32_t i = 0; i < chunk; ++i)
				out[done + i] = (uint8_t)ReadMacInt8(cur + i);
		}
		done += chunk;
	}
	return true;
}

static bool ns_bridge_xlate_read_u32(uint32_t ea, uint32_t *out)
{
	uint8_t b[4];
	if (!ns_bridge_xlate_read_bytes(ea, 4, b)) return false;
	*out = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
	return true;
}

static void ns_bridge_refresh_clut_xlate(uint32 pm)
{
	ns_bridge_build_clut();
	const char *why = NULL;
	uint32 ctH = 0, ct = 0, seed = 0;
	int n = 0;

	do {
		if (pm > 0xffffffffu - 0x2du || !ns_bridge_xlate_read_u32(pm + 0x2a, &ctH)) { why = "pm+0x2A"; break; }
		if (!ctH || (ctH & 1u) || ctH < 0x100u || !ns_bridge_xlate_read_u32(ctH, &ct)) { why = "ctH"; break; }
		if (!ct || (ct & 1u) || ct < 0x100u) { why = "ct"; break; }
		uint8_t hdr[8];
		if (!ns_bridge_xlate_read_bytes(ct, sizeof(hdr), hdr)) { why = "ct"; break; }

		seed = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
		int ctSize = (int16_t)(((uint16_t)hdr[6] << 8) | hdr[7]);
		if (ctSize < 0 || ctSize > 255) { why = "ctSize"; break; }
		n = ctSize + 1;

		if (seed == 0) { why = "seed=0 (torn read)"; break; }
		if (n != 256) { why = "entries!=256 (torn read)"; break; }

		if (s_ns_bridge_clut_guest && seed == s_ns_bridge_clut_seed)
			return;

		std::vector<uint8_t> table((size_t)n * 8u);
		if (ct > 0xffffffffu - (8u + (uint32_t)n * 8u - 1u) ||
		    !ns_bridge_xlate_read_bytes(ct + 8u, (uint32_t)table.size(), table.data())) {
			why = "extent";
			break;
		}

		for (int i = 0; i < n; i++) {
			const uint8_t *ep = table.data() + (size_t)i * 8u;
			const uint16_t v = (uint16_t)(((uint16_t)ep[0] << 8) | ep[1]);
			const uint16_t r = (uint16_t)(((uint16_t)ep[2] << 8) | ep[3]);
			const uint16_t g = (uint16_t)(((uint16_t)ep[4] << 8) | ep[5]);
			const uint16_t b = (uint16_t)(((uint16_t)ep[6] << 8) | ep[7]);
			const uint32_t idx = (v <= 255) ? (uint32_t)v : (uint32_t)i;
			s_ns_bridge_clut[idx] = ((uint32_t)(r >> 8) << 24)
			                      | ((uint32_t)(g >> 8) << 16)
			                      | ((uint32_t)(b >> 8) <<  8)
			                      | 0xFFu;
		}

		if (!s_ns_bridge_clut_guest || seed != s_ns_bridge_clut_seed)
			fprintf(stderr, "[BRIDGE-CLUT] guest CLUT LIVE (xlate): entries=%d seed=0x%08x "
			                "(ctH=0x%08x ct=0x%08x)%s\n",
			        n, seed, ctH, ct, s_ns_bridge_clut_guest ? " [reseeded]" : " [was synthetic]");
		s_ns_bridge_clut_seed = seed;
		s_ns_bridge_clut_guest = true;
		return;
	} while (0);

	static const char *s_last_why = NULL;
	if (why != s_last_why) {
		s_last_why = why;
		fprintf(stderr, "[BRIDGE-CLUT] guest CLUT unavailable (xlate: %s) -- using the SYNTHETIC "
		                "approximation; colours will be wrong\n", why);
	}
}

static void ns_display_bridge_tick_xlate(void)
{
	static uint64_t s_bridge_copies_done = 0;
	static uint64_t s_bridge_pushes_done = 0;

	uint32 gdH = 0, gd = 0, pmH = 0, pm = 0, baseAddr = 0;
	int rowBytes = 0, gTop = 0, gLeft = 0, gBottom = 0, gRight = 0, pixelSize = 0;
	const char *bail = NULL;

	do {
		gdH = ns_bridge_read_lowmem32(0x08A4);
		if (!gdH || (gdH & 1u) || gdH < 0x100u || !ns_bridge_xlate_read_u32(gdH, &gd)) { bail = "gdH"; break; }
		if (!gd || (gd & 1u) || gd < 0x100u || gd > 0xffffffffu - 0x19u ||
		    !ns_bridge_xlate_read_u32(gd + 0x16, &pmH)) { bail = "gd"; break; }
		if (!pmH || (pmH & 1u) || pmH < 0x100u || !ns_bridge_xlate_read_u32(pmH, &pm)) { bail = "pmH"; break; }
		uint8_t pm_hdr[0x22];
		if (!pm || (pm & 1u) || pm < 0x100u || !ns_bridge_xlate_read_bytes(pm, sizeof(pm_hdr), pm_hdr)) { bail = "pm"; break; }

		auto u16 = [&](size_t off) -> uint16_t {
			return (uint16_t)(((uint16_t)pm_hdr[off] << 8) | pm_hdr[off + 1]);
		};
		auto u32 = [&](size_t off) -> uint32_t {
			return ((uint32_t)pm_hdr[off] << 24) | ((uint32_t)pm_hdr[off + 1] << 16) |
			       ((uint32_t)pm_hdr[off + 2] << 8) | pm_hdr[off + 3];
		};
		baseAddr  = u32(0x00);
		rowBytes  = (int)(u16(0x04) & 0x3FFF);
		gTop      = (int16)u16(0x06);
		gLeft     = (int16)u16(0x08);
		gBottom   = (int16)u16(0x0A);
		gRight    = (int16)u16(0x0C);
		pixelSize = (int16)u16(0x20);

		if (!baseAddr || (baseAddr & 1u) || baseAddr < 0x100u) { bail = "baseAddr"; break; }
		if (pixelSize != 8) { bail = "pixelSize!=8"; break; }
		int gw = gRight - gLeft, gh = gBottom - gTop;
		if (gw <= 0 || gh <= 0 || rowBytes <= 0) { bail = "geometry<=0"; break; }
		if (gw > rowBytes) { bail = "row-too-short"; break; }
		if ((uint64_t)rowBytes * (uint64_t)gh > 0x100000000ULL - (uint64_t)baseAddr) { bail = "extent-unmapped"; break; }

		const VIDEO_MODE &mode = drv->mode;
		if ((int)VIDEO_MODE_DEPTH != VIDEO_DEPTH_32BIT) { bail = "dst-depth!=32"; break; }
		int dst_w = (int)VIDEO_MODE_X, dst_h = (int)VIDEO_MODE_Y, dst_row_bytes = (int)VIDEO_MODE_ROW_BYTES;
		if (dst_w <= 0 || dst_h <= 0 || dst_row_bytes <= 0) { bail = "dst-geometry<=0"; break; }
		if (gw > dst_w || gh > dst_h) { bail = "dst-too-small"; break; }

		std::vector<uint8_t> fb((size_t)gw * (size_t)gh);
		bool fb_ok = true;
		for (int y = 0; y < gh; y++) {
			const uint32_t row_ea = baseAddr + (uint32_t)((uint64_t)y * (uint64_t)rowBytes);
			if (!ns_bridge_xlate_read_bytes(row_ea, (uint32_t)gw, fb.data() + (size_t)y * (size_t)gw)) {
				fb_ok = false;
				break;
			}
		}
		if (!fb_ok) { bail = "extent-unmapped"; break; }

		ns_bridge_refresh_clut_xlate(pm);

		int off_x = (dst_w - gw) / 2, off_y = (dst_h - gh) / 2;
		memset(the_buffer, 0, (size_t)dst_row_bytes * dst_h);
		for (int y = 0; y < gh; y++) {
			const uint8_t *srow = fb.data() + (size_t)y * (size_t)gw;
			uint32_t *drow = (uint32_t *)(the_buffer + (size_t)(y + off_y) * dst_row_bytes) + off_x;
			for (int x = 0; x < gw; x++)
				drow[x] = s_ns_bridge_clut[srow[x]];
		}
		++s_bridge_copies_done;
	} while (0);

	static uint64_t s_bridge_tick_count = 0;
	++s_bridge_tick_count;
	if (s_bridge_tick_count <= 10 || (s_bridge_tick_count % 600) == 0) {
		fprintf(stderr, "[BRIDGE] xlate=1 tick=%llu raw[0x8A4]/gdH=0x%08x gd=0x%08x pmH=0x%08x "
		        "pm=0x%08x baseAddr=0x%08x rowBytes=%d bounds=(t=%d,l=%d,b=%d,r=%d) pixelSize=%d "
		        "emu_base=%s bail=%s copies_done=%llu pushes_done=%llu present_calls=%llu "
		        "host_surface=%s%s",
		        (unsigned long long)s_bridge_tick_count, (unsigned)gdH, (unsigned)gd,
		        (unsigned)pmH, (unsigned)pm, (unsigned)baseAddr, rowBytes, gTop, gLeft, gBottom, gRight,
		        pixelSize, ns_m18_natmem_emu_base ? "yes" : "no", bail ? bail : "none",
		        (unsigned long long)s_bridge_copies_done, (unsigned long long)s_bridge_pushes_done,
		        (unsigned long long)s_present_sdl_video_calls,
		        host_surface ? "yes" : "no",
		        host_surface ? "" : " (NULL -- push impossible)");
		if (host_surface)
			fprintf(stderr, " surface=%dx%d drv->s==host_surface:%s", host_surface->w, host_surface->h,
			        (drv && drv->s == host_surface) ? "yes" : "no");
		if (s_bridge_tick_count > 10)
			fprintf(stderr, " [suppressed, total=%llu]", (unsigned long long)s_bridge_tick_count);
		fprintf(stderr, "\n");
	}
}
#endif

// Read+blit the guest's real (heap) framebuffer into `the_buffer`, once per
// throttled refresh tick (called from video_refresh_window_static(), same
// cadence as the real update_display_static* dispatch below). Bails
// silently on ANY failed pointer/geometry check -- e.g. during boot stages
// before the GDevice is up, or if the faithful attach (Stage C) is already
// live (baseAddr would already equal screen_base; harmless to still run,
// just re-copies the same content the emulator already has). Every bail (or
// success) is recorded in `bail` and surfaced by the [BRIDGE] diagnostic
// below -- see its comment for the rate-limit policy.
static void ns_display_bridge_tick(void)
{
	static const bool s_enabled = MachineEnvFlag("NS_M18_DISPLAY_BRIDGE");
	if (!s_enabled) return;
	if (!drv || !the_buffer) return;
#if EMULATED_PPC
	if (&ns_xlate_armed != NULL && ns_xlate_armed != 0) {
		ns_display_bridge_tick_xlate();
		return;
	}
#endif

	// Running totals across the whole boot (never reset), reported by the
	// [BRIDGE] line below. s_bridge_pushes_done stays 0 after engine VNC removal.
	static uint64_t s_bridge_copies_done = 0;
	static uint64_t s_bridge_pushes_done = 0;

	// Diagnostic state -- populated as far as the walk gets, then logged by
	// the [BRIDGE] line below regardless of where (or whether) it bails.
	uint32 gdH = 0, gd = 0, pmH = 0, pm = 0, baseAddr = 0;
	int rowBytes = 0, gTop = 0, gLeft = 0, gBottom = 0, gRight = 0, pixelSize = 0;
	const char *bail = NULL;

	do {
		// Walk MainDevice (GDHandle @ low-mem 0x08A4, NATMEM_EMU-aware read --
		// see ns_bridge_read_lowmem32() above) -> GDevice -> gdPMap (PixMapHandle
		// @ GDevice+0x16) -> PixMap. Offsets verified against
		// src/ui_introspect.cpp's read_screen_depth() (baseAddr/rowBytes/bounds
		// cross-checked against the classic Mac PixMap layout it documents).
		gdH = ns_bridge_read_lowmem32(0x08A4);           // MainDevice (GDHandle)
		if (!gdH || !ns_bridge_span_ok(gdH, 4)) { bail = "gdH"; break; }
		gd = ReadMacInt32(gdH);                          // -> GDevice (ordinary RAM)
		if (!gd || !ns_bridge_span_ok(gd, 1) || !ns_bridge_span_ok((uint64_t)gd + 0x16, 4)) { bail = "gd"; break; }
		pmH = ReadMacInt32(gd + 0x16);                    // gdPMap (PixMapHandle)
		if (!pmH || !ns_bridge_span_ok(pmH, 4)) { bail = "pmH"; break; }
		pm = ReadMacInt32(pmH);                           // -> PixMap
		if (!pm || !ns_bridge_span_ok(pm, 0x22)) { bail = "pm"; break; }

		baseAddr  = ReadMacInt32(pm + 0x00);
		rowBytes  = (int)(ReadMacInt16(pm + 0x04) & 0x3FFF);    // high bits are PixMap flags
		gTop      = (int16)ReadMacInt16(pm + 0x06);             // bounds: top,left,bottom,right
		gLeft     = (int16)ReadMacInt16(pm + 0x08);
		gBottom   = (int16)ReadMacInt16(pm + 0x0A);
		gRight    = (int16)ReadMacInt16(pm + 0x0C);
		pixelSize = (int16)ReadMacInt16(pm + 0x20);

		if (!baseAddr || !ns_bridge_span_ok(baseAddr, 1)) { bail = "baseAddr"; break; }
		if (pixelSize != 8) { bail = "pixelSize!=8"; break; }   // only the measured 8bpp guest case is handled (interim scope)
		int gw = gRight - gLeft, gh = gBottom - gTop;
		if (gw <= 0 || gh <= 0 || rowBytes <= 0) { bail = "geometry<=0"; break; }
		// Each 8-bit pixel consumes one source byte. The complete allocation
		// bound below is only valid if the last row fits its declared stride.
		if (gw > rowBytes) { bail = "row-too-short"; break; }
		if ((uint64_t)rowBytes * (uint64_t)gh > ((uint64_t)RAMBase + (uint64_t)RAMSize) - baseAddr) { bail = "extent-unmapped"; break; }

		// `the_buffer`'s current mode: only the measured/expected mode (32bpp
		// host surface) is handled -- bail on anything else rather than guess a
		// conversion. This is an interim diagnostic bridge, not a general
		// blitter (per the plan doc's scope).
		const VIDEO_MODE &mode = drv->mode;
		if ((int)VIDEO_MODE_DEPTH != VIDEO_DEPTH_32BIT) { bail = "dst-depth!=32"; break; }
		int dst_w = (int)VIDEO_MODE_X, dst_h = (int)VIDEO_MODE_Y, dst_row_bytes = (int)VIDEO_MODE_ROW_BYTES;
		if (dst_w <= 0 || dst_h <= 0 || dst_row_bytes <= 0) { bail = "dst-geometry<=0"; break; }
		if (gw > dst_w || gh > dst_h) { bail = "dst-too-small"; break; }      // geometry must fit (centered placement)

		ns_bridge_refresh_clut(pm);   // #336: live guest CLUT, synthetic fallback

		const uint8_t *src = Mac2HostAddr(baseAddr);
		int off_x = (dst_w - gw) / 2, off_y = (dst_h - gh) / 2;

		// Cheap: 640x480 = ~300KB/tick (within the plan doc's stated budget).
		memset(the_buffer, 0, (size_t)dst_row_bytes * dst_h);
		for (int y = 0; y < gh; y++) {
			const uint8_t *srow = src + (size_t)y * rowBytes;
			uint32_t *drow = (uint32_t *)(the_buffer + (size_t)(y + off_y) * dst_row_bytes) + off_x;
			for (int x = 0; x < gw; x++)
				drow[x] = s_ns_bridge_clut[srow[x]];
		}
		++s_bridge_copies_done;
	} while (0);

	// [BRIDGE] diagnostic (permanent, cheap; #328 debug ask). First-10 +
	// every-600th policy, same shape as the sheepshaver_glue.cpp flood
	// guards (#324): print the first 10 ticks verbatim, then every 600th
	// with a running total, so every future bridge failure (or success) is
	// self-explaining from the log alone -- no per-pixel logging, and no
	// cost at all when the gate is off (this line is unreachable in that
	// case, same as the rest of the function).
	static uint64_t s_bridge_tick_count = 0;
	++s_bridge_tick_count;
	if (s_bridge_tick_count <= 10 || (s_bridge_tick_count % 600) == 0) {
		// gdH IS the raw [0x8A4] read (via ns_bridge_read_lowmem32, the
		// NATMEM_EMU-aware accessor) -- one field, not two.
		fprintf(stderr, "[BRIDGE] tick=%llu raw[0x8A4]/gdH=0x%08x gd=0x%08x pmH=0x%08x "
		        "pm=0x%08x baseAddr=0x%08x rowBytes=%d bounds=(t=%d,l=%d,b=%d,r=%d) pixelSize=%d "
		        "emu_base=%s bail=%s copies_done=%llu pushes_done=%llu present_calls=%llu "
		        "host_surface=%s%s",
		        (unsigned long long)s_bridge_tick_count, (unsigned)gdH, (unsigned)gd,
		        (unsigned)pmH, (unsigned)pm, (unsigned)baseAddr, rowBytes, gTop, gLeft, gBottom, gRight,
		        pixelSize, ns_m18_natmem_emu_base ? "yes" : "no", bail ? bail : "none",
		        (unsigned long long)s_bridge_copies_done, (unsigned long long)s_bridge_pushes_done,
		        (unsigned long long)s_present_sdl_video_calls,
		        host_surface ? "yes" : "no",
		        host_surface ? "" : " (NULL -- push impossible)");
		if (host_surface)
			fprintf(stderr, " surface=%dx%d drv->s==host_surface:%s", host_surface->w, host_surface->h,
			        (drv && drv->s == host_surface) ? "yes" : "no");
		if (s_bridge_tick_count > 10)
			fprintf(stderr, " [suppressed, total=%llu]", (unsigned long long)s_bridge_tick_count);
		fprintf(stderr, "\n");
	}
}

/*
 * Present the mode selected by the real Rage128 NDRV, rather than continuing
 * to interpret BAR0 with the mode that happened to create the SDL window.
 *
 * The guest and host modes are deliberately separate contracts. VModes/Prefs describe
 * the host window we opened before Mac OS ran.  Once ATY,Rage128Pk owns the
 * display, its live main-GDevice PixMap describes what the guest is actually
 * writing.  The first measured native mode is:
 *
 *   baseAddr=0x82008000, rowBytes=0x700, bounds=800x600,
 *   pixelType=16, pixelSize=16, cmpCount=3, cmpSize=5.
 *
 * Once Finder is live, the same NDRV changes that record to rowBytes=0xd00,
 * pixelSize=32, cmpCount=3, cmpSize=8. Read-only BAR0 dumps measured its
 * words as big-endian 0x00RRGGBB; ati_scanout.h records the exact operands.
 * A later authentic Monitors selection publishes 1024x768 indexed 8-bit
 * scanout (`rowBytes=0x400`, type/size 0/8, components 1x8) and a live
 * QuickDraw screen-device ColorTable. Its array order supplies the pixel
 * indices because ctFlags bit 15 repurposes ColorSpec.value.
 *
 * Copying those bytes as the original 640x480x32 VModes surface produced the
 * repeated/tiled startup image captured in Round 29.  This adapter changes no
 * guest state and does not invent a CRTC mode: it walks the same authentic
 * GDevice/PixMap records QuickDraw consumes, converts the measured RGB555
 * pixels into SDL's 32-bit staging surface.  Since #2660 that surface is
 * resized to the guest mode, so the conversion is 1:1; nearest scaling remains
 * only as the fallback (NS_ATI_HOST_FOLLOW_GUEST=0 or an out-of-range mode).
 * BAR0 remains the guest-owned source of truth.
 *
 * Keep this distinct from NS_M18_DISPLAY_BRIDGE above.  That historical,
 * default-off diagnostic copied an unbound COFB heap framebuffer.  Here a
 * bound native driver already publishes the real BAR0 base, and host display
 * plumbing must follow its mode changes just as physical scanout hardware
 * would.  The path is reachable only under the default-off ATI aperture gate.
 */
/* Serve a pending Console frame request from the retained ATI staging surface. The tick keeps
 * the last good staging frame when a PixMap read is transient or torn; without this, such a
 * bail-out also dropped the requested frame, and while the guest was busy (a held drag measured
 * 3 s+, golden console stage) every capture returned "still initializing". Called only with no
 * video lock held. Bound: used only for the two transient read exits (metadata read failed, or the
 * PixMap changed mid-read); an unsupported format or a PixMap outside the ATI aperture still
 * yields no frame, so a real scanout failure stays visible to capture clients. */
static void ati_sample_retained_console_frame()
{
	if (!s_ati_native_scanout_active ||
	    !s_console_frame_requested.load(std::memory_order_relaxed))
		return;
	SDL_LockMutex(sdl_update_video_mutex);
	if (!SDL_MUSTLOCK(drv->s))
		sample_console_frame_locked();
	else if (SDL_LockSurface(drv->s)) {
		sample_console_frame_locked();
		SDL_UnlockSurface(drv->s);
	}
	SDL_UnlockMutex(sdl_update_video_mutex);
}

static bool ns_ati_native_scanout_tick(void)
{
	if (!MachineAtiAperturesEnabled() || !drv || !drv->s || !the_buffer_copy)
		return false;

	static uint32 last_base = 0;
	static int last_row_bytes = 0, last_width = 0, last_height = 0,
	           last_pixel_size = 0, last_host_width = 0, last_host_height = 0;
	static uint32 last_indexed_clut_seed = 0;
	static vector<uint8> scanout_snapshot;
	static vector<AtiRowSpan> scanout_row_spans;

	if (s_ati_native_scanout_reset_requested.exchange(false, std::memory_order_acq_rel)) {
		s_ati_native_scanout_active = false;
		last_base = 0;
		last_row_bytes = 0;
		last_width = 0;
		last_height = 0;
		last_pixel_size = 0;
		last_host_width = 0;
		last_host_height = 0;
		last_indexed_clut_seed = 0;
	}

    NsAtiPixmapMetadata metadata;
    if (!ns_ati_read_pixmap_metadata(&metadata))
        { ati_sample_retained_console_frame(); return s_ati_native_scanout_active; }
    const uint32 pm = metadata.pm;
    const uint8 *ph = metadata.header;
    const uint32 base = ns_ati_metadata_u32(ph);
    const int row_bytes = ns_ati_metadata_u16(ph + 4) & 0x3fff;
    const int top = (int16)ns_ati_metadata_u16(ph + 6);
    const int left = (int16)ns_ati_metadata_u16(ph + 8);
    const int bottom = (int16)ns_ati_metadata_u16(ph + 10);
    const int right = (int16)ns_ati_metadata_u16(ph + 12);
    const int pixel_type = (int16)ns_ati_metadata_u16(ph + 0x1e);
    const int pixel_size = (int16)ns_ati_metadata_u16(ph + 0x20);
    const int cmp_count = (int16)ns_ati_metadata_u16(ph + 0x22);
    const int cmp_size = (int16)ns_ati_metadata_u16(ph + 0x24);
	const int width = right - left;
	const int height = bottom - top;
	const AtiScanoutDescriptor descriptor = {
		width, height, row_bytes, pixel_type, pixel_size, cmp_count, cmp_size
	};

	/* Ignore ordinary-RAM PixMaps (including the early 32x32 one) before
	 * diagnosing format. Only a PixMap whose complete source begins in ATI BAR0
	 * can describe native scanout. ATI VRAM intentionally lies above normal RAM,
	 * so the ordinary-RAM validator is not appropriate here. */
	if (base < fb_aperture_base || base >= fb_aperture_base + fb_aperture_size)
		return s_ati_native_scanout_active;

	const bool is_rgb555 = ati_scanout_is_measured_rgb555(descriptor);
	/* The bootstrap VModes PixMap is also 32-bit, but it predates native ATI
	 * ownership and already has a correct raw presentation path. The measured
	 * xRGB8888 mode is the NDRV transition after RGB555 takeover, so require
	 * that takeover on cold boot. A restored driver can skip the transition.
	 * Even then, publish nothing until the live descriptor, BAR extent and
	 * staging copy below have passed the same checks as a mode change. */
	const bool is_xrgb8888 = ati_scanout_accept_xrgb8888(
		descriptor, s_ati_native_scanout_active,
		s_ati_restored_scanout.load(std::memory_order_acquire));
	uint32_t indexed_clut[256];
	uint32 indexed_clut_seed = 0;
	const bool is_indexed8 = ati_scanout_is_measured_indexed8(descriptor);
	const bool has_live_indexed_clut = is_indexed8 &&
	    ns_ati_read_live_clut(pm, indexed_clut, &indexed_clut_seed);
    if (!ns_ati_pixmap_metadata_unchanged(metadata))
        { ati_sample_retained_console_frame(); return s_ati_native_scanout_active; }
	(void)has_live_indexed_clut;
	(void)indexed_clut_seed;
	/* These are the formats measured at the mechanism site. Bail loudly on
	 * any other native mode instead of silently guessing its packing. After
	 * activation, retain the last good staging frame so a transient/torn
	 * PixMap update cannot fall back to the known-wrong raw 32-bit copy. */
	if ((!is_rgb555 && !is_xrgb8888 && !(is_indexed8 && has_live_indexed_clut)) ||
	    drv->s->w <= 0 || drv->s->h <= 0 || drv->s->pitch < drv->s->w * 4) {
		static bool warned = false;
		/* Before native takeover the boot PixMap still describes the original
		 * 640x480x32 VModes surface, which the raw path below handles. Diagnose
		 * a new format only after ATI scanout was genuinely activated. */
		if (!warned && s_ati_native_scanout_active) {
			warned = true;
			fprintf(stderr,
			        "[ATI-MODE] unsupported live PixMap: base=0x%08x "
			        "rowBytes=%d bounds=%dx%d type/size=%d/%d cmp=%d/%d\n",
			        base, row_bytes, width, height, pixel_type, pixel_size,
			        cmp_count, cmp_size);
		}
		return s_ati_native_scanout_active;
	}

	/* Validate the complete padded source extent against the mapped PCI BAR. */
	const uint64 source_bytes = (uint64)row_bytes * (uint64)height;
	const uint64 bar_offset = (uint64)base - fb_aperture_base;
	if (source_bytes > (uint64)fb_aperture_size - bar_offset)
		return s_ati_native_scanout_active;
	/* The boot VModes copy is only 640x480x32, while the measured Finder mode
	 * is 800x600 with padded 0xd00-byte rows (1,996,800 bytes). Keep a separate
	 * snapshot sized only after the complete BAR extent passes validation;
	 * enlarging the_buffer_copy would corrupt its independent allocation and
	 * framebuffer-release contract. */
	if (scanout_snapshot.size() != (size_t)source_bytes)
		scanout_snapshot.resize((size_t)source_bytes);
	uint8 *snapshot = &scanout_snapshot[0];

	/* #2660: make the staging surface (and therefore the SDL texture and the
	 * VNC framebuffer, which both take their size from it) follow the guest's
	 * live mode so the conversion below is 1:1 instead of a nearest resample
	 * into the prefs `screen` size. Host-only: no guest mode is requested
	 * (see ati_scanout_host_should_follow for why that matters). Only the
	 * owned 32-bit staging layout is replaced (drv->s == guest_surface ==
	 * host_surface); any other layout keeps the scaled fallback.
	 * NS_ATI_HOST_FOLLOW_GUEST=0 restores the fixed-size, scaled surface. */
	static const bool s_follow_guest = [] {
		const char *e = getenv("NS_ATI_HOST_FOLLOW_GUEST");
		return !(e && e[0] == '0' && e[1] == 0);
	}();
	bool resized_to_guest = false;
	if (s_follow_guest && drv->s == guest_surface && drv->s == host_surface &&
	    ati_scanout_host_should_follow(width, height, drv->s->w, drv->s->h)) {
		SDL_Surface *replacement = SDL_CreateSurface(width, height, drv->s->format);
		if (replacement) {
			SDL_LockMutex(sdl_update_video_mutex);
			const int old_w = drv->s->w, old_h = drv->s->h;
			/* Freed later on the renderer thread; see s_ati_retired_surfaces. */
			s_ati_retired_surfaces.push_back(drv->s);
			drv->s = guest_surface = host_surface = replacement;
			s_ati_host_width.store(width, std::memory_order_release);
			s_ati_host_height.store(height, std::memory_order_release);
			sdl_update_video_rect.x = 0;
			sdl_update_video_rect.y = 0;
			sdl_update_video_rect.w = width;
			sdl_update_video_rect.h = height;
			SDL_UnlockMutex(sdl_update_video_mutex);
			resized_to_guest = true;
			fprintf(stderr, "[ATI-MODE] host surface follows guest: %dx%d -> %dx%d "
			        "(1:1, no resample; NS_ATI_HOST_FOLLOW_GUEST=0 opts out)\n",
			        old_w, old_h, width, height);
		} else {
			static bool warned_alloc = false;
			if (!warned_alloc) {
				warned_alloc = true;
				fprintf(stderr, "[ATI-MODE] host surface follow to %dx%d failed (%s); "
				        "keeping the scaled surface\n", width, height, SDL_GetError());
			}
		}
	}

	const uint8 *src = (const uint8 *)Mac2HostAddr(base);
	const int bytes_per_pixel = is_xrgb8888 ? 4 : (is_rgb555 ? 2 : 1);
	const bool same_layout = !resized_to_guest && s_ati_native_scanout_active &&
	    base == last_base && row_bytes == last_row_bytes &&
	    width == last_width && height == last_height && pixel_size == last_pixel_size &&
	    drv->s->w == last_host_width && drv->s->h == last_host_height &&
	    (!is_indexed8 || indexed_clut_seed == last_indexed_clut_seed);
	const int first_dirty_y = same_layout
	    ? ati_find_first_dirty_row(src, snapshot, width, height, row_bytes, bytes_per_pixel)
	    : 0;
	const bool unchanged = same_layout && first_dirty_y < 0;
	/* One token follows the exact converted frame through the asynchronous
	 * presenter and VNC worker. Without it, equal/change-coalesced hashes from
	 * adjacent refreshes can be paired and falsely blamed on the wrong stage. */
	const uint64_t refresh_generation = unchanged
		? s_r100_artifact_pending_generation.load(std::memory_order_acquire)
		: s_r100_artifact_refresh_generation.fetch_add(
		      1, std::memory_order_acq_rel) + 1;
	uint64_t live_hash[2] = {0, 0};
	if (r100_artifact_pipeline_hash_enabled() && is_xrgb8888) {
		static std::atomic<uint64_t> last_live_a{UINT64_MAX}, last_live_b{UINT64_MAX};
		static std::atomic<uint64_t> last_snapshot_a{UINT64_MAX}, last_snapshot_b{UINT64_MAX};
		static std::atomic<uint64_t> last_staging_a{UINT64_MAX}, last_staging_b{UINT64_MAX};
		for (int i = 0; i < 2; ++i)
			live_hash[i] = r100_artifact_hash_xrgb(src, descriptor, drv->s->w, drv->s->h,
			                                              s_r100_artifact_rects[i]);
		SDL_LockMutex(sdl_update_video_mutex);
		if (SDL_MUSTLOCK(drv->s)) SDL_LockSurface(drv->s);
		for (int i = 0; i < 2; ++i) {
			std::atomic<uint64_t> &last_live = i ? last_live_b : last_live_a;
			std::atomic<uint64_t> &last_snapshot = i ? last_snapshot_b : last_snapshot_a;
			std::atomic<uint64_t> &last_staging = i ? last_staging_b : last_staging_a;
			const uint64_t snapshot_hash = r100_artifact_hash_xrgb(snapshot, descriptor,
				drv->s->w, drv->s->h, s_r100_artifact_rects[i]);
			const uint64_t staging_hash =
				r100_artifact_hash_surface(drv->s, s_r100_artifact_rects[i]);
			r100_artifact_log("scan-pre", refresh_generation, (char)('A' + i),
				live_hash[i], snapshot_hash, staging_hash, NULL, unchanged, false,
				last_live, last_snapshot, last_staging);
		}
		if (SDL_MUSTLOCK(drv->s)) SDL_UnlockSurface(drv->s);
		SDL_UnlockMutex(sdl_update_video_mutex);
	}
	if (unchanged) {
		// A newly opened Console must be able to pull a static desktop.
		ati_sample_retained_console_frame();
		return true;
	}

	SDL_LockMutex(sdl_update_video_mutex);
	if (SDL_MUSTLOCK(drv->s))
		SDL_LockSurface(drv->s);

	/* Snapshot first, then convert only that immutable copy. If the guest
	 * changes BAR0 concurrently, the new bytes either made this snapshot or
	 * differ at the next tick. Converting live bytes and snapshotting afterward
	 * could instead mark an unseen intermediate frame as already presented.
	 * On steady-state same-layout frames without diagnostic pipeline hashing,
	 * diff and copy only the changed pixel spans into snapshot so unchanged
	 * rows/margins stay untouched in both snapshot and staging surface. */
	const bool full_update = !same_layout || r100_artifact_pipeline_hash_enabled();
	AtiDirtyRect src_dirty = {0, 0, width, height};
	if (full_update) {
		memcpy(snapshot, src, (size_t)source_bytes);
	} else {
		if (scanout_row_spans.size() < (size_t)height)
			scanout_row_spans.resize((size_t)height);
		if (!ati_snapshot_diff_and_copy_rows(src, snapshot, width, height, row_bytes,
		                                     bytes_per_pixel, first_dirty_y,
		                                     scanout_row_spans.data(), &src_dirty)) {
			if (console_frame_enabled())
				sample_console_frame_locked();
			if (SDL_MUSTLOCK(drv->s))
				SDL_UnlockSurface(drv->s);
			SDL_UnlockMutex(sdl_update_video_mutex);
			return true;
		}
	}

#ifdef SHEEPSHAVER
	/* The manifest is an oracle for the frame actually converted below. Sample
	 * the immutable post-copy bytes, not live BAR memory that guest writes can
	 * race. Unchanged ticks intentionally do not create a partial generation;
	 * summary counters distinguish that from a hook which never entered. */
	NSATIWatchManifestScanPre(refresh_generation,
	    s_refresh_present_generation.load(std::memory_order_acquire),
	    base, row_bytes, width, height, drv->s->w, drv->s->h, pixel_type,
	    pixel_size, cmp_count, cmp_size, indexed_clut_seed, is_indexed8, false,
	    snapshot, source_bytes);
#endif

	SDL_Rect dirty_rect = {0, 0, drv->s->w, drv->s->h};
	if (full_update) {
		if (is_rgb555)
			ati_convert_rgb555_snapshot(snapshot, descriptor,
			                            (uint32 *)drv->s->pixels, drv->s->w, drv->s->h,
			                            drv->s->pitch);
		else if (is_xrgb8888)
			ati_convert_xrgb8888_snapshot(snapshot, descriptor,
			                              (uint32 *)drv->s->pixels, drv->s->w, drv->s->h,
			                              drv->s->pitch);
		else
			ati_convert_indexed8_snapshot(snapshot, descriptor, indexed_clut,
			                              (uint32 *)drv->s->pixels, drv->s->w, drv->s->h,
			                              drv->s->pitch);
	} else {
		AtiDirtyRect dst_dirty;
		if (is_rgb555)
			dst_dirty = ati_convert_rgb555_dirty_spans(
			    snapshot, descriptor, scanout_row_spans.data(), src_dirty,
			    (uint32 *)drv->s->pixels, drv->s->w, drv->s->h, drv->s->pitch);
		else if (is_xrgb8888)
			dst_dirty = ati_convert_xrgb8888_dirty_spans(
			    snapshot, descriptor, scanout_row_spans.data(), src_dirty,
			    (uint32 *)drv->s->pixels, drv->s->w, drv->s->h, drv->s->pitch);
		else
			dst_dirty = ati_convert_indexed8_dirty_spans(
			    snapshot, descriptor, indexed_clut, scanout_row_spans.data(), src_dirty,
			    (uint32 *)drv->s->pixels, drv->s->w, drv->s->h, drv->s->pitch);
		dirty_rect = {dst_dirty.x, dst_dirty.y, dst_dirty.w, dst_dirty.h};
		int wx = 0, wy = 0;
		if (NSATIWatchManifestPoint(0, &wx, &wy)) {
			// Armed watch/lifecycle diagnostics expect all 4 watch points covered
			// in present-input and VNC stages; fall back to full rect only then.
			dirty_rect = {0, 0, drv->s->w, drv->s->h};
		}
	}
	if (is_rgb555 || is_xrgb8888)
		ati_watch_manifest_surface_stage("scan-post", refresh_generation,
			drv->s, NULL);
	if (r100_artifact_pipeline_hash_enabled() && is_xrgb8888) {
		static std::atomic<uint64_t> last_live_a{UINT64_MAX}, last_live_b{UINT64_MAX};
		static std::atomic<uint64_t> last_snapshot_a{UINT64_MAX}, last_snapshot_b{UINT64_MAX};
		static std::atomic<uint64_t> last_staging_a{UINT64_MAX}, last_staging_b{UINT64_MAX};
		for (int i = 0; i < 2; ++i) {
			std::atomic<uint64_t> &last_live = i ? last_live_b : last_live_a;
			std::atomic<uint64_t> &last_snapshot = i ? last_snapshot_b : last_snapshot_a;
			std::atomic<uint64_t> &last_staging = i ? last_staging_b : last_staging_a;
			const uint64_t snapshot_hash = r100_artifact_hash_xrgb(snapshot, descriptor,
				drv->s->w, drv->s->h, s_r100_artifact_rects[i]);
			const uint64_t staging_hash =
				r100_artifact_hash_surface(drv->s, s_r100_artifact_rects[i]);
			r100_artifact_log("scan-post", refresh_generation, (char)('A' + i),
				live_hash[i], snapshot_hash, staging_hash, NULL, false, true,
				last_live, last_snapshot, last_staging);
		}
	}
	s_r100_artifact_pending_generation.store(
		refresh_generation, std::memory_order_release);
	const bool was_active = s_ati_native_scanout_active;
	s_ati_native_scanout_active = true;
	if (!was_active) s_ati_restored_scanout.store(false, std::memory_order_release);
	if (console_frame_enabled()) {
		if (!was_active || width != last_width || height != last_height ||
		    pixel_size != last_pixel_size)
			invalidate_console_frame();
		sample_console_frame_locked();
	}
	/* Arm consumers may trust this only because format and the complete BAR
	 * extent were validated above. In particular, a configured ATI PCI device
	 * is not proof that the guest NDRV has taken ownership of scanout. */
	VideoNotifyNativeAtiLive();
	/* Publish geometry only after the existing PixMap and BAR validation. */
	s_ati_guest_width.store(width, std::memory_order_release);
	s_ati_guest_height.store(height, std::memory_order_release);
	s_ati_host_width.store(drv->s->w, std::memory_order_release);
	s_ati_host_height.store(drv->s->h, std::memory_order_release);

	if (SDL_MUSTLOCK(drv->s))
		SDL_UnlockSurface(drv->s);
	if (dirty_rect.w > 0 && dirty_rect.h > 0)
		SDL_GetRectUnion(&sdl_update_video_rect, &dirty_rect, &sdl_update_video_rect);
	// Publish the new mode before the presenter can see its pixels. Otherwise
	// the first same-size frame could still use the old drag baseline.
	const bool mode_changed = !was_active || base != last_base || row_bytes != last_row_bytes ||
	    width != last_width || height != last_height || pixel_size != last_pixel_size;
	if (mode_changed)
		VideoBumpDisplayModeGeneration();
	SDL_UnlockMutex(sdl_update_video_mutex);

	if (mode_changed) {
		fprintf(stderr,
		        "[ATI-MODE] live PixMap: base=0x%08x rowBytes=%d "
		        "guest=%dx%dx%d %s -> host=%dx%dx32 (%s)\n",
		        base, row_bytes, width, height, pixel_size,
		        is_rgb555 ? "RGB555" : (is_xrgb8888 ? "xRGB8888" : "indexed8-live-CLUT"),
		        drv->s->w, drv->s->h,
		        (drv->s->w == width && drv->s->h == height) ? "1:1" : "nearest-scaled");
	}
	last_base = base;
	last_row_bytes = row_bytes;
	last_width = width;
	last_height = height;
	last_pixel_size = pixel_size;
	last_host_width = drv->s->w;
	last_host_height = drv->s->h;
	last_indexed_clut_seed = is_indexed8 ? indexed_clut_seed : 0;
	return true;
}
#endif // SHEEPSHAVER

static void video_refresh_dga(void)
{
	// Quit DGA mode if requested
	possibly_quit_dga_mode();
	video_refresh_window_static();
}

#ifdef ENABLE_VOSF
#if REAL_ADDRESSING || DIRECT_ADDRESSING
static void video_refresh_dga_vosf(void)
{
	// Quit DGA mode if requested
	possibly_quit_dga_mode();
	
	// Update display (VOSF variant)
	static uint32 tick_counter = 0;
	if (++tick_counter >= __atomic_load_n(&frame_skip, __ATOMIC_RELAXED)) {
		tick_counter = 0;
		if (mainBuffer.dirty) {
			LOCK_VOSF;
			update_display_dga_vosf(drv);
			UNLOCK_VOSF;
		}
	}
}
#endif

static void video_refresh_window_vosf(void)
{
	// Ungrab mouse if requested
	possibly_ungrab_mouse();
	
	// Update display (VOSF variant)
	static uint32 tick_counter = 0;
	if (++tick_counter >= __atomic_load_n(&frame_skip, __ATOMIC_RELAXED)) {
		tick_counter = 0;
		if (mainBuffer.dirty) {
			LOCK_VOSF;
			update_display_window_vosf(drv);
			UNLOCK_VOSF;
		}
#ifdef SHEEPSHAVER
		sample_non_ati_console_frame_if_requested();
#endif
	}
}
#endif // def ENABLE_VOSF

static void video_refresh_window_static(void)
{
	// Ungrab mouse if requested
	possibly_ungrab_mouse();

	// Update display (static variant)
	static uint32 tick_counter = 0;
	if (++tick_counter >= __atomic_load_n(&frame_skip, __ATOMIC_RELAXED)) {
		tick_counter = 0;
#ifdef SHEEPSHAVER
		/* A bound ATI NDRV can select a mode independently of the VModes entry
		 * that created the host window.  Once its live PixMap is available,
		 * present that converted staging frame and skip the stale raw-mode
		 * interpretation below. */
		if (ns_ati_native_scanout_tick())
			return;
		// #328 Stage-B bridge (default-OFF; see ns_display_bridge_tick()
		// above): write the guest's real heap framebuffer into `the_buffer`
		// BEFORE the diff below, so update_display_static_bbox()'s existing
		// dirty-rect/present/VNC pipeline picks it up with no other change.
		// It must follow ATI detection: under native ATI, `the_buffer` is
		// guest-owned BAR0 and the diagnostic bridge must never write into it.
		ns_display_bridge_tick();
#endif
		const VIDEO_MODE &mode = drv->mode;
		if ((int)VIDEO_MODE_DEPTH >= VIDEO_DEPTH_8BIT)
			update_display_static_bbox(drv);
		else
			update_display_static(drv);
#ifdef SHEEPSHAVER
		sample_non_ati_console_frame_if_requested();
#endif
	}
}


/*
 *  Thread for screen refresh, input handling etc.
 */

static void VideoRefreshInit(void)
{
	// TODO: set up specialised 8bpp VideoRefresh handlers ?
	if (display_type == DISPLAY_SCREEN) {
#if ENABLE_VOSF && (REAL_ADDRESSING || DIRECT_ADDRESSING)
		if (use_vosf)
			video_refresh = video_refresh_dga_vosf;
		else
#endif
			video_refresh = video_refresh_dga;
	}
	else {
#ifdef ENABLE_VOSF
		if (use_vosf)
			video_refresh = video_refresh_window_vosf;
		else
#endif
			video_refresh = video_refresh_window_static;
	}
}

/* #428: did the main-thread pump actually RUN? Concluding "the pump does not help"
 * without checking this would confuse an ineffective pump with one that never fired
 * (the gate lives in check_spcflags(), whose call rate on the HEAVY JIT path is not
 * something to assume). Reported by NS_VIDEO_REFRESH_STAT. */
static uint64 vrstat_pump_calls = 0, vrstat_pumps = 0;
static uint64 vrstat_pump_gap_sum = 0, vrstat_pump_gap_max = 0;
static uint64 vrstat_pump_t0 = 0;

/* #428 residual: pump Cocoa's event queue from the MAIN (== emulation) thread.
 *
 * ROOT: on macOS only the main thread may harvest Cocoa events, and in SheepShaver
 * the main thread IS the emulation thread -- it sits inside guest code and never
 * returns to a run loop (see the threading note at the top of main_unix.cpp:49).
 * Our redraw thread's SDL_PollEvent drains SDL's queue promptly (measured: 98.8%
 * of polls within 2ms, handle_events() 1-2us) yet events still arrive ~3ms stale
 * with >100ms outliers, because they are stuck UPSTREAM in Cocoa.
 *
 * This is what the legacy SIGUSR2 handler used to do -- "We must fill in the events
 * queue in the same thread that did call SDL_SetVideoMode()" (main_unix.cpp). That
 * path is retired on the fidelity profile, so nothing pumps from the main thread
 * any more; the staleness looks like a regression from that retirement.
 *
 * Called from the CPU scheduling boundary, so it must be CHEAP. When explicitly
 * enabled, the callee's clock interval bounds SDL_PumpEvents without relying on an
 * assumed block/check ratio.
 *
 * #1148 measured a presentation-only NewWorld A/B: the known-good product prefs
 * reached hwm=9132 at 60s with VNC, while SDL3's default 1000 Hz main-thread pump
 * parked pre-WindowManager near hwm=4490; the same SDL arm with the pump disabled
 * reached hwm=18591. Keep the latency experiment opt-in until a rate or lifecycle
 * boundary is qualified without changing boot scheduling. NS_HOST_PUMP_HZ=N>0
 * enables it; absent, invalid, or zero stays off. */
/* Fast-path state for spcflags_needs_check() in ppc-cpu.cpp:
 * -1 = uninitialized (first check_spcflags call must run video_pump_host_events()
 *      so NS_HOST_PUMP_HZ is parsed and the one-time [HOST-PUMP] log is emitted);
 *  0 = disabled (default); 1 = armed. */
extern "C" int8_t g_video_host_pump_active = -1;

extern "C" void video_pump_host_events(void)
{
	static int32 pump_interval_us = -1;
	if (pump_interval_us < 0) {
		const char *e = getenv("NS_HOST_PUMP_HZ");
		long hz = 0;
		if (e && *e)
			hz = strtol(e, NULL, 0);
		if (hz <= 0) {
			pump_interval_us = 0;
			g_video_host_pump_active = 0;
			fprintf(stderr, "[HOST-PUMP] main-thread Cocoa pump disabled (default)\n");
		} else {
			if (hz > 10000) hz = 10000;
			pump_interval_us = (int32)(1000000L / hz);
			g_video_host_pump_active = 1;
			fprintf(stderr, "[HOST-PUMP] main-thread Cocoa pump every %dus (%ldHz)\n",
			        pump_interval_us, hz);
		}
	}
	if (pump_interval_us == 0)
		return;
	static uint64 last_pump = 0;
	const uint64 now = GetTicks_usec();
	vrstat_pump_calls++;                 /* gate reached us at all */
	if (now - last_pump < (uint64)pump_interval_us)
		return;
	if (last_pump) {
		const uint64 g = now - last_pump;
		vrstat_pump_gap_sum += g;
		if (g > vrstat_pump_gap_max) vrstat_pump_gap_max = g;
	}
	last_pump = now;
	vrstat_pumps++;
	if (SDLVideoMainLoopActive())
		return;
	SDL_PumpEvents();
}

const int VIDEO_REFRESH_HZ = 60;
const int VIDEO_REFRESH_DELAY = 1000000 / VIDEO_REFRESH_HZ;

/* NS_VIDEO_REFRESH_STAT (default-OFF, #428): where does the redraw loop's time
 * go, and is its period actually VIDEO_REFRESH_HZ?
 *
 * WHY: NS_INPUT_MOTION_TRACE measures host input events waiting ~15ms to be
 * dequeued, but input is dequeued only from this loop -- and uniformly-arriving
 * events sampled once per 16.67ms frame should average 8.33ms, not 15. That
 * factor of ~2 has to be explained before it can be optimised: either this loop
 * overruns its budget (so the real period is ~30ms) or the latency is upstream
 * of us in the Cocoa->SDL hop. Those need different fixes, so measure first. */
static bool vrstat_on = false;
static uint64 vrstat_iters = 0, vrstat_period_sum = 0, vrstat_period_max = 0;
static uint64 vrstat_events_sum = 0, vrstat_events_max = 0;
static uint64 vrstat_refresh_sum = 0, vrstat_refresh_max = 0;
static uint64 vrstat_last_entry = 0, vrstat_t0 = 0;
/* #428 tail: the largest gap between consecutive handle_events() calls. This is the
 * discriminator for the surviving ~122ms queue_us outliers -- if the poll gap also
 * reaches ~122ms then OUR dequeue thread stalled; if the gap stays ~1ms while
 * queue_us spikes, then Cocoa handed us an already-stale event and the residual is
 * upstream of this loop. Counted for every poll, frame-aligned or sub-frame. */
static uint64 vrstat_poll_last = 0, vrstat_poll_gap_max = 0, vrstat_polls = 0;
static uint64 vrstat_poll_gap_sum = 0, vrstat_poll_gap_hist[5];  /* <2ms <5 <17 <50 >=50 */
static uint64 vrstat_period_hist[6];   /* <8ms <17 <25 <34 <50 >=50 */

static inline void vrstat_note_poll(void)
{
	if (!vrstat_on)
		return;
	const uint64 now = GetTicks_usec();
	if (vrstat_poll_last) {
		const uint64 g = now - vrstat_poll_last;
		vrstat_polls++;
		vrstat_poll_gap_sum += g;
		if (g > vrstat_poll_gap_max) vrstat_poll_gap_max = g;
		const unsigned b = g < 2000 ? 0 : g < 5000 ? 1 : g < 17000 ? 2 : g < 50000 ? 3 : 4;
		vrstat_poll_gap_hist[b]++;
	}
	vrstat_poll_last = now;
}

static void vrstat_dump(void)
{
	if (!vrstat_on || !vrstat_iters)
		return;
	const uint64 now = GetTicks_usec();
	const double secs = vrstat_t0 ? (double)(now - vrstat_t0) / 1e6 : 0.0;
	fprintf(stderr, "[VREFRESH] iters=%llu over %.1fs => %.1fHz actual "
	        "(VIDEO_REFRESH_HZ=%d nominal)\n",
	        (unsigned long long)vrstat_iters, secs,
	        secs > 0 ? (double)vrstat_iters / secs : 0.0, VIDEO_REFRESH_HZ);
	fprintf(stderr, "[VREFRESH] period_us mean=%.0f max=%llu | "
	        "handle_events_us mean=%.0f max=%llu | video_refresh_us mean=%.0f max=%llu\n",
	        (double)vrstat_period_sum / (double)vrstat_iters,
	        (unsigned long long)vrstat_period_max,
	        (double)vrstat_events_sum / (double)vrstat_iters,
	        (unsigned long long)vrstat_events_max,
	        (double)vrstat_refresh_sum / (double)vrstat_iters,
	        (unsigned long long)vrstat_refresh_max);
	if (vrstat_polls)
		fprintf(stderr, "[VREFRESH] input polls=%llu gap_us mean=%.0f max=%llu | "
		        "gap_hist <2ms:%llu <5:%llu <17:%llu <50:%llu >=50:%llu\n",
		        (unsigned long long)vrstat_polls,
		        (double)vrstat_poll_gap_sum / (double)vrstat_polls,
		        (unsigned long long)vrstat_poll_gap_max,
		        (unsigned long long)vrstat_poll_gap_hist[0],
		        (unsigned long long)vrstat_poll_gap_hist[1],
		        (unsigned long long)vrstat_poll_gap_hist[2],
		        (unsigned long long)vrstat_poll_gap_hist[3],
		        (unsigned long long)vrstat_poll_gap_hist[4]);
	{
		const double psecs = vrstat_t0 ? (double)(GetTicks_usec() - vrstat_t0) / 1e6 : 0.0;
		fprintf(stderr, "[VREFRESH] host-pump gate_hits=%llu actual_pumps=%llu (%.0f/s) "
		        "gap_us mean=%.0f max=%llu\n",
		        (unsigned long long)vrstat_pump_calls, (unsigned long long)vrstat_pumps,
		        psecs > 0 ? (double)vrstat_pumps / psecs : 0.0,
		        vrstat_pumps > 1 ? (double)vrstat_pump_gap_sum / (double)(vrstat_pumps - 1) : 0.0,
		        (unsigned long long)vrstat_pump_gap_max);
	}
	fprintf(stderr, "[VREFRESH] period_hist <8ms:%llu <17:%llu <25:%llu <34:%llu "
	        "<50:%llu >=50:%llu\n",
	        (unsigned long long)vrstat_period_hist[0], (unsigned long long)vrstat_period_hist[1],
	        (unsigned long long)vrstat_period_hist[2], (unsigned long long)vrstat_period_hist[3],
	        (unsigned long long)vrstat_period_hist[4], (unsigned long long)vrstat_period_hist[5]);
}

static inline void do_video_refresh(void)
{
	static bool vrstat_init = false;
	if (!vrstat_init) {
		vrstat_init = true;
		const char *e = getenv("NS_VIDEO_REFRESH_STAT");
		vrstat_on = (e && e[0] && e[0] != '0');
		if (vrstat_on) {
			vrstat_t0 = GetTicks_usec();
			atexit(vrstat_dump);
			fprintf(stderr, "[VREFRESH] redraw-loop instrument ENABLED (diagnostic only)\n");
		}
	}
	uint64 vr_entry = 0;
	if (vrstat_on) {
		vr_entry = GetTicks_usec();
		if (vrstat_last_entry) {
			const uint64 p = vr_entry - vrstat_last_entry;
			vrstat_iters++;
			vrstat_period_sum += p;
			if (p > vrstat_period_max) vrstat_period_max = p;
			const unsigned b = p < 8000 ? 0 : p < 17000 ? 1 : p < 25000 ? 2 :
			                   p < 34000 ? 3 : p < 50000 ? 4 : 5;
			vrstat_period_hist[b]++;
		}
		vrstat_last_entry = vr_entry;
	}

	// Handle SDL events
	handle_events();
#ifdef SHEEPSHAVER
	publish_settled_resize();	// #632: act on a drag once it has stopped
	inject_test_resize();		// #632: headless test injection (NS_DYNAMIC_RESIZE_TEST)
#endif
	vrstat_note_poll();

	if (vrstat_on) {
		const uint64 t = GetTicks_usec();
		const uint64 d = t - vr_entry;
		vrstat_events_sum += d;
		if (d > vrstat_events_max) vrstat_events_max = d;
		vr_entry = t;                      // reuse as the video_refresh start stamp
	}

	// Update display
	video_refresh();
	schedule_refresh_present_for_redraw_tick();

	if (vrstat_on) {
		const uint64 d = GetTicks_usec() - vr_entry;
		vrstat_refresh_sum += d;
		if (d > vrstat_refresh_max) vrstat_refresh_max = d;
	}
	// Periodically update window title with JIT stats (~every 2s at 60 Hz).
	// SDL_SetWindowTitle must run on the main thread (Cocoa NSWindow constraint);
	// SDL_RunOnMainThread dispatches it safely from this redraw thread.
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	// When ignoresMouseEvents is YES on an idle guest, AppKit suppresses
	// SDL_EVENT_MOUSE_MOTION and present_sdl_video() is skipped; poll cursor
	// hit-testing on the main thread (~32 ms) so re-entering opaque guest UI
	// restores clickability immediately.
	if (s_seamless_enabled &&
	    !s_seamless_in_fullscreen.load(std::memory_order_acquire) &&
	    s_seamless_mouse_ignored.load(std::memory_order_acquire)) {
		static uint64_t s_last_seamless_hover_ms = 0;
		const uint64_t now_ms = SDL_GetTicks();
		if (now_ms - s_last_seamless_hover_ms >= 32) {
			s_last_seamless_hover_ms = now_ms;
			seamless_schedule_mouse_ignore_poll_on_main();
		}
	}
#endif
#ifdef SHEEPSHAVER
	{
		static uint64_t s_last_cpu_sample_ms = 0;
		const uint64_t now_ms = SDL_GetTicks();
		if (now_ms - s_last_cpu_sample_ms >= 1000) {
			s_last_cpu_sample_ms = now_ms;
#ifdef SDL_PLATFORM_MACOS
			const int cpu_pct = ns_sample_process_cpu_percent();
			if (native_sdl3_chrome_enabled()) {
				SDL_RunOnMainThread([](void *userdata) {
					ns_macosx_chrome_set_cpu_percent((int)(intptr_t)userdata);
				}, (void *)(intptr_t)cpu_pct, false);
			}
#else
			(void)ns_sample_process_cpu_percent();
#endif
		}
	}
#endif
#if defined(SHEEPSHAVER) && defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (!console_managed()) {
		static int title_counter = 0;
		if (++title_counter >= 120) {
			title_counter = 0;
			int blocks = 0;
			size_t cache_used = 0, cache_total = 0;
			ppc_jit_aarch64_get_stats(&blocks, NULL, &cache_used, &cache_total);
			if (cache_total > 0) {
				// Kept short on purpose: the launcher's title (`slot N · #issue · label ·
				// branch`) is what identifies the run, and macOS truncates a long title from
				// the end — the absolute KB figures cost ~25 characters of it and add little
				// the percentage does not already say.
				static char title_buf[128];
				snprintf(title_buf, sizeof(title_buf), " — JIT %d blk · cache %d%%",
				         blocks, (int)(cache_used * 100 / cache_total));
				SDL_RunOnMainThread([](void *userdata) {
					set_window_name((const char *)userdata);
				}, title_buf, false);
			}
		}
	}
#endif

	// Runtime control: poll runtime_control every ~5s (~300 ticks at 60 Hz) for edge_release.
	// WHY: edge_release remains file-polled per #430 (and SheepShaver/docs/USER-HANDBOOK.md)
	// so a running workload can disable edge release without a restart or an RPC client.
	// input_lockout, frameskip, and mouse_grab moved to instant C2.0 RPC in
	// SheepShaver/src/Unix/main_unix.cpp, so their file-polling branches are retired; this
	// keeps only edge_release file-polled and does not affect the C2.0 RPC handlers above.
	{
		static int control_counter = 0;
		if (++control_counter >= 300) { // ~5s at 60 Hz
			control_counter = 0;
			// The control file lives in the process working directory (e.g. .sheepvm bundle).
			// Format: one "key value" per line.
			FILE *cf = fopen("runtime_control", "r");
			if (cf) {
				char line[256];
				while (fgets(line, sizeof line, cf)) {
					char key[64], val[64];
					if (sscanf(line, "%63s %63s", key, val) == 2) {
						if (!strcmp(key, "edge_release")) {
							// #430 requires a runtime toggle: a workload that
							// wants the pointer to stay put (a game) must be
							// able to turn the gesture off without a restart.
							bool want = (val[0] == '1' || !strcmp(val, "true"));
							edge_release_lock_acquire();
							const bool changed = (want != edge_release.is_enabled());
							if (changed) {
								edge_release.configure(want,
								    std::max(0, std::min(PrefsFindInt32("mouseedgedwell"), 5000)),
								    std::max(1, std::min(PrefsFindInt32("mouseedgepush"), 10000)),
								    kEdgeAll);
							}
							edge_release_lock_release();
							if (changed)
								fprintf(stderr, "[input] edge release toggled %s\n",
								        want ? "ON" : "off");
						}
					}
				}
				fclose(cf);
			}
		}
	}

	// Set new palette if it was changed
	handle_palette_changes();
}

// This function is called on non-threaded platforms from a timer interrupt
void VideoRefresh(void)
{
	// We need to check redraw_thread_active to inhibit refreshed during
	// mode changes on non-threaded platforms
	if (!redraw_thread_active)
		return;

	// Process pending events and update display
	do_video_refresh();
}


#ifndef USE_CPU_EMUL_SERVICES
// Sub-frame input polling (#428) avoids the ~15ms phase lock between Cocoa's
// 60 Hz display vsync mouse delivery and our 60 Hz redraw loop. When the native
// window is hidden, the SDL video driver is headless (dummy/offscreen), or host
// input is locked out (NS_INPUT_LOCKOUT), no physical host window mouse events
// can arrive, so sleeping straight to the next 60 Hz frame deadline removes
// ~940 idle wakeups/s while keeping 60 Hz scanout, VNC, and E2E SHM intact.
static bool redraw_subframe_poll_active(void)
{
	return s_native_window_visible.load(std::memory_order_acquire) &&
	       !s_sdl_video_driver_headless.load(std::memory_order_acquire) &&
	       !ns_input_lockout_enabled();
}

static int redraw_func(void *arg)
{
	uint64 start = GetTicks_usec();
	int64 ticks = 0;
	uint64 next = start + VIDEO_REFRESH_DELAY;

	// NS_INPUT_POLL_HZ (#428): how often host input is DEQUEUED, decoupled from the
	// frame rate. Default 1000Hz; 0 restores the pre-#428 once-per-frame behaviour.
	//
	// WHY: input used to be dequeued only from do_video_refresh(), i.e. once per
	// rendered frame. MEASURED, captured-mouse drag on a live NewWorld Finder:
	// events were ~14.9ms old when dequeued (NS_INPUT_MOTION_TRACE queue_us), which
	// is ~0.9 of a full 16.67ms frame -- NOT the ~8.3ms half-period you would get
	// from random arrivals. That means arrivals are phase-correlated with our sample
	// point and land just after it: Cocoa delivers mouse events on the display's own
	// 60Hz vsync, our redraw loop also runs at 60Hz, and the two lock at an unlucky
	// fixed offset (which is why ~15ms reproduced identically run after run).
	//
	// The loop itself was healthy -- NS_VIDEO_REFRESH_STAT measured 60.0Hz actual,
	// handle_events() at 1us mean, video_refresh() at 193us mean -- so the cost was
	// never the work, only the WAITING. Polling sub-frame removes the phase
	// dependence entirely; at 1us per call the extra polls are free.
	static const int32 input_poll_delay = []() -> int32 {
		const char *e = getenv("NS_INPUT_POLL_HZ");
		long hz = 1000;
		if (e && *e)
			hz = strtol(e, NULL, 0);
		if (hz <= 0) {
			fprintf(stderr, "[INPUT-POLL] once-per-frame (pre-#428 legacy)\n");
			return 0;
		}
		if (hz > 10000) hz = 10000;
		const int32 d = (int32)(1000000L / hz);
		fprintf(stderr, "[INPUT-POLL] dequeue every %dus (%ldHz), decoupled from the "
		        "%dHz frame\n", d, hz, VIDEO_REFRESH_HZ);
		return d;
	}();

#ifdef SHEEPSHAVER
	bool prev_sleeping = false;
#endif
	while (!redraw_thread_cancel) {
#ifdef SHEEPSHAVER
		const bool now_sleeping = ns_vm_sleep_is_active();
		if (now_sleeping != prev_sleeping) {
			prev_sleeping = now_sleeping;
			if (sdl_update_video_mutex) {
				SDL_LockMutex(sdl_update_video_mutex);
				if (host_surface != NULL && host_surface->w > 0 && host_surface->h > 0) {
					sdl_update_video_rect.x = 0;
					sdl_update_video_rect.y = 0;
					sdl_update_video_rect.w = host_surface->w;
					sdl_update_video_rect.h = host_surface->h;
				}
				SDL_UnlockMutex(sdl_update_video_mutex);
			}
			schedule_refresh_present();
			if (now_sleeping) {
				s_sleep_swallow_scancode.store(0, std::memory_order_release);
				s_sleep_swallow_mouse_button.store(0, std::memory_order_release);
			}
		}
		if (now_sleeping) {
			handle_events();
			ns_vm_sleep_wait_if_active_ms(200u);
			next = GetTicks_usec();
			continue;
		}
#endif

		// Wait
		next += VIDEO_REFRESH_DELAY;
		if (input_poll_delay > 0 && redraw_subframe_poll_active()) {
			// Sleep to the frame deadline in input-poll slices, draining host input
			// after each one. Only the WAIT is subdivided; the frame still presents
			// once per VIDEO_REFRESH_DELAY below.
			for (;;) {
				if (redraw_thread_cancel)
					break;
				const int64 remaining = int64(next) - int64(GetTicks_usec());
				if (remaining <= 0)
					break;
				Delay_usec(uint32(remaining < input_poll_delay ? remaining
				                                              : input_poll_delay));
				if (redraw_thread_cancel)
					break;
				// A paused iteration still waits for its frame deadline. Once
				// the pause is acknowledged, neither this poll nor the frame
				// path may consume input until the caller resumes redraw.
				if (!thread_stop_req.load(std::memory_order_acquire)) {
					handle_events();
					vrstat_note_poll();
				}
			}
			if (int64(next) - int64(GetTicks_usec()) < -VIDEO_REFRESH_DELAY)
				next = GetTicks_usec();
		} else {
			int32 delay = int32(next - GetTicks_usec());
			if (delay > 0)
				Delay_usec(delay);
			else if (delay < -VIDEO_REFRESH_DELAY)
				next = GetTicks_usec();
		}
		if (redraw_thread_cancel)
			break;
		ticks++;

		// Pause if requested (during video mode switches)
		if (thread_stop_req) {
			thread_stop_ack = true;
			continue;
		}

		// Process pending events and update display
		do_video_refresh();
	}

#if DEBUG
	uint64 end = GetTicks_usec();
	D(bug("%lld refreshes in %lld usec = %f refreshes/sec\n", ticks, end - start, ticks * 1000000.0 / (end - start)));
#endif
	return 0;
}
#endif


/*
 *  Record dirty area from NQD
 */

#ifdef SHEEPSHAVER
void video_set_dirty_area(int x, int y, int w, int h)
{
#ifdef ENABLE_VOSF
	if (!drv)
		return;
	const VIDEO_MODE &mode = drv->mode;
	const unsigned screen_width = VIDEO_MODE_X;
	const unsigned screen_height = VIDEO_MODE_Y;
	const unsigned bytes_per_row = VIDEO_MODE_ROW_BYTES;

	if (use_vosf) {
		vosf_set_dirty_area(x, y, w, h, screen_width, screen_height, bytes_per_row);
		return;
	}
#endif

	// XXX handle dirty bounding boxes for non-VOSF modes
}
#endif

// Same-PID Restart (#3360): pause the 60 Hz redraw thread before guest RAM
// wipe, clear Gen-1 ATI native scanout / cursor-scaling state and restore
// drv->s to VIDEO_MODE_X x VIDEO_MODE_Y if s_follow_guest resized it, then
// resume redraw_thread after machine reset completes.
extern "C" void VideoPlatformPauseForRestart(void)
{
#ifndef USE_CPU_EMUL_SERVICES
	if (redraw_thread_active && !redraw_thread_cancel && !s_restart_redraw_paused) {
		thread_stop_ack.store(false, std::memory_order_release);
		thread_stop_req.store(true, std::memory_order_release);
		while (!thread_stop_ack.load(std::memory_order_acquire) && !redraw_thread_cancel)
			Delay_usec(1000);
		s_restart_redraw_paused = true;
	}
#endif
}

extern "C" void VideoPlatformResetForRestart(void)
{
	s_ati_guest_width.store(0, std::memory_order_release);
	s_ati_guest_height.store(0, std::memory_order_release);
	s_ati_host_width.store(0, std::memory_order_release);
	s_ati_host_height.store(0, std::memory_order_release);

	// Zero the refreshed-mode diff buffer while redraw_thread is paused so
	// Gen-2 pre-ATI update_display_static_bbox() repaints cleanly against the
	// freshly restored surface instead of skipping tiles matching Gen-1 bytes.
	if (the_buffer_copy && the_buffer_size)
		memset(the_buffer_copy, 0, the_buffer_size);

	// Prepare any replacement surface before acquiring sdl_update_video_mutex,
	// then update scanout/cursor state and surface pointers atomically relative
	// to present_sdl_video() on the renderer thread.
	SDL_Surface *restored = NULL;
	int mode_w = 0, mode_h = 0;
	if (drv && drv->s && drv->s == guest_surface && drv->s == host_surface) {
		const VIDEO_MODE &mode = drv->mode;
		mode_w = (int)VIDEO_MODE_X;
		mode_h = (int)VIDEO_MODE_Y;
		if (mode_w > 0 && mode_h > 0 && (drv->s->w != mode_w || drv->s->h != mode_h))
			restored = SDL_CreateSurface(mode_w, mode_h, drv->s->format);
	}

	if (sdl_palette_lock)
		LOCK_PALETTE;
	s_last_gamma_valid = false;
	memset(last_gamma_red, 0, sizeof(last_gamma_red));
	memset(last_gamma_green, 0, sizeof(last_gamma_green));
	memset(last_gamma_blue, 0, sizeof(last_gamma_blue));
	sdl3_gamma_lut_init_identity(&s_gamma_lut);
	if (sdl_palette_lock)
		UNLOCK_PALETTE;

	if (sdl_update_video_mutex)
		SDL_LockMutex(sdl_update_video_mutex);
	s_last_presented_gamma_gen = 0;
#ifdef SHEEPSHAVER
	NSDisplayFullscreenSyncReset(&s_fullscreen_mode_sync);
#endif
#if defined(SDL_PLATFORM_MACOS) && defined(SHEEPSHAVER)
	s_seamless_mask.clear();
	s_seamless_collect_buf.clear();
	s_seamless_last_version = 0;
	s_seamless_last_ok = false;
	s_seamless_mask_w = 0;
	s_seamless_mask_h = 0;
#endif
	s_ati_restored_scanout.store(false, std::memory_order_release);
	s_ati_native_scanout_reset_requested.store(true, std::memory_order_release);
	s_ati_native_scanout_active = false;
	if (console_frame_enabled())
		invalidate_console_frame();
	last_cursor_visible = false;
	if (restored && drv && drv->s && drv->s == guest_surface && drv->s == host_surface) {
		s_ati_retired_surfaces.push_back(drv->s);
		drv->s = guest_surface = host_surface = restored;
		restored = NULL;
		sdl_update_video_rect.x = 0;
		sdl_update_video_rect.y = 0;
		sdl_update_video_rect.w = mode_w;
		sdl_update_video_rect.h = mode_h;
		s_ati_texture_resync_needed = true;
	}
	if (sdl_update_video_mutex)
		SDL_UnlockMutex(sdl_update_video_mutex);
	if (restored)
		SDL_DestroySurface(restored);
}

extern "C" void VideoPlatformResumeAfterRestart(void)
{
#ifndef USE_CPU_EMUL_SERVICES
	if (s_restart_redraw_paused) {
		thread_stop_req.store(false, std::memory_order_release);
		s_restart_redraw_paused = false;
	}
#endif
}

// SDL3 may need similar main-thread event pump for KMSDRM
// For now, SDL3's event handling should work from any thread
void SDL_PumpEventsFromMainThread(void) {
	// SDL3's event system may have better threading support
	// If needed, implement similar to video_sdl2.cpp
}

#endif	// ends: SDL version check
