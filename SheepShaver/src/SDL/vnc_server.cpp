#include "sysdeps.h"

#include "vnc_server.h"
#include <atomic>
#include <mutex>
#include "ns_input_phase_transport.h"
extern std::atomic<bool> video_mode_changing;
#include "prefs.h"
#include "adb.h"
#include "main.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <cstring>

#if SDL_VERSION_ATLEAST(2, 0, 0)

#ifdef HAVE_LIBVNCSERVER
extern "C" {
#include <rfb/rfb.h>
#include <rfb/keysym.h>
}
#include "vnc_event_scheduler.h"
#endif

#if SDL_VERSION_ATLEAST(3, 0, 0)
// --- SDL3 compatibility shims for the SDL2-era VNC code below ---
// The libvncserver pixel-push + SDL event-injection code was written against SDL2. SDL3 renamed the
// key-modifier and condition-variable symbols and changed the event structs / pixel-format access.
// SDL3's <SDL3/SDL_oldnames.h> defines these old names as deliberate ERROR tokens (e.g.
// KMOD_NONE -> KMOD_NONE_renamed_SDL_KMOD_NONE) to force migration. We #undef each, then #define a
// working alias to the SDL3 name — keeping this SDL2-era file unforked. (The struct/format
// differences SDL3 introduced are handled by the `#if SDL_VERSION_ATLEAST(3,0,0)` blocks below.)
#undef KMOD_NONE
#define KMOD_NONE            SDL_KMOD_NONE
#undef KMOD_SHIFT
#define KMOD_SHIFT           SDL_KMOD_SHIFT
#undef KMOD_CTRL
#define KMOD_CTRL            SDL_KMOD_CTRL
#undef KMOD_ALT
#define KMOD_ALT             SDL_KMOD_ALT
#undef KMOD_GUI
#define KMOD_GUI             SDL_KMOD_GUI
#undef SDL_mutex
#define SDL_mutex            SDL_Mutex
#undef SDL_cond
#define SDL_cond             SDL_Condition
#undef SDL_CreateCond
#define SDL_CreateCond       SDL_CreateCondition
#undef SDL_DestroyCond
#define SDL_DestroyCond      SDL_DestroyCondition
#undef SDL_CondSignal
#define SDL_CondSignal       SDL_SignalCondition
#undef SDL_CondWaitTimeout
#define SDL_CondWaitTimeout  SDL_WaitConditionTimeout
#endif

namespace {

static bool vnc_enabled = false;
static int vnc_port = 5900;
static bool vnc_warned_unavailable = false;

#ifdef HAVE_LIBVNCSERVER
static rfbScreenInfoPtr vnc_server = NULL;
static SDL_Keymod vnc_mod_state = KMOD_NONE;
#if SDL_VERSION_ATLEAST(3, 0, 0)
static std::mutex ns_phase_mutex;
static ns_input_phase::Transport ns_phase_transport;
static Uint32 ns_phase_event=0;
static char ns_phase_run[33]{};
static uint64_t ns_phase_next_client=0;
struct NSPhaseClient { rfbClientPtr ptr; uint64_t id; };
static NSPhaseClient ns_phase_clients[32]{};
static uint64_t ns_phase_client(rfbClientPtr cl) {
    for (auto &c:ns_phase_clients) if (c.ptr==cl) return c.id;
    for (auto &c:ns_phase_clients) if (!c.id) {
        c={cl,++ns_phase_next_client}; return c.id;
    }
    ns_phase_transport.fail("client-cap"); return 0;
}
static void ns_phase_cut(char *text,int length,rfbClientPtr cl) {
    if (!NSInputPhaseEnabled()) return;
    SDL_Event event{};
    {
        std::lock_guard<std::mutex> lock(ns_phase_mutex);
        ns_input_phase::Control control{};
        if (!ns_input_phase::parse(text,(unsigned)length,ns_phase_run,control)) {
            ns_phase_transport.fail("invalid-control-nonce"); return;
        }
        if (control.kind==ns_input_phase::begin && vnc_mod_state!=KMOD_NONE)
            ns_phase_transport.fail("held-source-modifier");
        auto *record=ns_phase_transport.append(control.kind,ns_phase_client(cl),
                                              control.tx,0,false,control.endpoint);
        if (!record) return;
        event.type=ns_phase_event; event.user.data1=record;
    }
    // Reserve the immutable record before publication, but never hold the phase
    // mutex across SDL: a concurrent local event watcher owns SDL's dispatch
    // lock while taking this mutex. Holding both in reverse order deadlocks.
    // The single VNC source owner preserves stream order; the consumer takes
    // this mutex to see the complete reservation, which is never overwritten.
    // Foreign generation after reservation still sees source/consumer activity
    // and latches refusal. Unlocking does not certify foreign-input exclusion.
    // SDL3 false includes filtering and queue failure, so no boundary was queued.
    // A successful marker may already be consumed when SDL_PushEvent returns.
    if (!event.type || !SDL_PushEvent(&event)) {
        std::lock_guard<std::mutex> lock(ns_phase_mutex);
        ns_phase_transport.fail("marker-push"); // Preserve any earlier refusal.
    }
}
static void ns_phase_source_key(rfbClientPtr cl,bool down,SDL_Keycode key) {
    if (!NSInputPhaseEnabled()) return;
    std::lock_guard<std::mutex> lock(ns_phase_mutex);
    ns_phase_transport.append(ns_input_phase::key,ns_phase_client(cl),0,(uint32_t)key,down);
    if (key==SDLK_UNKNOWN) ns_phase_transport.fail("unknown-source-key");
}
static void ns_phase_push_failed(const char *reason) {
    if (!NSInputPhaseEnabled()) return;
    std::lock_guard<std::mutex> lock(ns_phase_mutex); ns_phase_transport.fail(reason);
}
#endif

static std::vector<uint8_t> vnc_framebuffer;
static int vnc_width = 0;
static int vnc_height = 0;
static int vnc_pointer_x = 0;
static int vnc_pointer_y = 0;
static int vnc_pointer_buttons = 0;
// noVNC deliberately rewrites macOS Command/Option keysyms for a conventional
// Unix remote desktop (Command -> Alt/Super, Option -> Mode_switch/ISO_Level3).
// SiliconSheep's remote is another Mac, so restore the physical Mac modifier
// meaning at its owned RFB boundary. Generic/standalone VNC clients retain the
// historical X11 mapping because they do not set the Console ownership marker.
static bool vnc_siliconsheep_macos_modifiers = false;
/* I1 mouse-position fix (2026-07-23): the window this VNC-synthetic input events belong
 * to. handle_events()'s SDL_EVENT_MOUSE_MOTION case (video_sdl3.cpp) calls
 * SDL_ConvertEventToRenderCoordinates() on ungrabbed motion to map WINDOW-pixel coords
 * (the 800x600 VNC framebuffer/window) into the guest's LOGICAL render coords (e.g.
 * 640x480, letterboxed via SDL_SetRenderLogicalPresentation — see adapt_to_video_mode()).
 * That conversion needs event.motion.windowID to look up the right window/renderer; a
 * synthetic event built from scratch (memset to 0) always had windowID=0, so the lookup
 * failed and the conversion silently no-op'd -- every VNC pointer motion delivered RAW
 * 800x600 canvas coordinates straight into ADBMouseMoved, which the guest (640x480)
 * couldn't use correctly, so the cursor never visibly tracked (I0 finding, #328/I1:
 * clicks/keys land via the legacy adb.cpp HLE path -- confirmed by [CUDA] packets=0 the
 * whole run -- but position was stuck). Set via VNCServerSetWindow() once at VideoInit. */
#if SDL_VERSION_ATLEAST(3, 0, 0)
static SDL_WindowID vnc_window_id = 0;
#else
// SDL2 stores the same event/window identifier in Uint32; SDL_WindowID is an
// SDL3-only spelling, so using it unconditionally breaks the supported SDL2 build.
static Uint32 vnc_window_id = 0;
#endif

// --- Background thread state ---
// Lock order: vnc_reconfig_mutex -> vnc_lifecycle_mutex -> vnc_server_mutex -> vnc_mutex.
// vnc_lifecycle_mutex is persistent (never destroyed across vnc_shutdown_server)
// and guards vnc_server publication/nullification for concurrent cursor calls.
// vnc_shutdown_server() snaps vnc_server = NULL and unlocks vnc_lifecycle_mutex
// before SDL_WaitThread() so vnc_thread_func cannot deadlock on lifecycle/server locks.
static std::recursive_mutex vnc_reconfig_mutex;
static std::mutex vnc_lifecycle_mutex;
struct VNCWorkerState {
	rfbScreenInfoPtr server;
	SDL_mutex *mutex;
	SDL_mutex *server_mutex;
	SDL_cond *cond;
};
static VNCWorkerState *vnc_worker_ctx = NULL;
static SDL_Thread *vnc_thread = NULL;
static SDL_mutex *vnc_mutex = NULL;		// Protects pending_* fields
/* #2660: held by the worker around every libvncserver call that reads the
 * framebuffer or client list (mark-modified + the event/send batch), and by
 * vnc_resize_in_place() while it swaps buffers. Lock order: vnc_server_mutex
 * before vnc_mutex; the worker never holds vnc_mutex while taking this one. */
static SDL_mutex *vnc_server_mutex = NULL;
/* Bumped by every in-place resize; lets the worker discard a dirty rectangle
 * captured against the previous geometry (the resize already queued a full
 * repaint). */
static uint64_t vnc_resize_generation = 0;
static SDL_cond *vnc_cond = NULL;		// Signals new frame to VNC thread
static std::atomic<bool> vnc_thread_quit(false);

// Double-buffered surface snapshot for the VNC thread
static std::vector<uint8_t> vnc_snapshot;		// Raw pixel copy of host_surface
static int vnc_snapshot_pitch = 0;
static int vnc_snapshot_bpp = 0;
static Uint32 vnc_snapshot_rmask = 0;
static Uint32 vnc_snapshot_gmask = 0;
static Uint32 vnc_snapshot_bmask = 0;
static VNCSourceByteOrder vnc_snapshot_source_byte_order = VNC_SOURCE_SURFACE_MASKS;
static SDL_Rect vnc_pending_generation_rect = {0, 0, 0, 0};

static uint32_t vnc_ledger_mask_component(uint32_t raw, uint32_t mask)
{
	if (!mask) return 0;
	const unsigned shift = (unsigned)__builtin_ctz(mask);
	const uint32_t value = (raw & mask) >> shift;
	const uint32_t maximum = mask >> shift;
	return maximum ? (value * 255u + maximum / 2u) / maximum : 0u;
}

static void vnc_ati_watch_snapshot_stage(uint64_t generation,
	const SDL_Rect &valid_rect, int bpp, int pitch, uint32_t rmask,
	uint32_t gmask, uint32_t bmask, VNCSourceByteOrder byte_order)
{
	uint32_t raw[4] = {}, decoded[4] = {}, valid = 0;
	/* The native ATI path hands VNC genuine SDL surface words. Reject the
	 * pre-takeover guest-word contract instead of silently decoding it with the
	 * wrong byte order and manufacturing a cross-stage mismatch. */
	if (bpp != 4 || byte_order != VNC_SOURCE_SURFACE_MASKS) {
		NSATIWatchManifestStage(generation, "vnc-snapshot", 0, raw, decoded);
		return;
	}
	for (unsigned i = 0; i < 4; ++i) {
		int x, y;
		if (!NSATIWatchManifestPoint(i, &x, &y) ||
		    x < valid_rect.x || y < valid_rect.y ||
		    x >= valid_rect.x + valid_rect.w || y >= valid_rect.y + valid_rect.h)
			continue;
		memcpy(&raw[i], vnc_snapshot.data() + y * pitch + x * bpp, 4);
		decoded[i] = (vnc_ledger_mask_component(raw[i], rmask) << 16) |
		    (vnc_ledger_mask_component(raw[i], gmask) << 8) |
		    vnc_ledger_mask_component(raw[i], bmask);
		valid |= 1u << i;
	}
	NSATIWatchManifestStage(generation, "vnc-snapshot", valid, raw, decoded);
}

static void vnc_ati_watch_framebuffer_stage(uint64_t generation,
	const SDL_Rect &valid_rect)
{
	uint32_t raw[4] = {}, decoded[4] = {}, valid = 0;
	for (unsigned i = 0; i < 4; ++i) {
		int x, y;
		if (!NSATIWatchManifestPoint(i, &x, &y) ||
		    x < valid_rect.x || y < valid_rect.y ||
		    x >= valid_rect.x + valid_rect.w || y >= valid_rect.y + valid_rect.h)
			continue;
		const uint8_t *p = vnc_framebuffer.data() + ((size_t)y * vnc_width + x) * 4u;
		raw[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		    ((uint32_t)p[2] << 8) | p[3];
		decoded[i] = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
		valid |= 1u << i;
	}
	NSATIWatchManifestStage(generation, "vnc-framebuffer", valid, raw, decoded);
}
static SDL_Rect vnc_pending_rect = {0, 0, 0, 0};
static bool vnc_pending_frame = false;
static uint64_t vnc_pending_refresh_generation = 0;
static uint64_t vnc_published_refresh_generation = 0;
// Set when the server is (re)created, so the next update repaints everything rather than only
// the caller's dirty rect. See vnc_ensure_server for why nothing else would.
static bool vnc_full_update_pending = false;

/*
 * Rage128Ps visible-frame receipt
 *
 * A screenshot timestamp cannot identify which asynchronous scanout generation
 * LibVNCServer actually returned. Under the default-off lifecycle gate the
 * diagnostic client therefore arms a nonce with ClientCutText immediately before
 * its non-incremental update request. RFB preserves that byte-stream ordering.
 * The hooks below bind the nonce to the exact generation and RGB bytes present at
 * displayHook, then publish a receipt only after displayFinishedHook. In plain
 * terms, a PNG is evidence only when both ends agree which frame it contains.
 */
#define VNC_FRAME_RECEIPT_SLOTS 32
#define VNC_FRAME_CLIENT_SLOTS 8

struct VNCFrameClientState {
	rfbClientPtr client;
	bool pending, request_active, display_seen, counter_snapshot;
	bool exit_shell_snapshot;
	bool mixedmode_resume_snapshot;
	bool lifecycle_lookup;
	char capture_nonce[17];
	uint64_t request_ordinal, refresh_generation, rgb_hash;
	int width, height;
	NSATIFrameLifecycleRecord lifecycle;
	NSATIRage128PsCounterSnapshot counters;
	NSM18ExitToShellTraceSnapshot exit_shell;
	NSM18MixedModeResumeSnapshot mixedmode_resume;
};

struct VNCFrameReceiptSlot {
	bool valid;
	char capture_nonce[17];
	char path[PATH_MAX];
};

static bool vnc_frame_lifecycle_initialized = false;
static bool vnc_frame_lifecycle_enabled = false;
static char vnc_frame_run_nonce[17] = {};
static char vnc_frame_receipt_dir[PATH_MAX] = {};
static int vnc_frame_receipt_dir_fd = -1;
static VNCFrameClientState vnc_frame_clients[VNC_FRAME_CLIENT_SLOTS] = {};
static VNCFrameReceiptSlot vnc_frame_receipts[VNC_FRAME_RECEIPT_SLOTS] = {};
static uint64_t vnc_frame_requests = 0, vnc_frame_displays = 0;
static uint64_t vnc_frame_finished = 0, vnc_frame_receipt_total = 0;
static uint64_t vnc_frame_pending_overwrite = 0, vnc_frame_duplicate_nonce = 0;
static uint64_t vnc_frame_cut_seen = 0, vnc_frame_cut_accepted = 0;
static uint64_t vnc_frame_request_hook_seen = 0;
static uint64_t vnc_frame_request_shape_accepted = 0;
static uint64_t vnc_frame_bad_control = 0, vnc_frame_bad_request = 0;
static uint64_t vnc_frame_send_failed = 0;
static uint64_t vnc_frame_storage_overwritten = 0, vnc_frame_storage_failed = 0;
static uint64_t vnc_frame_lookup_status[4] = {};

static bool vnc_frame_hex_nonce(const char *text)
{
	if (!text || strlen(text) != 16)
		return false;
	for (unsigned i = 0; i < 16; ++i)
		if (!isxdigit((unsigned char)text[i]) ||
		    (text[i] >= 'A' && text[i] <= 'F'))
			return false;
	return true;
}

static void vnc_frame_lifecycle_report()
{
	if (!vnc_frame_lifecycle_enabled)
		return;
	fprintf(stderr,
	        "[RAGE128PS-FRAME-RFB] requests=%llu display=%llu finished=%llu "
	        "receipts=%llu cut=%llu/%llu request-hook=%llu shape=%llu/%llu "
	        "pending-overwrite=%llu duplicate=%llu bad-control=%llu "
	        "send-failed=%llu storage-overwritten=%llu storage-failed=%llu "
	        "lookup=%llu/%llu/%llu/%llu\n",
	        (unsigned long long)vnc_frame_requests,
	        (unsigned long long)vnc_frame_displays,
	        (unsigned long long)vnc_frame_finished,
	        (unsigned long long)vnc_frame_receipt_total,
	        (unsigned long long)vnc_frame_cut_accepted,
	        (unsigned long long)vnc_frame_cut_seen,
	        (unsigned long long)vnc_frame_request_hook_seen,
	        (unsigned long long)vnc_frame_request_shape_accepted,
	        (unsigned long long)vnc_frame_bad_request,
	        (unsigned long long)vnc_frame_pending_overwrite,
	        (unsigned long long)vnc_frame_duplicate_nonce,
	        (unsigned long long)vnc_frame_bad_control,
	        (unsigned long long)vnc_frame_send_failed,
	        (unsigned long long)vnc_frame_storage_overwritten,
	        (unsigned long long)vnc_frame_storage_failed,
	        (unsigned long long)vnc_frame_lookup_status[0],
	        (unsigned long long)vnc_frame_lookup_status[1],
	        (unsigned long long)vnc_frame_lookup_status[2],
	        (unsigned long long)vnc_frame_lookup_status[3]);
}

static void vnc_frame_lifecycle_init()
{
	if (vnc_frame_lifecycle_initialized)
		return;
	vnc_frame_lifecycle_initialized = true;
	const char *gate = getenv("NS_M18_RAGE128PS_FRAME_LIFECYCLE");
	if (!gate || !gate[0] || gate[0] == '0')
		return;
	const char *dir = getenv("NS_M18_RAGE128PS_FRAME_RECEIPT_DIR");
	const char *run = getenv("NS_M18_RAGE128PS_FRAME_RUN_NONCE");
	if (!dir || dir[0] != '/' || strlen(dir) >= sizeof(vnc_frame_receipt_dir) ||
	    !vnc_frame_hex_nonce(run)) {
		fprintf(stderr, "[RAGE128PS-FRAME-RFB] disabled: invalid receipt directory/run nonce\n");
		return;
	}
	vnc_frame_receipt_dir_fd = open(dir,
	    O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	struct stat directory_stat = {};
	if (vnc_frame_receipt_dir_fd < 0 ||
	    fstat(vnc_frame_receipt_dir_fd, &directory_stat) != 0 ||
	    !S_ISDIR(directory_stat.st_mode) ||
	    directory_stat.st_uid != geteuid() ||
	    (directory_stat.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
		if (vnc_frame_receipt_dir_fd >= 0)
			close(vnc_frame_receipt_dir_fd);
		vnc_frame_receipt_dir_fd = -1;
		fprintf(stderr, "[RAGE128PS-FRAME-RFB] disabled: unsafe receipt directory\n");
		return;
	}
	strcpy(vnc_frame_receipt_dir, dir);
	strcpy(vnc_frame_run_nonce, run);
	vnc_frame_lifecycle_enabled = true;
	atexit(vnc_frame_lifecycle_report);
}

static VNCFrameClientState *vnc_frame_client(rfbClientPtr cl)
{
	for (unsigned i = 0; i < VNC_FRAME_CLIENT_SLOTS; ++i)
		if (vnc_frame_clients[i].client == cl)
			return &vnc_frame_clients[i];
	return NULL;
}

static bool vnc_frame_nonce_retained(const char *nonce)
{
	for (unsigned i = 0; i < VNC_FRAME_RECEIPT_SLOTS; ++i)
		if (vnc_frame_receipts[i].valid &&
		    strcmp(vnc_frame_receipts[i].capture_nonce, nonce) == 0)
			return true;
	for (unsigned i = 0; i < VNC_FRAME_CLIENT_SLOTS; ++i)
		if (vnc_frame_clients[i].client &&
		    (vnc_frame_clients[i].pending || vnc_frame_clients[i].request_active) &&
		    strcmp(vnc_frame_clients[i].capture_nonce, nonce) == 0)
			return true;
	return false;
}

static uint64_t vnc_frame_rgb_hash()
{
	/* Canonical receipt hash: FNV-1a64 over big-endian width/height then
	 * row-major RGB bytes. Alpha and cursor pseudo-encoding are deliberately
	 * excluded so Pillow's decoded RGB image can reproduce it exactly. */
	uint64_t hash = UINT64_C(14695981039346656037);
	auto add = [&hash](uint8_t value) {
		hash ^= value;
		hash *= UINT64_C(1099511628211);
	};
	for (int shift = 24; shift >= 0; shift -= 8)
		add((uint8_t)((uint32_t)vnc_width >> shift));
	for (int shift = 24; shift >= 0; shift -= 8)
		add((uint8_t)((uint32_t)vnc_height >> shift));
	for (size_t i = 0; i + 3 < vnc_framebuffer.size(); i += 4) {
		add(vnc_framebuffer[i]);
		add(vnc_framebuffer[i + 1]);
		add(vnc_framebuffer[i + 2]);
	}
	return hash;
}

static void vnc_frame_write_receipt(VNCFrameClientState *state, int result)
{
	const uint64_t ordinal = vnc_frame_receipt_total;
	VNCFrameReceiptSlot &slot =
	    vnc_frame_receipts[ordinal % VNC_FRAME_RECEIPT_SLOTS];
	if (slot.valid) {
		remove(slot.path);
		slot = {};
		vnc_frame_storage_overwritten++;
	}
	char path[PATH_MAX], name[96], temporary[128];
	const int nn = snprintf(name, sizeof(name), "frame-receipt-%s-%s.txt",
	    vnc_frame_run_nonce, state->capture_nonce);
	const int pn = snprintf(path, sizeof(path), "%s/%s",
	    vnc_frame_receipt_dir, name);
	const int tn = snprintf(temporary, sizeof(temporary), ".%s.tmp-%llu", name,
	    (unsigned long long)ordinal);
	if (nn <= 0 || (size_t)nn >= sizeof(name) ||
	    pn <= 0 || (size_t)pn >= sizeof(path) || tn <= 0 ||
	    (size_t)tn >= sizeof(temporary)) {
		vnc_frame_storage_failed++;
		return;
	}
	/* The receipt directory is a validated, owner-controlled descriptor. Create
	 * the temporary inode exclusively beneath it so a predictable pathname can
	 * never redirect evidence through a symlink. */
	const int descriptor = openat(vnc_frame_receipt_dir_fd, temporary,
	    O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, S_IRUSR | S_IWUSR);
	FILE *file = descriptor < 0 ? NULL : fdopen(descriptor, "wb");
	if (!file) {
		if (descriptor >= 0)
			close(descriptor);
		vnc_frame_storage_failed++;
		return;
	}
	fprintf(file,
	        "version=2 run_nonce=%s capture_nonce=%s request=%llu result=%d "
	        "width=%d height=%d rgb_fnv1a64=%016llx refresh_generation=%llu "
	        "lifecycle_lookup=%u lifecycle_status=%u lifecycle_stage_mask=%x "
	        "lifecycle_stage_flags=%x lifecycle_stage_points=%x,%x,%x,%x "
	        "copy_serial=%llu copy_packet_seq=%llu target_packet_seq=%llu "
	        "target_generation=%llu src_offset=%x src_pitch_pixels=%u "
	        "dst_offset=%x dst_pitch_pixels=%u bytes_per_pixel=%u "
	        "copy_width=%u copy_height=%u post_copy_hash=%016llx "
	        "scanout_hash=%016llx full_stage_seen_mask=%x "
	        "full_stage_valid_mask=%x full_stage_flags=%x "
	        "full_stage_width=%u,%u,%u,%u,%u "
	        "full_stage_height=%u,%u,%u,%u,%u "
	        "full_stage_hash=%016llx,%016llx,%016llx,%016llx,%016llx\n",
	        vnc_frame_run_nonce, state->capture_nonce,
	        (unsigned long long)state->request_ordinal, result,
	        state->width, state->height,
	        (unsigned long long)state->rgb_hash,
	        (unsigned long long)state->refresh_generation,
	        state->lifecycle_lookup ? 1u : 0u, state->lifecycle.status,
	        state->lifecycle.stage_mask, state->lifecycle.stage_flags,
	        state->lifecycle.stage_point_masks[0],
	        state->lifecycle.stage_point_masks[1],
	        state->lifecycle.stage_point_masks[2],
	        state->lifecycle.stage_point_masks[3],
	        (unsigned long long)state->lifecycle.copy_serial,
	        (unsigned long long)state->lifecycle.copy_packet_seq,
	        (unsigned long long)state->lifecycle.target_packet_seq,
	        (unsigned long long)state->lifecycle.target_generation,
	        state->lifecycle.src_offset, state->lifecycle.src_pitch_pixels,
	        state->lifecycle.dst_offset, state->lifecycle.dst_pitch_pixels,
	        state->lifecycle.bytes_per_pixel, state->lifecycle.width,
	        state->lifecycle.height,
	        (unsigned long long)state->lifecycle.post_copy_hash,
	        (unsigned long long)state->lifecycle.scanout_hash,
	        state->lifecycle.full_stage_seen_mask,
	        state->lifecycle.full_stage_valid_mask,
	        state->lifecycle.full_stage_flags,
	        state->lifecycle.full_stage_width[0],
	        state->lifecycle.full_stage_width[1],
	        state->lifecycle.full_stage_width[2],
	        state->lifecycle.full_stage_width[3],
	        state->lifecycle.full_stage_width[4],
	        state->lifecycle.full_stage_height[0],
	        state->lifecycle.full_stage_height[1],
	        state->lifecycle.full_stage_height[2],
	        state->lifecycle.full_stage_height[3],
	        state->lifecycle.full_stage_height[4],
	        (unsigned long long)state->lifecycle.full_stage_hash[0],
	        (unsigned long long)state->lifecycle.full_stage_hash[1],
	        (unsigned long long)state->lifecycle.full_stage_hash[2],
	        (unsigned long long)state->lifecycle.full_stage_hash[3],
	        (unsigned long long)state->lifecycle.full_stage_hash[4]);
	/* The precursor is written as a separate line so an ABI-2 receipt parser
	 * keeps working unchanged. Every field here belongs to this receipt's exact
	 * refresh generation; none may be read for a neighbouring frame. */
	fprintf(file,
	        "precursor_reason=%u precursor_decisions=%u precursor_gap_free=%u "
	        "precursor_target_in_window=%u precursor_first_seq=%llu "
	        "precursor_last_seq=%llu precursor_dropped_before=%llu "
	        "precursor_format=%x precursor_control=%x precursor_vertex_words=%u "
	        "precursor_vertex_hash=%016llx precursor_bounds=%u,%u,%u,%u "
	        "precursor_texture_upload_joined=%u precursor_texture_upload_seq=%llu "
	        "precursor_texture_addr_min=%llx precursor_texture_addr_max=%llx "
	        "precursor_texture_source_bytes=%llu "
	        "precursor_texture_hash=%016llx precursor_texture_nonzero=%u "
	        "precursor_texture_upload_hash=%016llx "
	        "precursor_texture_upload_range_hash=%016llx "
	        "precursor_texture_upload_range_nonzero=%u "
	        "precursor_texture_upload_range_equal=%u "
	        "precursor_texture_upload_source_nonzero=%u "
	        "precursor_texture_upload_source_words=%u "
	        "precursor_texture_upload_producer_kind=%u "
	        "precursor_texture_fragments=%llu precursor_texture_mip_mask=%x "
	        "precursor_texture_taps=%llu precursor_texture_taps_nonzero=%llu "
	        "precursor_texture_none=%u "
	        "precursor_triangles=%llu,%llu,%llu precursor_color_fragments=%llu "
	        "precursor_depth=%llu,%llu "
	        "precursor_raster=%u,%u,%u,%u precursor_raster_bytes=%llu "
	        "precursor_raster_hash_after=%016llx "
	        "precursor_copy_source_bounds_hash=%016llx\n",
	        state->lifecycle.precursor_reason,
	        state->lifecycle.precursor_decisions,
	        state->lifecycle.precursor_gap_free,
	        state->lifecycle.precursor_target_in_window,
	        (unsigned long long)state->lifecycle.precursor_first_seq,
	        (unsigned long long)state->lifecycle.precursor_last_seq,
	        (unsigned long long)state->lifecycle.precursor_dropped_before,
	        state->lifecycle.precursor_format,
	        state->lifecycle.precursor_control,
	        state->lifecycle.precursor_vertex_words,
	        (unsigned long long)state->lifecycle.precursor_vertex_hash,
	        state->lifecycle.precursor_bounds_left,
	        state->lifecycle.precursor_bounds_top,
	        state->lifecycle.precursor_bounds_right,
	        state->lifecycle.precursor_bounds_bottom,
	        state->lifecycle.precursor_texture_upload_joined,
	        (unsigned long long)state->lifecycle.precursor_texture_upload_seq,
	        (unsigned long long)state->lifecycle.precursor_texture_addr_min,
	        (unsigned long long)state->lifecycle.precursor_texture_addr_max,
	        (unsigned long long)state->lifecycle.precursor_texture_source_bytes,
	        (unsigned long long)state->lifecycle.precursor_texture_hash,
	        state->lifecycle.precursor_texture_source_nonzero,
	        (unsigned long long)state->lifecycle.precursor_texture_upload_hash,
	        (unsigned long long)
	            state->lifecycle.precursor_texture_upload_range_hash,
	        state->lifecycle.precursor_texture_upload_range_nonzero,
	        state->lifecycle.precursor_texture_upload_range_equal,
	        state->lifecycle.precursor_texture_upload_source_nonzero,
	        state->lifecycle.precursor_texture_upload_source_words,
	        state->lifecycle.precursor_texture_upload_producer_kind,
	        (unsigned long long)state->lifecycle.precursor_texture_fragments,
	        state->lifecycle.precursor_texture_mip_mask,
	        (unsigned long long)state->lifecycle.precursor_texture_taps,
	        (unsigned long long)state->lifecycle.precursor_texture_taps_nonzero,
	        state->lifecycle.precursor_texture_none,
	        (unsigned long long)state->lifecycle.precursor_triangles_clipped,
	        (unsigned long long)state->lifecycle.precursor_triangles_degenerate,
	        (unsigned long long)state->lifecycle.precursor_triangles_rastered,
	        (unsigned long long)state->lifecycle.precursor_color_fragments,
	        (unsigned long long)state->lifecycle.precursor_depth_covered,
	        (unsigned long long)state->lifecycle.precursor_depth_written,
	        state->lifecycle.precursor_raster_left,
	        state->lifecycle.precursor_raster_top,
	        state->lifecycle.precursor_raster_right,
	        state->lifecycle.precursor_raster_bottom,
	        (unsigned long long)state->lifecycle.precursor_raster_bytes,
	        (unsigned long long)state->lifecycle.precursor_raster_hash_after,
	        (unsigned long long)
	            state->lifecycle.precursor_copy_source_bounds_hash);
	/* Optional panel-region evidence for this exact generation. It never changes
	 * the precursor or lifecycle verdict above. */
	fprintf(file,
	        "region_measured=%u region_window_complete=%u "
	        "region_candidates=%u region_mutated=%u region_span_mutated=%u "
	        "region_packet_seq=%llu "
	        "region_raster=%u,%u,%u,%u region_raster_bytes=%llu "
	        "region_raster_hash_after=%016llx "
	        "region_copy_source_bounds_hash=%016llx "
	        "region_texture_taps=%llu region_texture_taps_nonzero=%llu "
	        "region_texture_raw=%016llx,%x,%x "
	        "region_texture_source=%llx,%llx,%llu,%016llx,%u "
	        "region_texture_upload=%u,%llu,%016llx "
	        "region_output_rgb=%016llx,%x,%x "
	        "region_paired_texture_rgb=%016llx,%x,%x,%u "
	        "region_target_point=%u,%u "
	        "region_target_pixel=%u,%x,%x,%x,%x,%u "
	        "region_target_pipeline=%x,%x,%x,%x,%x,%x "
	        "region_texture_mip_mask=%x region_upload_surface=%u,%u "
	        "region_state=%x,%x,%x,%x,%x,%x,%x,%x "
	        "region_upload_range_equal=%u\n",
	        state->lifecycle.region_measured,
	        state->lifecycle.region_window_complete,
	        state->lifecycle.region_candidates,
	        state->lifecycle.region_mutated,
	        state->lifecycle.region_span_mutated,
	        (unsigned long long)state->lifecycle.region_packet_seq,
	        state->lifecycle.region_raster_left,
	        state->lifecycle.region_raster_top,
	        state->lifecycle.region_raster_right,
	        state->lifecycle.region_raster_bottom,
	        (unsigned long long)state->lifecycle.region_raster_bytes,
	        (unsigned long long)state->lifecycle.region_raster_hash_after,
	        (unsigned long long)
	            state->lifecycle.region_copy_source_bounds_hash,
	        (unsigned long long)state->lifecycle.region_texture_taps,
	        (unsigned long long)state->lifecycle.region_texture_taps_nonzero,
	        (unsigned long long)state->lifecycle.region_texture_raw_hash,
	        state->lifecycle.region_texture_raw_min,
	        state->lifecycle.region_texture_raw_max,
	        (unsigned long long)state->lifecycle.region_texture_addr_min,
	        (unsigned long long)state->lifecycle.region_texture_addr_max,
	        (unsigned long long)state->lifecycle.region_texture_source_bytes,
	        (unsigned long long)state->lifecycle.region_texture_source_hash,
	        state->lifecycle.region_texture_source_nonzero,
	        state->lifecycle.region_texture_upload_joined,
	        (unsigned long long)state->lifecycle.region_texture_upload_seq,
	        (unsigned long long)state->lifecycle.region_texture_upload_hash,
	        (unsigned long long)state->lifecycle.region_output_rgb_hash,
	        state->lifecycle.region_output_rgb_min,
	        state->lifecycle.region_output_rgb_max,
	        (unsigned long long)
	            state->lifecycle.region_paired_texture_rgb_hash,
	        state->lifecycle.region_paired_texture_rgb_min,
	        state->lifecycle.region_paired_texture_rgb_max,
	        state->lifecycle.region_paired_color_fragments,
	        state->lifecycle.region_target_x,
	        state->lifecycle.region_target_y,
	        state->lifecycle.region_target_pixel_written,
	        state->lifecycle.region_target_pixel_texture_rgb,
	        state->lifecycle.region_target_pixel_output_rgb,
	        state->lifecycle.region_target_pixel_stored,
	        state->lifecycle.region_target_pixel_copy_stored,
	        state->lifecycle.region_target_pixel_equal,
	        state->lifecycle.region_target_pixel_texture_rgba,
	        state->lifecycle.region_target_pixel_fragment_rgba,
	        state->lifecycle.region_target_pixel_combined_rgba,
	        state->lifecycle.region_target_pixel_destination_rgba,
	        state->lifecycle.region_target_pixel_output_rgba,
	        state->lifecycle.region_target_pixel_misc_3d_state,
	        state->lifecycle.region_texture_mip_mask,
	        state->lifecycle.region_upload_source_nonzero,
	        state->lifecycle.region_upload_source_words,
	        state->lifecycle.region_format,
	        state->lifecycle.region_control,
	        state->lifecycle.region_tex_cntl,
	        state->lifecycle.region_tex_combine,
	        state->lifecycle.region_tex_format,
	        state->lifecycle.region_tex_size_pitch,
	        state->lifecycle.region_global_tex_cntl,
	        state->lifecycle.region_texture_status,
	        state->lifecycle.region_upload_range_equal);
	/* This live CPU tail is sampled at the frozen RFB publication cut. It can
	 * distinguish an advancing dispatcher from a repeated wait, but raw PCs do
	 * not become function names without an independent image/disassembly join. */
	fprintf(file, "exit_shell_snapshot=%u exit_shell_deus_seq=%llu "
	              "exit_shell_deus_count=%u exit_shell_deus_tail=",
	        state->exit_shell_snapshot ? 1u : 0u,
	        (unsigned long long)state->exit_shell.deus_dispatch_seq,
	        state->exit_shell.count);
	/* A trace can be armed before Deus Ex has dispatched. Encode that valid
	 * empty state explicitly so the strict receipt parser does not confuse it
	 * with a truncated/missing value. */
	if (state->exit_shell.count == 0)
		fputc('-', file);
	for (unsigned i = 0; i < state->exit_shell.count; ++i)
		fprintf(file, "%s%08x/%04x", i ? "," : "",
		        state->exit_shell.pc[i], state->exit_shell.opcode[i]);
	fputc('\n', file);
	/* Join records bind a guest-native resume continuation to the first genuine
	 * 68k dispatch after it. They do not identify the original PPC call site. */
	fprintf(file, "mixedmode_resume_snapshot=%u mixedmode_resume_join_seq=%llu "
	              "mixedmode_resume_count=%u mixedmode_resume_tail=",
	        state->mixedmode_resume_snapshot ? 1u : 0u,
	        (unsigned long long)state->mixedmode_resume.joined_seq,
	        state->mixedmode_resume.count);
	if (!state->mixedmode_resume_snapshot)
		fputs("absent", file);
	else if (state->mixedmode_resume.count == 0)
		fputs("empty", file);
	else
		for (unsigned i = 0; i < state->mixedmode_resume.count; ++i)
			fprintf(file, "%s%llu/%08x/%08x/%08x/%04x", i ? "," : "",
			        (unsigned long long)state->mixedmode_resume.pair_seq[i],
			        state->mixedmode_resume.resume_lr[i],
			        state->mixedmode_resume.resume_mmcbfc[i],
			        state->mixedmode_resume.r24[i],
			        state->mixedmode_resume.opcode[i]);
	fputc('\n', file);
	/* This is intentionally a second clock beside lifecycle generation. It lets
	 * two byte-identical frozen-frame receipts prove whether the command stream
	 * advanced between the causally ordered VNC cuts. */
	fprintf(file,
	        "counter_snapshot=%u counter_abi=%u "
	        "counter_sink=%llu,%llu,%llu,%llu,%llu "
	        "counter_sink_conserve=%u "
	        "counter_reasons=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu "
	        "counter_copy=%llu,%llu,%llu\n",
	        state->counter_snapshot ? 1u : 0u,
	        state->counters.abi_version,
	        (unsigned long long)state->counters.sink_entered,
	        (unsigned long long)state->counters.sink_calls,
	        (unsigned long long)state->counters.sink_accepted,
	        (unsigned long long)state->counters.sink_rejected,
	        (unsigned long long)state->counters.sink_reason_sum,
	        state->counters.sink_conserve,
	        (unsigned long long)state->counters.sink_reason[0],
	        (unsigned long long)state->counters.sink_reason[1],
	        (unsigned long long)state->counters.sink_reason[2],
	        (unsigned long long)state->counters.sink_reason[3],
	        (unsigned long long)state->counters.sink_reason[4],
	        (unsigned long long)state->counters.sink_reason[5],
	        (unsigned long long)state->counters.sink_reason[6],
	        (unsigned long long)state->counters.sink_reason[7],
	        (unsigned long long)state->counters.sink_reason[8],
	        (unsigned long long)state->counters.sink_reason[9],
	        (unsigned long long)state->counters.sink_reason[10],
	        (unsigned long long)state->counters.sink_reason[11],
	        (unsigned long long)state->counters.sink_reason[12],
	        (unsigned long long)state->counters.sink_reason[13],
	        (unsigned long long)state->counters.copy_callbacks,
	        (unsigned long long)state->counters.copy_invalid,
	        (unsigned long long)state->counters.copy_published);
	const bool flushed = fflush(file) == 0 && fsync(descriptor) == 0;
	const bool closed = fclose(file) == 0;
	const bool ok = flushed && closed &&
	    renameat(vnc_frame_receipt_dir_fd, temporary,
	             vnc_frame_receipt_dir_fd, name) == 0;
	if (!ok) {
		unlinkat(vnc_frame_receipt_dir_fd, temporary, 0);
		vnc_frame_storage_failed++;
		return;
	}
	slot.valid = true;
	strcpy(slot.capture_nonce, state->capture_nonce);
	strcpy(slot.path, path);
	vnc_frame_receipt_total++;
}

static void vnc_frame_client_gone(rfbClientPtr cl)
{
#if SDL_VERSION_ATLEAST(3, 0, 0)
    if (NSInputPhaseEnabled()) {
        std::lock_guard<std::mutex> lock(ns_phase_mutex);
        ns_phase_transport.disconnect(ns_phase_client(cl));
        for (auto &c:ns_phase_clients) if (c.ptr==cl) c.ptr=nullptr;
    }
#endif
	VNCFrameClientState *state = vnc_frame_client(cl);
	if (state)
		*state = {};
}

static void vnc_frame_update_request(rfbClientPtr cl,
	rfbFramebufferUpdateRequestMsg *request)
{
	VNCFrameClientState *state = vnc_frame_client(cl);
	if (!state || !state->pending)
		return;
	vnc_frame_request_hook_seen++;
	/* LibVNCServer's rfbProcessClientNormalMessage calls
	 * rectSwapIfLEAndClip() BEFORE this hook. Swapping again turned the authentic
	 * 640x480 request into 32770x57345 and rejected every positive control. */
	const int x = request->x;
	const int y = request->y;
	const int width = request->w;
	const int height = request->h;
	if (request->incremental || x != 0 || y != 0 ||
	    width != vnc_width || height != vnc_height || state->request_active) {
		state->pending = false;
		vnc_frame_bad_request++;
		return;
	}
	state->pending = false;
	state->request_active = true;
	state->display_seen = false;
	state->request_ordinal = ++vnc_frame_requests;
	vnc_frame_request_shape_accepted++;
	/* One bounded line proves the exact request hook fired with normalized
	 * geometry. A zero summary can no longer mean either "control never parsed"
	 * or "request hook rejected byte-swapped dimensions." */
	if (vnc_frame_request_shape_accepted == 1)
		fprintf(stderr,
		        "[RAGE128PS-FRAME-RFB] POSITIVE request-hook=1 "
		        "incremental=%u rect=%d,%d+%dx%d refresh-generation=%llu\n",
		        request->incremental, x, y, width, height,
		        (unsigned long long)vnc_published_refresh_generation);
}

static void vnc_frame_display(rfbClientPtr cl)
{
	VNCFrameClientState *state = vnc_frame_client(cl);
	if (!state || !state->request_active || state->display_seen)
		return;
	/* Conversion and RFB processing share the VNC worker, so these bytes cannot
	 * advance between this hook and LibVNCServer's send. */
	state->display_seen = true;
	state->refresh_generation = vnc_published_refresh_generation;
	state->rgb_hash = vnc_frame_rgb_hash();
	state->width = vnc_width;
	state->height = vnc_height;
	state->counters = {};
	/* Sample before lifecycle lookup: the framebuffer bytes are already frozen,
	 * and lookup work must not widen the live command-counter cut. */
	state->counter_snapshot = NSATIRage128PsCountersSnapshot(&state->counters);
	state->exit_shell = {};
	state->mixedmode_resume = {};
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	state->exit_shell_snapshot =
	    NSM18ExitToShellTraceSnapshotRead(&state->exit_shell);
	state->mixedmode_resume_snapshot =
	    NSM18MixedModeResumeSnapshotRead(&state->mixedmode_resume);
#else
	/* The producer is part of the existing AArch64 DR-dispatch observer. Keep
	 * other hosts linkable and make absence explicit rather than forging a tail. */
	state->exit_shell_snapshot = false;
	state->mixedmode_resume_snapshot = false;
#endif
	state->lifecycle = {};
	/* Lookup by the exact published generation while its VNC pixels are frozen.
	 * Missing, NOJOIN, and AMBIGUOUS remain explicit records; never borrow the
	 * latest copy or a neighboring/same-hash generation. */
	state->lifecycle_lookup = NSATIFrameLifecycleLookup(
	    state->refresh_generation, &state->lifecycle);
	const unsigned status = state->lifecycle.status < 4u
	    ? state->lifecycle.status : NS_ATI_FRAME_LIFECYCLE_MISSING;
	vnc_frame_lookup_status[status]++;
	vnc_frame_displays++;
}

static void vnc_frame_display_finished(rfbClientPtr cl, int result)
{
	VNCFrameClientState *state = vnc_frame_client(cl);
	if (!state || !state->request_active)
		return;
	vnc_frame_finished++;
	/* LibVNCServer's rfbBool is int8_t with TRUE=-1 and FALSE=0. The
	 * display-finished hook receives rfbSendUpdateBuf's rfbBool promoted to int,
	 * so testing for a positive integer mislabels every successful send. */
	if (!state->display_seen || result == FALSE)
		vnc_frame_send_failed++;
	if (state->display_seen)
		vnc_frame_write_receipt(state, result);
	state->request_active = false;
	state->display_seen = false;
	state->capture_nonce[0] = 0;
}

static void vnc_frame_cut_text(char *text, int length, rfbClientPtr cl)
{
#if SDL_VERSION_ATLEAST(3, 0, 0)
    // Reserved controls never become clipboard text, including malformed ones.
    // Ordinary capture messages retain their existing owner and behavior.
    if (NSInputPhaseEnabled() && text && length>=15 &&
        !memcmp(text,"NS-INPUT-PHASE/",15)) { ns_phase_cut(text,length,cl); return; }
#endif
	static const char prefix[] = "NS-FRAME-CAPTURE/1 ";
	if (!vnc_frame_lifecycle_enabled || !text || length <= 0 ||
	    length >= 96 || (size_t)length < sizeof(prefix) - 1 ||
	    memcmp(text, prefix, sizeof(prefix) - 1) != 0)
		return;
	vnc_frame_cut_seen++;
	char line[96] = {};
	memcpy(line, text, (size_t)length);
	char run[17] = {}, capture[17] = {}, trailing = 0;
	if (sscanf(line, "NS-FRAME-CAPTURE/1 %16s %16s %c",
	           run, capture, &trailing) != 2 ||
	    strcmp(run, vnc_frame_run_nonce) != 0 ||
	    !vnc_frame_hex_nonce(capture)) {
		vnc_frame_bad_control++;
		return;
	}
	VNCFrameClientState *state = vnc_frame_client(cl);
	if (!state)
		return;
	if (state->pending || state->request_active) {
		vnc_frame_pending_overwrite++;
		return;
	}
	if (vnc_frame_nonce_retained(capture)) {
		vnc_frame_duplicate_nonce++;
		return;
	}
	strcpy(state->capture_nonce, capture);
	state->pending = true;
	vnc_frame_cut_accepted++;
}

static enum rfbNewClientAction vnc_frame_new_client(rfbClientPtr cl)
{
	#if SDL_VERSION_ATLEAST(3, 0, 0)
    if (NSInputPhaseEnabled()) {
        std::lock_guard<std::mutex> lock(ns_phase_mutex);
        (void)ns_phase_client(cl); cl->clientGoneHook=vnc_frame_client_gone;
    }
#endif
    if (!vnc_frame_lifecycle_enabled) return RFB_CLIENT_ACCEPT;
	for (unsigned i = 0; i < VNC_FRAME_CLIENT_SLOTS; ++i) {
		if (!vnc_frame_clients[i].client) {
			vnc_frame_clients[i] = {};
			vnc_frame_clients[i].client = cl;
			cl->clientGoneHook = vnc_frame_client_gone;
			cl->clientFramebufferUpdateRequestHook = vnc_frame_update_request;
			return RFB_CLIENT_ACCEPT;
		}
	}
	return RFB_CLIENT_REFUSE;
}

static SDL_Keycode vnc_keysym_to_sdl(rfbKeySym key)
{
	if (key >= 'A' && key <= 'Z')
		return static_cast<SDL_Keycode>(key + ('a' - 'A'));
	if (key >= 0x20 && key <= 0x7e)
		return static_cast<SDL_Keycode>(key);

	if (vnc_siliconsheep_macos_modifiers) {
		switch (key) {
			case XK_Alt_L: return SDLK_LGUI;                 // left Command
			case XK_Super_L: return SDLK_RGUI;               // right Command
			case XK_Mode_switch: return SDLK_LALT;            // left Option
			case XK_ISO_Level3_Shift: return SDLK_RALT;       // right Option
			default: break;
		}
	}

	switch (key) {
		case XK_Return: return SDLK_RETURN;
		case XK_BackSpace: return SDLK_BACKSPACE;
		case XK_Tab: return SDLK_TAB;
		case XK_Escape: return SDLK_ESCAPE;
		case XK_Delete: return SDLK_DELETE;
		case XK_Home: return SDLK_HOME;
		case XK_End: return SDLK_END;
		case XK_Page_Up: return SDLK_PAGEUP;
		case XK_Page_Down: return SDLK_PAGEDOWN;
		case XK_Left: return SDLK_LEFT;
		case XK_Right: return SDLK_RIGHT;
		case XK_Up: return SDLK_UP;
		case XK_Down: return SDLK_DOWN;
		case XK_F1: return SDLK_F1;
		case XK_F2: return SDLK_F2;
		case XK_F3: return SDLK_F3;
		case XK_F4: return SDLK_F4;
		case XK_F5: return SDLK_F5;
		case XK_F6: return SDLK_F6;
		case XK_F7: return SDLK_F7;
		case XK_F8: return SDLK_F8;
		case XK_F9: return SDLK_F9;
		case XK_F10: return SDLK_F10;
		case XK_F11: return SDLK_F11;
		case XK_F12: return SDLK_F12;
		case XK_Shift_L: return SDLK_LSHIFT;
		case XK_Shift_R: return SDLK_RSHIFT;
		case XK_Control_L: return SDLK_LCTRL;
		case XK_Control_R: return SDLK_RCTRL;
		case XK_Alt_L: return SDLK_LALT;
		case XK_Alt_R: return SDLK_RALT;
		case XK_Meta_L: return SDLK_LGUI;
		case XK_Meta_R: return SDLK_RGUI;
		case XK_Super_L: return SDLK_LGUI;
		case XK_Super_R: return SDLK_RGUI;
		case XK_Caps_Lock: return SDLK_CAPSLOCK;
		case XK_Num_Lock: return SDLK_NUMLOCKCLEAR;
		case XK_KP_0: return SDLK_KP_0;
		case XK_KP_1: return SDLK_KP_1;
		case XK_KP_2: return SDLK_KP_2;
		case XK_KP_3: return SDLK_KP_3;
		case XK_KP_4: return SDLK_KP_4;
		case XK_KP_5: return SDLK_KP_5;
		case XK_KP_6: return SDLK_KP_6;
		case XK_KP_7: return SDLK_KP_7;
		case XK_KP_8: return SDLK_KP_8;
		case XK_KP_9: return SDLK_KP_9;
		case XK_KP_Decimal: return SDLK_KP_PERIOD;
		case XK_KP_Add: return SDLK_KP_PLUS;
		case XK_KP_Subtract: return SDLK_KP_MINUS;
		case XK_KP_Multiply: return SDLK_KP_MULTIPLY;
		case XK_KP_Divide: return SDLK_KP_DIVIDE;
		case XK_KP_Enter: return SDLK_KP_ENTER;
		case XK_KP_Equal: return SDLK_KP_EQUALS;
		default: return SDLK_UNKNOWN;
	}
}

/* ---------------------------------------------------------------------------
 * QEMU Extended Key Event: physical key positions instead of characters (#789)
 *
 * RFB KeyEvent carries an X11 keysym, which is a *character* the client already
 * interpreted through the host keyboard layout. ADB carries a key *position*,
 * which the guest interprets through its own KCHR. Translating character ->
 * position costs one assumed layout, so on any non-US host the guest writes the
 * character printed on the US key in that place, and anything outside plain
 * ASCII is dropped entirely.
 *
 * The QEMU pseudo-encoding adds the XT set-1 scancode alongside the keysym, so
 * the position survives the wire and the host layout stops participating: the
 * guest's KCHR performs the only interpretation, exactly as on real hardware.
 *
 * The table below is position -> position. Its target is the SDL keycode of the
 * key that occupies the same place on a US keyboard, because event2keycode()
 * turns *that* into the ADB position. Composing two position maps stays a
 * position map, so this reuses the existing modifier profile, swap_opt_cmd and
 * hotkey handling rather than injecting ADB codes behind them.
 *
 * Wire format (noVNC RFB.messages.QEMUExtendedKeyEvent): the low byte of the XT
 * code, with 0x80 set when the scancode was E0-prefixed.
 * --------------------------------------------------------------------------*/
#define VNC_XT_EXT 0x80

struct VNCXTKeyMapping {
	uint8_t xt;			// XT set-1 code as it arrives on the wire
	SDL_Keycode sdl;	// SDL keycode of the US key in that physical place
};

static const VNCXTKeyMapping vnc_xt_key_map[] = {
	{0x01, SDLK_ESCAPE},
	{0x02, '1'}, {0x03, '2'}, {0x04, '3'}, {0x05, '4'}, {0x06, '5'},
	{0x07, '6'}, {0x08, '7'}, {0x09, '8'}, {0x0a, '9'}, {0x0b, '0'},
	{0x0c, '-'}, {0x0d, '='}, {0x0e, SDLK_BACKSPACE}, {0x0f, SDLK_TAB},
	{0x10, 'q'}, {0x11, 'w'}, {0x12, 'e'}, {0x13, 'r'}, {0x14, 't'},
	{0x15, 'y'}, {0x16, 'u'}, {0x17, 'i'}, {0x18, 'o'}, {0x19, 'p'},
	{0x1a, '['}, {0x1b, ']'}, {0x1c, SDLK_RETURN},
	{0x1d, SDLK_LCTRL},
	{0x1e, 'a'}, {0x1f, 's'}, {0x20, 'd'}, {0x21, 'f'}, {0x22, 'g'},
	{0x23, 'h'}, {0x24, 'j'}, {0x25, 'k'}, {0x26, 'l'},
	{0x27, ';'}, {0x28, '\''}, {0x29, '`'},
	{0x2a, SDLK_LSHIFT}, {0x2b, '\\'},
	{0x2c, 'z'}, {0x2d, 'x'}, {0x2e, 'c'}, {0x2f, 'v'}, {0x30, 'b'},
	{0x31, 'n'}, {0x32, 'm'},
	{0x33, ','}, {0x34, '.'}, {0x35, '/'}, {0x36, SDLK_RSHIFT},
	{0x37, SDLK_KP_MULTIPLY}, {0x38, SDLK_LALT}, {0x39, ' '}, {0x3a, SDLK_CAPSLOCK},
	{0x3b, SDLK_F1}, {0x3c, SDLK_F2}, {0x3d, SDLK_F3}, {0x3e, SDLK_F4}, {0x3f, SDLK_F5},
	{0x40, SDLK_F6}, {0x41, SDLK_F7}, {0x42, SDLK_F8}, {0x43, SDLK_F9}, {0x44, SDLK_F10},
	{0x45, SDLK_NUMLOCKCLEAR}, {0x46, SDLK_SCROLLLOCK},
	{0x47, SDLK_KP_7}, {0x48, SDLK_KP_8}, {0x49, SDLK_KP_9}, {0x4a, SDLK_KP_MINUS},
	{0x4b, SDLK_KP_4}, {0x4c, SDLK_KP_5}, {0x4d, SDLK_KP_6}, {0x4e, SDLK_KP_PLUS},
	{0x4f, SDLK_KP_1}, {0x50, SDLK_KP_2}, {0x51, SDLK_KP_3}, {0x52, SDLK_KP_0},
	{0x53, SDLK_KP_PERIOD},
	/* The 102nd key sits left of Z on ISO layouts and does not exist on ANSI.
	 * Mac ISO keyboards have it in the same place, so the position is real. */
	{0x56, '\\'},
	{0x57, SDLK_F11}, {0x58, SDLK_F12},
	{0x5d, SDLK_F13}, {0x5e, SDLK_F14}, {0x5f, SDLK_F15},

	/* E0-prefixed keys arrive with 0x80 set. */
	{VNC_XT_EXT | 0x1c, SDLK_KP_ENTER},
	{VNC_XT_EXT | 0x1d, SDLK_RCTRL},
	{VNC_XT_EXT | 0x35, SDLK_KP_DIVIDE},
	{VNC_XT_EXT | 0x38, SDLK_RALT},
	{VNC_XT_EXT | 0x47, SDLK_HOME},
	{VNC_XT_EXT | 0x48, SDLK_UP},
	{VNC_XT_EXT | 0x49, SDLK_PAGEUP},
	{VNC_XT_EXT | 0x4b, SDLK_LEFT},
	{VNC_XT_EXT | 0x4d, SDLK_RIGHT},
	{VNC_XT_EXT | 0x4f, SDLK_END},
	{VNC_XT_EXT | 0x50, SDLK_DOWN},
	{VNC_XT_EXT | 0x51, SDLK_PAGEDOWN},
	{VNC_XT_EXT | 0x52, SDLK_INSERT},
	{VNC_XT_EXT | 0x53, SDLK_DELETE},
	{VNC_XT_EXT | 0x5b, SDLK_LGUI},
	{VNC_XT_EXT | 0x5c, SDLK_RGUI},
};

static SDL_Keycode vnc_xt_keycode_to_sdl(uint32_t keycode)
{
	if (keycode == 0 || keycode > 0xff)
		return SDLK_UNKNOWN;
	for (size_t i = 0; i < sizeof(vnc_xt_key_map) / sizeof(vnc_xt_key_map[0]); ++i) {
		if (vnc_xt_key_map[i].xt == static_cast<uint8_t>(keycode))
			return vnc_xt_key_map[i].sdl;
	}
	return SDLK_UNKNOWN;
}

static void vnc_update_mod_state(SDL_Keycode key, bool down)
{
	const SDL_Keymod bit =
		(key == SDLK_LSHIFT || key == SDLK_RSHIFT) ? KMOD_SHIFT :
		(key == SDLK_LCTRL || key == SDLK_RCTRL) ? KMOD_CTRL :
		(key == SDLK_LALT || key == SDLK_RALT) ? KMOD_ALT :
		(key == SDLK_LGUI || key == SDLK_RGUI) ? KMOD_GUI :
		KMOD_NONE;

	if (bit == KMOD_NONE)
		return;

	if (down)
		vnc_mod_state = static_cast<SDL_Keymod>(vnc_mod_state | bit);
	else
		vnc_mod_state = static_cast<SDL_Keymod>(vnc_mod_state & ~bit);
}

static void vnc_push_key_event(bool down, SDL_Keycode key, rfbClientPtr cl)
{
#if SDL_VERSION_ATLEAST(3, 0, 0)
    ns_phase_source_key(cl,down,key);
#endif
	if (key == SDLK_UNKNOWN) return;

	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
#if SDL_VERSION_ATLEAST(3, 0, 0)
	ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
	ev.key.which = (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID;	// tag: VNC-injected
	ev.key.down = down;
	ev.key.repeat = false;
	ev.key.key = key;			// event2keycode() in video_sdl3.cpp reads event.key.key
	ev.key.mod = vnc_mod_state;
#else
	ev.type = down ? SDL_KEYDOWN : SDL_KEYUP;
	ev.key.state = down ? SDL_PRESSED : SDL_RELEASED;
	ev.key.repeat = 0;
	ev.key.keysym.sym = key;
	ev.key.keysym.mod = static_cast<Uint16>(vnc_mod_state);
#endif
#if SDL_VERSION_ATLEAST(3, 0, 0)
    if (!SDL_PushEvent(&ev)) ns_phase_push_failed("input-push");
#else
    SDL_PushEvent(&ev);
#endif
}

static void vnc_push_pointer_button(Uint8 sdl_button, bool down, int x, int y)
{
	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
#if SDL_VERSION_ATLEAST(3, 0, 0)
	ev.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
	ev.button.which = VNC_SYNTHETIC_INPUT_ID;	// tag: VNC-injected
	ev.button.down = down;
	ev.button.button = sdl_button;
	ev.button.x = (float)x;
	ev.button.y = (float)y;
#else
	ev.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
	ev.button.state = down ? SDL_PRESSED : SDL_RELEASED;
	ev.button.button = sdl_button;
	ev.button.x = x;
	ev.button.y = y;
#endif
#if SDL_VERSION_ATLEAST(3, 0, 0)
    if (!SDL_PushEvent(&ev)) ns_phase_push_failed("input-push");
#else
    SDL_PushEvent(&ev);
#endif
}

static void vnc_push_pointer_motion(int x, int y)
{
	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
#if SDL_VERSION_ATLEAST(3, 0, 0)
	ev.type = SDL_EVENT_MOUSE_MOTION;
	ev.motion.which = VNC_SYNTHETIC_INPUT_ID;	// tag: VNC-injected
	ev.motion.windowID = vnc_window_id;	// I1: required for SDL_ConvertEventToRenderCoordinates
	ev.motion.state = 0;
	ev.motion.x = (float)x;
	ev.motion.y = (float)y;
	ev.motion.xrel = (float)(x - vnc_pointer_x);
	ev.motion.yrel = (float)(y - vnc_pointer_y);
#else
	ev.type = SDL_MOUSEMOTION;
	ev.motion.windowID = vnc_window_id;	// I1: required for SDL_ConvertEventToRenderCoordinates
	ev.motion.state = 0;
	ev.motion.x = x;
	ev.motion.y = y;
	ev.motion.xrel = x - vnc_pointer_x;
	ev.motion.yrel = y - vnc_pointer_y;
#endif
#if SDL_VERSION_ATLEAST(3, 0, 0)
    if (!SDL_PushEvent(&ev)) ns_phase_push_failed("input-push");
#else
    SDL_PushEvent(&ev);
#endif
	vnc_pointer_x = x;
	vnc_pointer_y = y;
}

static void vnc_push_wheel(int y)
{
	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
#if SDL_VERSION_ATLEAST(3, 0, 0)
	ev.type = SDL_EVENT_MOUSE_WHEEL;
	ev.wheel.which = VNC_SYNTHETIC_INPUT_ID;	// tag: VNC-injected
	ev.wheel.x = 0.0f;
	ev.wheel.y = (float)y;
#else
	ev.type = SDL_MOUSEWHEEL;
	ev.wheel.x = 0;
	ev.wheel.y = y;
#endif
#if SDL_VERSION_ATLEAST(3, 0, 0)
    if (!SDL_PushEvent(&ev)) ns_phase_push_failed("input-push");
#else
    SDL_PushEvent(&ev);
#endif
}

static void vnc_keyboard_callback(rfbBool down, rfbKeySym key, rfbClientPtr cl)
{
	const SDL_Keycode sdl_key = vnc_keysym_to_sdl(key);
	vnc_update_mod_state(sdl_key, down != 0);
	vnc_push_key_event(down != 0, sdl_key, cl);
	/* Key events are handled via SDL drain in handle_events() → ADBKeyDown/Up.
	 * The direct ADB injection block below has been removed — it was the root
	 * cause of double keystrokes: every key was delivered twice, once via SDL
	 * drain and once via the inline ADBKeyDown call here. */
}

/* The pseudo-encoding is served through libvncserver's extension hook because
 * libvncserver models the QEMU message but does not serve it: only the client
 * half (SendExtendedKeyEvent) ships. A client that never negotiates it — or
 * that sends keycode 0, which the encoding permits — keeps the keysym path. */
static int vnc_qemu_pseudo_encodings[] = { static_cast<int>(rfbEncodingQemuExtendedKeyEvent), 0 };

static rfbBool vnc_qemu_enable_pseudo_encoding(rfbClientPtr cl, void **, int encoding)
{
	if (encoding != static_cast<int>(rfbEncodingQemuExtendedKeyEvent))
		return FALSE;

	/* Accepting SetEncodings is not the handshake. noVNC only starts sending
	 * scancodes once it *receives a rect* carrying this pseudo-encoding
	 * (rfb.js: pseudoEncodingQEMUExtendedKeyEvent -> _qemuExtKeyEventSupported),
	 * which is how QEMU acknowledges it. Without this the extension binds, every
	 * key still arrives over the keysym path, and on a US layout the result looks
	 * identical to a working one — measured, not assumed: the first build of this
	 * change passed the Console journey while never handling a single QEMU event.
	 *
	 * The acknowledgement is an empty 0x0 rect, so it carries no pixels and does
	 * not disturb the framebuffer. Sent from the client's own message thread
	 * during SetEncodings, before any update is being composed for it. */
	if (cl) {
		char ack[16];
		rfbFramebufferUpdateMsg *header = reinterpret_cast<rfbFramebufferUpdateMsg *>(ack);
		header->type = rfbFramebufferUpdate;
		header->pad = 0;
		header->nRects = Swap16IfLE(1);
		rfbFramebufferUpdateRectHeader *rect =
			reinterpret_cast<rfbFramebufferUpdateRectHeader *>(ack + sz_rfbFramebufferUpdateMsg);
		rect->r.x = 0;
		rect->r.y = 0;
		rect->r.w = 0;
		rect->r.h = 0;
		rect->encoding = Swap32IfLE(rfbEncodingQemuExtendedKeyEvent);
		if (rfbWriteExact(cl, ack, sizeof(ack)) <= 0)
			return FALSE;
	}
	return TRUE;
}

static rfbBool vnc_qemu_handle_message(rfbClientPtr cl, void *, const rfbClientToServerMsg *message)
{
	if (!cl || !message || message->type != rfbQemuEvent)
		return FALSE;

	/* libvncserver has consumed only the message-type byte before offering the
	 * message to extensions, so read the rest here or the stream desynchronises. */
	rfbQemuExtendedKeyEventMsg msg;
	memset(&msg, 0, sizeof(msg));
	msg.type = message->type;
	if (rfbReadExact(cl, reinterpret_cast<char *>(&msg) + 1,
			 sz_rfbQemuExtendedKeyEventMsg - 1) <= 0) {
		rfbCloseClient(cl);
		return TRUE;	// consumed either way: the connection is gone
	}
	if (msg.subtype != 0) {
#if SDL_VERSION_ATLEAST(3, 0, 0)
        ns_phase_push_failed("unhandled-qemu-subtype");
#endif
        return TRUE;
    }	// no other QEMU sub-message exists; do not guess its length

	const bool down = Swap16IfLE(msg.down) != 0;
	const uint32_t keysym = Swap32IfLE(msg.keysym);
	const uint32_t keycode = Swap32IfLE(msg.keycode);

	/* One line, once. Without it "the client still types correctly" cannot tell
	 * the scancode path from the keysym fallback, and a silently-inactive
	 * extension looks exactly like a working one on a US layout. */
	static bool announced = false;
	if (!announced) {
		announced = true;
		fprintf(stderr, "[input] VNC QEMU extended key event in use — first keycode=0x%02x\n",
			static_cast<unsigned>(keycode & 0xff));
	}

	// The position is the point of the encoding; the keysym is only a fallback
	// for a key this client could not supply a scancode for.
	SDL_Keycode sdl_key = vnc_xt_keycode_to_sdl(keycode);
	if (sdl_key == SDLK_UNKNOWN)
		sdl_key = vnc_keysym_to_sdl(static_cast<rfbKeySym>(keysym));

	vnc_update_mod_state(sdl_key, down);
	vnc_push_key_event(down, sdl_key, cl);
	return TRUE;
}

static rfbProtocolExtension vnc_qemu_extension = {
	NULL,								// newClient
	NULL,								// init
	vnc_qemu_pseudo_encodings,
	vnc_qemu_enable_pseudo_encoding,
	vnc_qemu_handle_message,
	NULL,								// close
	NULL,								// usage
	NULL,								// processArgument
	NULL,								// next
};

static void vnc_pointer_callback(int button_mask, int x, int y, rfbClientPtr cl)
{
#if SDL_VERSION_ATLEAST(3, 0, 0)
    if (NSInputPhaseEnabled()) {
        std::lock_guard<std::mutex> lock(ns_phase_mutex);
        ns_phase_transport.pointer(ns_phase_client(cl));
    }
#endif
	/* VNC coordinates = Mac screen coordinates.
	   The VNC framebuffer IS the Mac framebuffer, same resolution. The SDL
	   consumer routes this through the startup-selected USB or ADB transport. */
	vnc_push_pointer_motion(x, y);
	fprintf(stderr, "mouse: move(%d,%d)\n", x, y);
	/* Mouse events handled via SDL event queue (vnc_push_pointer_motion above) */

	const int previous = vnc_pointer_buttons;
	vnc_pointer_buttons = button_mask;

	const int transitions[] = {1, 2, 4};
	const Uint8 mapped[] = {SDL_BUTTON_LEFT, SDL_BUTTON_MIDDLE, SDL_BUTTON_RIGHT};
	for (size_t i = 0; i < 3; ++i) {
		const bool was_down = (previous & transitions[i]) != 0;
		const bool now_down = (button_mask & transitions[i]) != 0;
		if (was_down != now_down) {
			vnc_push_pointer_button(mapped[i], now_down, x, y);
		}
	}

	if ((button_mask & 8) && !(previous & 8))
		vnc_push_wheel(1);
	if ((button_mask & 16) && !(previous & 16))
		vnc_push_wheel(-1);
}

static inline Uint32 read_surface_pixel(const uint8_t *pixels, int pitch, int bpp, int x, int y)
{
	const uint8_t *p = pixels + y * pitch + x * bpp;

	switch (bpp) {
		case 1:
			return *p;
		case 2: {
			uint16_t v;
			memcpy(&v, p, sizeof(v));
			return v;
		}
		case 3:
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
			return (p[0] << 16) | (p[1] << 8) | p[2];
#else
			return p[0] | (p[1] << 8) | (p[2] << 16);
#endif
		case 4: {
			uint32_t v;
			memcpy(&v, p, sizeof(v));
			return v;
		}
		default:
			return 0;
	}
}

static inline void decode_mask(Uint32 mask, Uint8 &shift, Uint8 &bits)
{
	shift = 0;
	bits = 0;
	if (!mask)
		return;

	Uint32 m = mask;
	while (!(m & 1)) {
		m >>= 1;
		shift++;
	}
	while (m & 1) {
		m >>= 1;
		bits++;
	}
}

static inline Uint8 scale_component_to_u8(Uint32 value, Uint8 bits)
{
	if (bits == 0)
		return 0;
	if (bits >= 8)
		return static_cast<Uint8>(value >> (bits - 8));

	const Uint32 maxv = (1u << bits) - 1u;
	return static_cast<Uint8>((value * 255u + (maxv / 2u)) / maxv);
}

// Convert a snapshot region to RGBA32 in vnc_framebuffer.
// Called on the VNC background thread — no SDL surface access, only our snapshot buffer.
static void vnc_convert_region(const SDL_Rect &rect, int bpp, int pitch,
							   Uint32 rmask, Uint32 gmask, Uint32 bmask,
							   VNCSourceByteOrder source_byte_order,
							   const uint8_t *src_pixels)
{
	/* WHY masks alone are insufficient for SDL3 NewWorld: before the authentic
	 * ATI scanout takes ownership, host_surface wraps big-endian guest words
	 * while carrying the same high-byte-R masks later used by the true
	 * RRGGBBAA ATI staging surface. Native presentation distinguishes those
	 * contracts and byte-swaps only the former. VNC receives that decision
	 * explicitly instead of guessing from identical masks; for RGBA output the
	 * guest-word conversion is exactly an outer-component exchange. */
	// Fast path: source is ARGB8888 or XRGB8888 with standard masks
	// (the VNC framebuffer wants R, G, B, 0xFF byte order)
	const bool is_argb8888 = (bpp == 4 &&
		((rmask == 0x00FF0000 && gmask == 0x0000FF00 && bmask == 0x000000FF) ||
		 (rmask == 0x000000FF && gmask == 0x0000FF00 && bmask == 0x00FF0000)));

	if (is_argb8888 && rmask == 0x00FF0000) {
		// Source is XRGB8888 (or ARGB8888): bytes are B, G, R, A in little-endian memory
		// We need R, G, B, 0xFF
		for (int y = rect.y; y < rect.y + rect.h; ++y) {
			const uint32_t *src_row = reinterpret_cast<const uint32_t *>(src_pixels + y * pitch) + rect.x;
			uint8_t *dst_row = vnc_framebuffer.data() + (static_cast<size_t>(y) * vnc_width + rect.x) * 4;
			for (int x = 0; x < rect.w; ++x) {
				const uint32_t px = src_row[x];
				const VNCRgb ordered = vnc_order_rgb((px >> 16) & 0xFF,
					(px >> 8) & 0xFF, px & 0xFF, source_byte_order);
				dst_row[0] = ordered.red;
				dst_row[1] = ordered.green;
				dst_row[2] = ordered.blue;
				dst_row[3] = 0xFF;
				dst_row += 4;
			}
		}
	} else if (is_argb8888 && rmask == 0x000000FF) {
		// Source is XBGR8888 (or ABGR8888): bytes are R, G, B, A in little-endian memory
		for (int y = rect.y; y < rect.y + rect.h; ++y) {
			const uint32_t *src_row = reinterpret_cast<const uint32_t *>(src_pixels + y * pitch) + rect.x;
			uint8_t *dst_row = vnc_framebuffer.data() + (static_cast<size_t>(y) * vnc_width + rect.x) * 4;
			for (int x = 0; x < rect.w; ++x) {
				const uint32_t px = src_row[x];
				const VNCRgb ordered = vnc_order_rgb(px & 0xFF,
					(px >> 8) & 0xFF, (px >> 16) & 0xFF, source_byte_order);
				dst_row[0] = ordered.red;
				dst_row[1] = ordered.green;
				dst_row[2] = ordered.blue;
				dst_row[3] = 0xFF;
				dst_row += 4;
			}
		}
	} else {
		// Generic slow path for non-32bpp or unusual masks
		Uint8 rshift = 0, gshift = 0, bshift = 0;
		Uint8 rbits = 0, gbits = 0, bbits = 0;
		decode_mask(rmask, rshift, rbits);
		decode_mask(gmask, gshift, gbits);
		decode_mask(bmask, bshift, bbits);

		for (int y = rect.y; y < rect.y + rect.h; ++y) {
			for (int x = rect.x; x < rect.x + rect.w; ++x) {
				const Uint32 pixel = read_surface_pixel(src_pixels, pitch, bpp, x, y);
				const Uint32 rv = (rmask != 0) ? ((pixel & rmask) >> rshift) : 0;
				const Uint32 gv = (gmask != 0) ? ((pixel & gmask) >> gshift) : 0;
				const Uint32 bv = (bmask != 0) ? ((pixel & bmask) >> bshift) : 0;
				const Uint8 r = scale_component_to_u8(rv, rbits);
				const Uint8 g = scale_component_to_u8(gv, gbits);
				const Uint8 b = scale_component_to_u8(bv, bbits);
				const VNCRgb ordered = vnc_order_rgb(r, g, b,
					bpp == 4 ? source_byte_order : VNC_SOURCE_SURFACE_MASKS);

				const size_t dest = (static_cast<size_t>(y) * vnc_width + x) * 4;
				vnc_framebuffer[dest + 0] = ordered.red;
				vnc_framebuffer[dest + 1] = ordered.green;
				vnc_framebuffer[dest + 2] = ordered.blue;
				vnc_framebuffer[dest + 3] = 0xFF;
			}
		}
	}
}

// Background VNC thread: waits for new frames and processes them
static int vnc_thread_func(void *arg)
{
	VNCWorkerState *ctx = static_cast<VNCWorkerState *>(arg);
	rfbScreenInfoPtr worker_server = ctx ? ctx->server : vnc_server;
	SDL_mutex *worker_mutex = ctx ? ctx->mutex : vnc_mutex;
	SDL_mutex *worker_server_mutex = ctx ? ctx->server_mutex : vnc_server_mutex;
	SDL_cond *worker_cond = ctx ? ctx->cond : vnc_cond;
	/* #863 diagnostic counterpart to video_sdl3.cpp's BAR0/staging hashes.
	 * The historical R100 flag/prefix is retained for boot-script compatibility,
	 * but this measures the adapter-neutral xRGB presentation path. VNC owns
	 * private snapshot and RGBA buffers with different byte contracts, so
	 * normalize both before comparing them with the presentation hashes. */
	static const SDL_Rect artifact_rects[2] = {{335, 68, 32, 45}, {333, 169, 26, 61}};
	static std::atomic<unsigned> artifact_lines{0};
	static uint64_t last_snapshot[2] = {UINT64_MAX, UINT64_MAX};
	static uint64_t last_framebuffer[2] = {UINT64_MAX, UINT64_MAX};
	auto probe_enabled = []() {
		const char *v = getenv("NS_R100_ARTIFACT_PIPELINE_HASH");
		return v && v[0] && v[0] != '0';
	};
	auto hash_bytes = [](uint64_t hash, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
		const uint8_t bytes[4] = {r, g, b, a};
		for (unsigned i = 0; i < 4; ++i) {
			hash ^= bytes[i];
			hash *= UINT64_C(1099511628211);
		}
		return hash;
	};
	auto hash_framebuffer_rect = [&](const SDL_Rect &box) {
		uint64_t hash = UINT64_C(1469598103934665603);
		if (box.x < 0 || box.y < 0 || box.x + box.w > vnc_width ||
		    box.y + box.h > vnc_height)
			return UINT64_C(0);
		for (int y = box.y; y < box.y + box.h; ++y)
			for (int x = box.x; x < box.x + box.w; ++x) {
				const size_t p = ((size_t)y * vnc_width + x) * 4;
				hash = hash_bytes(hash, vnc_framebuffer[p], vnc_framebuffer[p + 1],
				                  vnc_framebuffer[p + 2], vnc_framebuffer[p + 3]);
			}
		return hash;
	};
	auto hash_snapshot_rect = [&](const SDL_Rect &box, int bpp, int pitch,
		Uint32 rmask, Uint32 gmask, Uint32 bmask, VNCSourceByteOrder order) {
		uint64_t hash = UINT64_C(1469598103934665603);
		if (bpp != 4 || order != VNC_SOURCE_SURFACE_MASKS || !rmask || !gmask || !bmask ||
		    box.x < 0 || box.y < 0 || box.x + box.w > vnc_width ||
		    box.y + box.h > vnc_height)
			return UINT64_C(0);
		for (int y = box.y; y < box.y + box.h; ++y)
			for (int x = box.x; x < box.x + box.w; ++x) {
				uint32_t pixel;
				memcpy(&pixel, vnc_snapshot.data() + (size_t)y * pitch + (size_t)x * 4, 4);
				const uint8_t r = (uint8_t)((pixel & rmask) >> __builtin_ctz(rmask));
				const uint8_t g = (uint8_t)((pixel & gmask) >> __builtin_ctz(gmask));
				const uint8_t b = (uint8_t)((pixel & bmask) >> __builtin_ctz(bmask));
				hash = hash_bytes(hash, r, g, b, 0xff);
			}
		return hash;
	};
	auto hash_snapshot_frame = [&](int bpp, int pitch, Uint32 rmask,
		Uint32 gmask, Uint32 bmask, VNCSourceByteOrder order, bool &valid) {
		valid = vnc_width > 0 && vnc_height > 0 && bpp > 0 && pitch > 0 &&
			rmask != 0 && gmask != 0 && bmask != 0 &&
			vnc_snapshot.size() >= (size_t)pitch * (size_t)vnc_height;
		if (!valid)
			return UINT64_C(0);
		Uint8 rshift = 0, gshift = 0, bshift = 0;
		Uint8 rbits = 0, gbits = 0, bbits = 0;
		decode_mask(rmask, rshift, rbits);
		decode_mask(gmask, gshift, gbits);
		decode_mask(bmask, bshift, bbits);
		uint64_t hash = NSATIFrameLifecycleHashDimensions(
			(uint32)vnc_width, (uint32)vnc_height);
		for (int y = 0; y < vnc_height; ++y)
			for (int x = 0; x < vnc_width; ++x) {
				const Uint32 pixel = read_surface_pixel(
					vnc_snapshot.data(), pitch, bpp, x, y);
				const VNCRgb rgb = vnc_order_rgb(
					scale_component_to_u8((pixel & rmask) >> rshift, rbits),
					scale_component_to_u8((pixel & gmask) >> gshift, gbits),
					scale_component_to_u8((pixel & bmask) >> bshift, bbits),
					bpp == 4 ? order : VNC_SOURCE_SURFACE_MASKS);
				for (uint8_t byte : {rgb.red, rgb.green, rgb.blue}) {
					hash ^= byte;
					hash *= UINT64_C(1099511628211);
				}
			}
		return hash;
	};
	auto log_hash = [&](const char *stage, uint64_t generation, int box,
		uint64_t hash, uint64_t last[2], const SDL_Rect &dirty) {
		if (hash == last[box])
			return;
		last[box] = hash;
		if (artifact_lines.fetch_add(1, std::memory_order_relaxed) >= 256)
			return;
		fprintf(stderr, "[R100-PIPE] gen=%llu %s box=%c hash=%016llx dirty=%d,%d,%dx%d\n",
			(unsigned long long)generation, stage, (char)('A' + box),
			(unsigned long long)hash,
			dirty.x, dirty.y, dirty.w, dirty.h);
	};

	while (!vnc_thread_quit.load(std::memory_order_acquire)) {
		bool have_frame = false;
		SDL_Rect rect = {0, 0, 0, 0};
		int bpp = 0;
		int pitch = 0;
		Uint32 rmask = 0;
		Uint32 gmask = 0;
		Uint32 bmask = 0;
		VNCSourceByteOrder source_byte_order = VNC_SOURCE_SURFACE_MASKS;
		uint64_t refresh_generation = 0;

		SDL_LockMutex(worker_mutex);
		if (!vnc_pending_frame && !vnc_thread_quit.load(std::memory_order_relaxed))
			SDL_CondWaitTimeout(worker_cond, worker_mutex, 16);  // Idle protocol service; frames signal sooner.
		const uint64_t frame_resize_generation = vnc_resize_generation;

		if (vnc_thread_quit.load(std::memory_order_relaxed)) {
			SDL_UnlockMutex(worker_mutex);
			break;
		}

		if (vnc_pending_frame) {
			have_frame = true;
			rect = vnc_pending_rect;
			bpp = vnc_snapshot_bpp;
			pitch = vnc_snapshot_pitch;
			rmask = vnc_snapshot_rmask;
			gmask = vnc_snapshot_gmask;
			bmask = vnc_snapshot_bmask;
			source_byte_order = vnc_snapshot_source_byte_order;
			refresh_generation = vnc_pending_refresh_generation;
			const SDL_Rect generation_rect = vnc_pending_generation_rect;
			vnc_pending_frame = false;

			if (rect.w > 0 && rect.h > 0) {
				if (probe_enabled()) {
					for (int i = 0; i < 2; ++i)
						log_hash("vnc-snapshot", refresh_generation, i,
							hash_snapshot_rect(artifact_rects[i], bpp, pitch,
								rmask, gmask, bmask, source_byte_order),
							last_snapshot, rect);
				}
				bool snapshot_valid = false;
				const uint64_t snapshot_hash = vnc_frame_lifecycle_enabled
					? hash_snapshot_frame(bpp, pitch, rmask, gmask, bmask,
						source_byte_order, snapshot_valid)
					: UINT64_C(0);
				if (vnc_frame_lifecycle_enabled)
					NSATIFrameLifecycleFullStage(refresh_generation,
						NS_ATI_FRAME_FULL_VNC_SNAPSHOT,
						(uint32)vnc_width, (uint32)vnc_height,
						snapshot_hash, snapshot_valid);
				vnc_convert_region(rect, bpp, pitch, rmask, gmask, bmask,
				                  source_byte_order, vnc_snapshot.data());
				vnc_ati_watch_framebuffer_stage(refresh_generation, generation_rect);
				if (vnc_frame_lifecycle_enabled) {
					const bool framebuffer_valid = vnc_width > 0 && vnc_height > 0 &&
						vnc_framebuffer.size() == (size_t)vnc_width *
						(size_t)vnc_height * 4u;
					NSATIFrameLifecycleFullStage(refresh_generation,
						NS_ATI_FRAME_FULL_VNC_FRAMEBUFFER,
						(uint32)vnc_width, (uint32)vnc_height,
						framebuffer_valid ? vnc_frame_rgb_hash() : UINT64_C(0),
						framebuffer_valid);
				}
				/* Publish only after both canonical VNC stages. displayHook may run
				 * immediately after rfbMarkRectAsModified and must never observe a
				 * half-populated lifecycle record for this exact generation. */
				vnc_published_refresh_generation = refresh_generation;
				if (probe_enabled()) {
					for (int i = 0; i < 2; ++i)
						log_hash("vnc-framebuffer", refresh_generation, i,
							hash_framebuffer_rect(artifact_rects[i]),
							last_framebuffer, rect);
				}
				have_frame = true;
			}
		}
		SDL_UnlockMutex(worker_mutex);

		if (worker_server_mutex)
			SDL_LockMutex(worker_server_mutex);
		if (have_frame && frame_resize_generation == vnc_resize_generation) {
			rfbMarkRectAsModified(worker_server, rect.x, rect.y, rect.x + rect.w, rect.y + rect.h);
		}

		// Service queued ordinary input without an idle wait per message. The
		// bounded batch returns here for the next frame and shutdown check.
		ns_m18_vnc_process_event_batch(worker_server, vnc_thread_quit);
		if (worker_server_mutex)
			SDL_UnlockMutex(worker_server_mutex);
	}
	return 0;
}

static void vnc_shutdown_server()
{
	std::lock_guard<std::recursive_mutex> reconfig_lock(vnc_reconfig_mutex);
	SDL_Thread *thread_to_join = NULL;
	VNCWorkerState *ctx_to_destroy = NULL;
	SDL_cond *cond_to_destroy = NULL;
	SDL_mutex *mutex_to_destroy = NULL;
	SDL_mutex *server_mutex_to_destroy = NULL;
	rfbScreenInfoPtr server_to_destroy = NULL;

	{
		std::lock_guard<std::mutex> lifecycle_lock(vnc_lifecycle_mutex);
		thread_to_join = vnc_thread;
		ctx_to_destroy = vnc_worker_ctx;
		cond_to_destroy = vnc_cond;
		mutex_to_destroy = vnc_mutex;
		server_mutex_to_destroy = vnc_server_mutex;
		server_to_destroy = vnc_server;

		vnc_thread = NULL;
		vnc_worker_ctx = NULL;
		vnc_cond = NULL;
		vnc_mutex = NULL;
		vnc_server_mutex = NULL;
		vnc_server = NULL;

		if (thread_to_join) {
			vnc_thread_quit.store(true, std::memory_order_release);
			if (cond_to_destroy)
				SDL_CondSignal(cond_to_destroy);
		}
	}

	if (thread_to_join)
		SDL_WaitThread(thread_to_join, NULL);
	delete ctx_to_destroy;
	if (cond_to_destroy) SDL_DestroyCond(cond_to_destroy);
	if (mutex_to_destroy) SDL_DestroyMutex(mutex_to_destroy);
	if (server_mutex_to_destroy) SDL_DestroyMutex(server_mutex_to_destroy);

	if (server_to_destroy) {
		rfbShutdownServer(server_to_destroy, TRUE);
		rfbScreenCleanup(server_to_destroy);
	}
	vnc_framebuffer.clear();
	vnc_snapshot.clear();
	vnc_width = 0;
	vnc_height = 0;
	vnc_published_refresh_generation = 0;
}

/* The private framebuffer's exact pixel layout; see the WHY at its call site
 * in vnc_ensure_server(). Shared with vnc_resize_in_place(), because
 * rfbNewFramebuffer() resets serverFormat to libvncserver's defaults. */
static void vnc_apply_server_format(rfbScreenInfoPtr screen)
{
	screen->serverFormat.bitsPerPixel = 32;
	screen->serverFormat.depth = 24;
	screen->serverFormat.bigEndian = FALSE;
	screen->serverFormat.trueColour = TRUE;
	screen->serverFormat.redMax = 255;
	screen->serverFormat.greenMax = 255;
	screen->serverFormat.blueMax = 255;
	screen->serverFormat.redShift = 0;
	screen->serverFormat.greenShift = 8;
	screen->serverFormat.blueShift = 16;
}

/* #2660: resize the framebuffer without dropping clients. The native ATI
 * path now resizes its host surface whenever the guest changes mode (the boot
 * takeover alone can do so twice). Rebuilding the server for that closed every
 * connection: the SiliconSheep Console showed "failed" and reconnected 1.5 s
 * later, and a harness's single vncdotool session died outright (its reactor
 * cannot restart). rfbNewFramebuffer() instead sends the DesktopSize
 * pseudo-encoding, which noVNC and vncdotool both request.
 *
 * Only the worker-thread configuration is resized in place, because only there
 * can vnc_server_mutex exclude libvncserver from the buffers being replaced;
 * a pixel-format (bpp) change still takes the full rebuild. */
static bool vnc_resize_in_place(int width, int height, int bpp, int pitch)
{
	if (!vnc_server || !vnc_thread || !vnc_mutex || !vnc_server_mutex ||
	    width <= 0 || height <= 0 || pitch <= 0 || bpp != vnc_snapshot_bpp)
		return false;
	SDL_LockMutex(vnc_server_mutex);
	SDL_LockMutex(vnc_mutex);
	const bool size_changed = width != vnc_width || height != vnc_height;
	vnc_framebuffer.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);
	vnc_snapshot.assign(static_cast<size_t>(height) * static_cast<size_t>(pitch), 0);
	vnc_width = width;
	vnc_height = height;
	vnc_snapshot_pitch = pitch;
	vnc_pending_frame = false;
	vnc_pending_rect = {0, 0, 0, 0};
	++vnc_resize_generation;
	if (size_changed) {
		rfbNewFramebuffer(vnc_server, reinterpret_cast<char *>(vnc_framebuffer.data()),
		                  width, height, 8, 3, 4);
		/* rfbNewFramebuffer re-initialised serverFormat and re-derived each
		 * client's translation from that default; restore ours and re-derive
		 * again, or every client would decode red and blue swapped. */
		vnc_apply_server_format(vnc_server);
		rfbClientIteratorPtr it = rfbGetClientIterator(vnc_server);
		rfbClientPtr cl;
		while ((cl = rfbClientIteratorNext(it)) != NULL)
			rfbSetTranslateFunction(cl);
		rfbReleaseClientIterator(it);
	} else {
		vnc_server->frameBuffer = reinterpret_cast<char *>(vnc_framebuffer.data());
	}
	/* The new buffer is zeroed; the caller's update must repaint everything. */
	vnc_full_update_pending = true;
	SDL_UnlockMutex(vnc_mutex);
	SDL_UnlockMutex(vnc_server_mutex);
	fprintf(stderr, "[VNC] framebuffer resized in place: %dx%d pitch=%d "
	        "(clients kept; DesktopSize sent)\n", width, height, pitch);
	return true;
}

static bool vnc_ensure_server(int width, int height, int bpp, int pitch)
{
	std::lock_guard<std::recursive_mutex> reconfig_lock(vnc_reconfig_mutex);
	vnc_frame_lifecycle_init();
	if (!vnc_enabled)
		return false;

	{
		std::lock_guard<std::mutex> lifecycle_lock(vnc_lifecycle_mutex);
		if (vnc_server && vnc_width == width && vnc_height == height &&
			vnc_snapshot_bpp == bpp && vnc_snapshot_pitch == pitch)
			return true;

		if (vnc_resize_in_place(width, height, bpp, pitch))
			return true;
	}

	/* A resolution change lands here and rebuilds the server against a ZEROED framebuffer, and
	 * nothing else repaints it. VNCServerUpdate is told what changed by its caller, so a settled
	 * Mac OS desktop after a mode switch dirties nothing and the viewer keeps showing an empty
	 * screen -- measured still blank after 60s, having recovered in 3.3s on an earlier run only
	 * because something happened to dirty a region. It reads WHITE rather than black because the
	 * zeroed buffer has alpha 0 and composites against whatever is behind it.
	 *
	 * vnc_snapshot is a staging buffer, NOT a change detector, so clearing it does not imply a
	 * full update either. Demand one explicitly. The next update is the same call that got us
	 * here, and it already holds a live surface. */
	vnc_full_update_pending = true;

	vnc_shutdown_server();

	if (width <= 0 || height <= 0)
		return false;

	vnc_width = width;
	vnc_height = height;
	vnc_snapshot_bpp = bpp;
	vnc_snapshot_pitch = pitch;
	vnc_framebuffer.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);
	vnc_snapshot.assign(static_cast<size_t>(height) * static_cast<size_t>(pitch), 0);

	char arg0[] = "SheepShaver";
	char *argv[] = { arg0 };
	int argc = 1;
	rfbScreenInfoPtr new_server = rfbGetScreen(&argc, argv, width, height, 8, 3, 4);
	if (!new_server) {
		printf("WARNING: Failed to initialize libvncserver instance\n");
		vnc_framebuffer.clear();
		vnc_snapshot.clear();
		vnc_width = 0;
		vnc_height = 0;
		return false;
	}
	// The scheduler bounds separate library passes; eager draining inside one
	// pass would defeat frame/shutdown fairness under continuous input.
	new_server->handleEventsEagerly = FALSE;

	// The VNC desktop name is what the viewer shows in its title bar.  BasiliskII was
	// RETIRED from this repo (PR #1, commit d812a258) -- a "BasiliskII" title on a
	// SheepShaver session is just confusing to anyone screenshotting a boot.
	new_server->desktopName = const_cast<char *>("SheepShaver");
	new_server->alwaysShared = TRUE;
	new_server->autoPort = FALSE;
	new_server->port = vnc_port;
	/* WHY this overrides rfbGetScreen's defaults: vnc_convert_region() packs
	 * each pixel as byte-addressed R,G,B,0xff, whose little-endian numeric form
	 * is 0xffBBGGRR. noVNC 1.7 requests this same 32-bpp/depth-24 little-endian
	 * format (R/G/B shifts 0/8/16). Describing our private buffer exactly lets
	 * LibVNCServer use its no-translation path; the default host-endian XRGB
	 * shifts reinterpret byte 0 as blue and turn the blue Finder palette red.
	 * Do not compensate by swapping the already-correct SDL RRGGBBAA staging
	 * pixels: shared/include/ati_scanout.h tests that separate source contract. */
	vnc_apply_server_format(new_server);
	/* SiliconSheep assigns one unauthenticated VNC endpoint per local VM for
	 * screenshots, packaged acceptance, and the #570 Console transport.  It is
	 * a process-local integration seam, never a LAN remote-access service. */
	new_server->listenInterface = htonl(INADDR_LOOPBACK);
	/* Use the explicit IPv4 loopback endpoint above rather than also opening
	 * libvncserver's default IPv6 wildcard listener. */
	new_server->ipv6port = 0;
	new_server->frameBuffer = reinterpret_cast<char *>(vnc_framebuffer.data());
	new_server->kbdAddEvent = vnc_keyboard_callback;
	new_server->ptrAddEvent = vnc_pointer_callback;
	#if SDL_VERSION_ATLEAST(3, 0, 0)
    if (NSInputPhaseEnabled()) {
        if (!ns_phase_event) {
            const char *run=getenv("NS_INPUT_PHASE_RUN");
            memcpy(ns_phase_run,run,32);
            ns_phase_event=SDL_RegisterEvents(1);
            if (!ns_phase_event) ns_phase_transport.fail("register-events");
        }
        new_server->newClientHook=vnc_frame_new_client;
        new_server->setXCutText=vnc_frame_cut_text;
        fprintf(stderr,"[INPUT-PHASE] armed run=%s records=4096 phases=32 lane=SDL3-hardware-ADB\n",ns_phase_run);
    }
#endif
    if (vnc_frame_lifecycle_enabled) {
		new_server->newClientHook = vnc_frame_new_client;
		new_server->setXCutText = vnc_frame_cut_text;
		new_server->displayHook = vnc_frame_display;
		new_server->displayFinishedHook = vnc_frame_display_finished;
	}
	vnc_pointer_x = 0;
	vnc_pointer_y = 0;
	vnc_pointer_buttons = 0;
	vnc_mod_state = KMOD_NONE;

	/* Register before rfbInitServer so the first client's SetEncodings — noVNC
	 * asks for this encoding unconditionally — already finds the handler. */
	rfbRegisterProtocolExtension(&vnc_qemu_extension);

	rfbInitServer(new_server);
	printf("VNC server enabled on port %d (%dx%d)\n", vnc_port, width, height);
	fprintf(stderr, "[input] VNC QEMU extended key event offered — physical key positions\n");

	// Start background VNC thread and publish server/locks atomically under vnc_lifecycle_mutex.
	SDL_mutex *new_mutex = SDL_CreateMutex();
	SDL_mutex *new_server_mutex = SDL_CreateMutex();
	SDL_cond *new_cond = SDL_CreateCond();
	if (!new_mutex || !new_cond) {
		printf("WARNING: Failed to initialize VNC thread synchronization, using synchronous VNC updates\n");
		if (new_cond) { SDL_DestroyCond(new_cond); new_cond = NULL; }
		if (new_mutex) { SDL_DestroyMutex(new_mutex); new_mutex = NULL; }
	}
	{
		std::lock_guard<std::mutex> lifecycle_lock(vnc_lifecycle_mutex);
		vnc_server = new_server;
		vnc_mutex = new_mutex;
		vnc_server_mutex = new_server_mutex;
		vnc_cond = new_cond;
		vnc_thread_quit.store(false, std::memory_order_release);
		vnc_pending_frame = false;
		if (vnc_mutex && vnc_cond) {
			VNCWorkerState *ctx = new VNCWorkerState{new_server, new_mutex, new_server_mutex, new_cond};
			vnc_thread = SDL_CreateThread(vnc_thread_func, "VNCThread", ctx);
			if (!vnc_thread) {
				delete ctx;
				printf("WARNING: Failed to create VNC background thread, using synchronous VNC updates\n");
			} else {
				vnc_worker_ctx = ctx;
			}
		}
	}

	return true;
}
#endif

}

void VNCServerSetWindow(SDL_Window *window)
{
#ifdef HAVE_LIBVNCSERVER
	vnc_window_id = window ? SDL_GetWindowID(window) : 0;
#else
	(void)window;
#endif
}

bool VNCInputPhaseMarker(const SDL_Event &event) {
#if defined(HAVE_LIBVNCSERVER) && SDL_VERSION_ATLEAST(3, 0, 0)
    if (!NSInputPhaseEnabled() || !ns_phase_event || event.type!=ns_phase_event) return false;
    // The transport mutex is never held while taking mouse_lock. Snapshot
    // serialization likewise happens after both locks have been released.
    NSInputPhaseSnapshot snapshot{}; NSInputPhaseSnapshotRead(&snapshot);
    ns_input_phase::Receipt receipt;
    {
        std::lock_guard<std::mutex> lock(ns_phase_mutex);
        receipt=ns_phase_transport.consume_marker(
            static_cast<ns_input_phase::Record *>(event.user.data1),snapshot);
    }
    const auto &r=receipt.marker; const auto &s=receipt.snapshot;
    fprintf(stderr,"[INPUT-PHASE] receipt run=%s kind=%u tx=%llu client=%llu source=%llu client_source=%llu watermark=%llu keys=%llu pointers=%llu consumer=%llu endpoint=%s status=%s A=%llu E=%llu D=%llu O=%llu R=%llu P=%u held=%u hardware=%u valid=%u talk=%llu epoch=%llu ordinal=%llu\n",
        ns_phase_run,(unsigned)r.kind,(unsigned long long)r.transaction,
        (unsigned long long)r.client,(unsigned long long)r.sequence,
        (unsigned long long)r.client_sequence,(unsigned long long)receipt.watermark,
        (unsigned long long)r.keys,(unsigned long long)r.pointers,
        (unsigned long long)receipt.consumed,*r.endpoint?r.endpoint:"-",receipt.status,
        (unsigned long long)s.a,(unsigned long long)s.e,(unsigned long long)s.d,
        (unsigned long long)s.o,(unsigned long long)s.r,s.p,s.held,s.hardware,s.valid,
        (unsigned long long)s.talk,(unsigned long long)s.epoch,(unsigned long long)s.ordinal);
    return true;
#else
    (void)event; return false;
#endif
}
void VNCInputPhaseKey(const SDL_Event &event,bool translated) {
#if defined(HAVE_LIBVNCSERVER) && SDL_VERSION_ATLEAST(3, 0, 0)
    if (!NSInputPhaseEnabled()) return;
    std::lock_guard<std::mutex> lock(ns_phase_mutex);
    if (event.key.which!=(SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID) {
        if (ns_phase_transport.consumer_active || ns_phase_transport.source_active)
            ns_phase_transport.fail("local-key");
    } else ns_phase_transport.consume_key((uint32_t)event.key.key,
                event.type==SDL_EVENT_KEY_DOWN,translated);
#else
    (void)event; (void)translated;
#endif
}
void VNCInputPhaseForeign() {
#if defined(HAVE_LIBVNCSERVER) && SDL_VERSION_ATLEAST(3, 0, 0)
    if (!NSInputPhaseEnabled()) return;
    std::lock_guard<std::mutex> lock(ns_phase_mutex);
    if (ns_phase_transport.consumer_active || ns_phase_transport.source_active)
        ns_phase_transport.fail("local-or-wheel-input");
#endif
}

void VNCServerInitFromPrefs()
{
	vnc_enabled = PrefsFindBool("vncserver");
	const char *vnc_macos_mods = getenv("NS_VNC_MACOS_MODIFIERS");
	if (vnc_macos_mods && vnc_macos_mods[0] != '\0') {
		vnc_siliconsheep_macos_modifiers = strcmp(vnc_macos_mods, "1") == 0;
	} else {
		const char *console_owner = getenv("NS_SILICONSHEEP_CONSOLE");
		vnc_siliconsheep_macos_modifiers =
			console_owner && console_owner[0] != '\0' && strcmp(console_owner, "0") != 0;
	}
	if (vnc_enabled && vnc_siliconsheep_macos_modifiers)
		fprintf(stderr, "[input] VNC modifier profile=SiliconSheep macOS host\n");
	const int configured_port = PrefsFindInt32("vncport");
	if (configured_port > 0 && configured_port <= 65535)
		vnc_port = configured_port;
	else
		vnc_port = 5900;

	/* I1/I2 mouse-position history (2026-07-23): I1 forced VNC pointer input onto
	 * adb.cpp's RELATIVE-motion path as a workaround, having found that ABSOLUTE mode's
	 * CursorDeviceDispatch/Execute68k updates never became visible to the guest. I2
	 * root-caused WHY: on the HEAVY path those writes (and the classic WriteMacInt16
	 * fallback) only ever reach the PLAIN NATMEM view, while the DR/QuickDraw reads 68k
	 * low memory through a separate EMU-base view (main_unix.cpp's
	 * ns_m18_build_natmem_emu) -- a split that affects BOTH modes equally, so forcing
	 * relative mode was never the fix. The real fix is in adb.cpp's absolute-mouse block
	 * (mirrors MTemp/RawMouse/CrsrNew into the EMU view, gated by
	 * NS_M18_ADB_EMU_LOWMEM). Reverted the forcing here -- VNC pointer input now uses
	 * the default absolute mode again (mouse_grabbed=false -> ADBSetRelMouseMode(false)
	 * via adapt_to_video_mode(), untouched), matching the classic ungrabbed path exactly.
	 * The delta-clamp/drain fix in adb.cpp's relative-mode loop stays -- it's a real,
	 * general correctness fix independent of which mode VNC ends up using. */

#ifndef HAVE_LIBVNCSERVER
	if (vnc_enabled && !vnc_warned_unavailable) {
		printf("WARNING: vncserver=true but this build was made without libvncserver support\n");
		vnc_warned_unavailable = true;
	}
#endif
}

void VNCServerShutdown()
{
#ifdef HAVE_LIBVNCSERVER
    // Join the existing VNC owner first. No observer lock is held while waiting,
    // and late producer/disconnect failures must precede the terminal receipt.
    vnc_shutdown_server();
#endif
#if defined(HAVE_LIBVNCSERVER) && SDL_VERSION_ATLEAST(3, 0, 0)
    if (NSInputPhaseEnabled()) {
        const char *status; unsigned produced,consumed;
        {
            std::lock_guard<std::mutex> lock(ns_phase_mutex);
            if (ns_phase_transport.source_active || ns_phase_transport.consumer_active ||
                ns_phase_transport.used!=ns_phase_transport.read)
                ns_phase_transport.fail("shutdown-incomplete");
            if (ns_phase_transport.closed) return;
            ns_phase_transport.closed=true;
            status=ns_phase_transport.failure?ns_phase_transport.failure:"closed";
            produced=ns_phase_transport.used; consumed=ns_phase_transport.read;
        }
        fprintf(stderr,"[INPUT-PHASE] terminal run=%s status=%s produced=%u consumed=%u\n",
            ns_phase_run,status,produced,consumed);
    }
#endif
}

void VNCServerUpdate(SDL_Surface *surface, const SDL_Rect &updated_rect,
	VNCSourceByteOrder source_byte_order, uint64_t refresh_generation)
{
#ifdef HAVE_LIBVNCSERVER
	if (!vnc_enabled || !surface)
		return;

	// Don't access surfaces during video mode switch (prevents double-free/UAF)
	if (video_mode_changing.load(std::memory_order_acquire))
		return;

	std::lock_guard<std::recursive_mutex> reconfig_lock(vnc_reconfig_mutex);

	// Pixel format. SDL2: surface->format is a SDL_PixelFormat* struct. SDL3: it's an enum value
	// and the masks/bpp come from SDL_GetPixelFormatDetails().
	int bpp; Uint32 rmask, gmask, bmask;
#if SDL_VERSION_ATLEAST(3, 0, 0)
	const SDL_PixelFormatDetails *pfd = SDL_GetPixelFormatDetails(surface->format);
	if (!pfd)
		return;
	bpp = pfd->bytes_per_pixel; rmask = pfd->Rmask; gmask = pfd->Gmask; bmask = pfd->Bmask;
#else
	bpp = surface->format->BytesPerPixel; rmask = surface->format->Rmask;
	gmask = surface->format->Gmask; bmask = surface->format->Bmask;
#endif

	if (!vnc_ensure_server(surface->w, surface->h, bpp, surface->pitch))
		return;

	if (updated_rect.w <= 0 || updated_rect.h <= 0)
		return;

	// Use the actual dirty rect for VNC snapshot (not full surface).
	SDL_Rect clipped = updated_rect;
	if (clipped.x < 0) {
		clipped.w += clipped.x;
		clipped.x = 0;
	}
	if (clipped.y < 0) {
		clipped.h += clipped.y;
		clipped.y = 0;
	}
	clipped.w = std::min(clipped.w, surface->w - clipped.x);
	clipped.h = std::min(clipped.h, surface->h - clipped.y);
	if (clipped.w <= 0 || clipped.h <= 0)
		return;

	/* First update after the server was (re)created: repaint the whole surface, not just what
	 * the caller says changed. The new framebuffer is empty, so a partial rect would leave the
	 * rest of the screen blank until something else happened to dirty it -- which, on a settled
	 * desktop, may be never. */
	if (vnc_full_update_pending) {
		vnc_full_update_pending = false;
		clipped.x = 0;
		clipped.y = 0;
		clipped.w = surface->w;
		clipped.h = surface->h;
		fprintf(stderr, "[VNC] full repaint after framebuffer (re)create: %dx%d\n",
		        surface->w, surface->h);
	}

	// Snapshot the dirty region of the surface into our private buffer.
	// This is a fast memcpy per scanline — much cheaper than per-pixel conversion.
	const bool needs_lock = SDL_MUSTLOCK(surface) != 0;
#if SDL_VERSION_ATLEAST(3, 0, 0)
	if (needs_lock && !SDL_LockSurface(surface))	// SDL3: returns true on success
		return;
#else
	if (needs_lock && SDL_LockSurface(surface) != 0)
		return;
#endif

	if (!vnc_thread || !vnc_mutex || !vnc_cond) {
		const int row_bytes = clipped.w * bpp;
		for (int y = clipped.y; y < clipped.y + clipped.h; ++y) {
			const uint8_t *src = static_cast<const uint8_t *>(surface->pixels) + y * surface->pitch + clipped.x * bpp;
			uint8_t *dst = vnc_snapshot.data() + y * surface->pitch + clipped.x * bpp;
			memcpy(dst, src, row_bytes);
		}

		if (needs_lock)
			SDL_UnlockSurface(surface);

		vnc_convert_region(clipped, bpp, surface->pitch, rmask, gmask, bmask,
					   source_byte_order, vnc_snapshot.data());
		vnc_ati_watch_snapshot_stage(refresh_generation, clipped, bpp,
			surface->pitch, rmask, gmask, bmask, source_byte_order);
		vnc_ati_watch_framebuffer_stage(refresh_generation, clipped);
		vnc_published_refresh_generation = refresh_generation;
		rfbMarkRectAsModified(vnc_server, clipped.x, clipped.y, clipped.x + clipped.w, clipped.y + clipped.h);
		/* Do NOT call rfbProcessEvents here — the background thread handles it.
		 * Calling it from the main thread too causes double-delivery of keyboard events. */
		return;
	}

	// Snapshot and signal the VNC background thread under the same mutex.
	const int row_bytes = clipped.w * bpp;
	SDL_LockMutex(vnc_mutex);
	for (int y = clipped.y; y < clipped.y + clipped.h; ++y) {
		const uint8_t *src = static_cast<const uint8_t *>(surface->pixels) + y * surface->pitch + clipped.x * bpp;
		uint8_t *dst = vnc_snapshot.data() + y * surface->pitch + clipped.x * bpp;
		memcpy(dst, src, row_bytes);
	}
	vnc_ati_watch_snapshot_stage(refresh_generation, clipped, bpp,
		surface->pitch, rmask, gmask, bmask, source_byte_order);

	if (needs_lock)
		SDL_UnlockSurface(surface);

	/* A pending dirty rectangle can be coalesced only while its decoder
	 * contract is unchanged. At the pre-ATI -> ATI handoff, replacing the
	 * pending rectangle is safer than decoding old snapshot pixels as the new
	 * byte order; the next authentic dirty update fills the new contract. */
	const bool same_pixel_contract = vnc_snapshot_bpp == bpp &&
		vnc_snapshot_pitch == surface->pitch && vnc_snapshot_rmask == rmask &&
		vnc_snapshot_gmask == gmask && vnc_snapshot_bmask == bmask &&
		vnc_snapshot_source_byte_order == source_byte_order;
	vnc_snapshot_bpp = bpp;
	vnc_snapshot_pitch = surface->pitch;
	vnc_snapshot_rmask = rmask;
	vnc_snapshot_gmask = gmask;
	vnc_snapshot_bmask = bmask;
	vnc_snapshot_source_byte_order = source_byte_order;
	/* Coalescing retains the newest surface bytes, so retain the generation
	 * that produced those bytes too. Otherwise the worker can attribute a
	 * newer snapshot to the older dirty rectangle it replaced. */
	vnc_pending_refresh_generation = refresh_generation;
	/* A coalesced rectangle may include pixels copied by an older generation.
	 * Preserve the newest generation's own rectangle separately so its exact
	 * framebuffer sample never borrows those older bytes. */
	vnc_pending_generation_rect = clipped;
	// Merge with any existing pending rect
	if (vnc_pending_frame && same_pixel_contract &&
		vnc_pending_rect.w > 0 && vnc_pending_rect.h > 0) {
		int x1 = std::min((int)vnc_pending_rect.x, (int)clipped.x);
		int y1 = std::min((int)vnc_pending_rect.y, (int)clipped.y);
		int x2 = std::max(vnc_pending_rect.x + vnc_pending_rect.w, clipped.x + clipped.w);
		int y2 = std::max(vnc_pending_rect.y + vnc_pending_rect.h, clipped.y + clipped.h);
		vnc_pending_rect.x = x1;
		vnc_pending_rect.y = y1;
		vnc_pending_rect.w = x2 - x1;
		vnc_pending_rect.h = y2 - y1;
	} else {
		vnc_pending_rect = clipped;
	}
	vnc_pending_frame = true;
	SDL_CondSignal(vnc_cond);
	SDL_UnlockMutex(vnc_mutex);
#else
	(void)surface;
	(void)updated_rect;
#endif
}

void VNCServerProcessEvents()
{
#ifdef HAVE_LIBVNCSERVER
	// No-op: VNC events are now processed by the background thread
#endif
}

/*
 *  #636: cursor push. See vnc_server.h for why this exists.
 */

#ifdef HAVE_LIBVNCSERVER
/* Counters, reported at exit. The failure this guards against is silent: every call here
 * can succeed while a client that never negotiated the cursor pseudo-encoding shows
 * nothing, so "we sent it" and "they can render it" are counted separately. */
static std::atomic<uint64_t> vnc_cursor_images{0};
static std::atomic<uint64_t> vnc_cursor_positions{0};
static std::atomic<uint64_t> vnc_cursor_hidden{0};
static std::atomic<uint64_t> vnc_cursor_alloc_failed{0};
static bool vnc_cursor_report_armed = false;

static void vnc_cursor_report(void)
{
	const uint64_t imgs = vnc_cursor_images.load(std::memory_order_relaxed);
	const uint64_t pos = vnc_cursor_positions.load(std::memory_order_relaxed);
	if (!imgs && !pos) {
		fprintf(stderr, "[VNC-CURSOR] never pushed -- the guest never set a hardware "
		                "cursor (a measured zero, not a missing instrument)\n");
		return;
	}
	fprintf(stderr, "[VNC-CURSOR] pushed images=%llu positions=%llu hidden=%llu "
	        "alloc-failed=%llu\n",
	        (unsigned long long)imgs,
	        (unsigned long long)pos,
	        (unsigned long long)vnc_cursor_hidden.load(std::memory_order_relaxed),
	        (unsigned long long)vnc_cursor_alloc_failed.load(std::memory_order_relaxed));
}

static inline void vnc_cursor_arm_report(void)
{
	if (!vnc_cursor_report_armed) {
		vnc_cursor_report_armed = true;
		atexit(vnc_cursor_report);
	}
}

static void vnc_mark_cursor_moved(void)
{
	/* cursorX/Y alone does not make an RFB update pending. On an idle Finder the
	 * client then keeps the old overlay until unrelated framebuffer damage (a
	 * click) arrives. libvncserver owns delivery on its VNC thread; this only
	 * marks each connected client for its next requested update. */
	rfbClientIteratorPtr it = rfbGetClientIterator(vnc_server);
	if (it == NULL)
		return;
	rfbClientPtr cl;
	while ((cl = rfbClientIteratorNext(it)) != NULL) {
		/* The iterator protects client lifetime, not mutable update state. Pair
		 * the pending flag with libvncserver's update mutex and wake its output
		 * thread; otherwise this emulation-thread write races FB_UPDATE_PENDING. */
		LOCK(cl->updateMutex);
		cl->cursorWasMoved = TRUE;
		TSIGNAL(cl->updateCond);
		UNLOCK(cl->updateMutex);
	}
	rfbReleaseClientIterator(it);
}

#endif

void VNCServerSetCursorImage(const uint8 *image, const uint8 *mask,
	int w, int h, int hot_x, int hot_y)
{
#ifdef HAVE_LIBVNCSERVER
	if (!image || !mask || w <= 0 || h <= 0)
		return;
	std::lock_guard<std::mutex> lifecycle_lock(vnc_lifecycle_mutex);
	if (!vnc_server)
		return;
	vnc_cursor_arm_report();

	const size_t stride = (size_t)((w + 7) / 8);
	const size_t bytes = stride * (size_t)h;

	/* libvncserver frees source/mask itself when the cleanup flags are set, so these
	 * must be malloc'd (not new[]) and must not be shared with the caller's buffer --
	 * MacCursor is a static the guest keeps rewriting in place. */
	rfbCursorPtr c = (rfbCursorPtr)calloc(1, sizeof(rfbCursor));
	unsigned char *src = (unsigned char *)malloc(bytes);
	unsigned char *msk = (unsigned char *)malloc(bytes);
	if (!c || !src || !msk) {
		free(c); free(src); free(msk);
		vnc_cursor_alloc_failed.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	memcpy(src, image, bytes);
	memcpy(msk, mask, bytes);

	c->source = src;
	c->mask = msk;
	c->width = (unsigned short)w;
	c->height = (unsigned short)h;
	c->xhot = (unsigned short)hot_x;
	c->yhot = (unsigned short)hot_y;
	/* Mac 1-bit cursors are black-on-white: a set source bit is black. */
	c->foreRed = c->foreGreen = c->foreBlue = 0x0000;
	c->backRed = c->backGreen = c->backBlue = 0xffff;
	c->cleanup = c->cleanupSource = c->cleanupMask = TRUE;
	c->cleanupRichSource = FALSE;

	/* Replaces and frees any previous cursor, and marks it for re-send to every client. */
	if (vnc_server_mutex)
		SDL_LockMutex(vnc_server_mutex);
	rfbSetCursor(vnc_server, c);
	if (vnc_server_mutex)
		SDL_UnlockMutex(vnc_server_mutex);
	vnc_cursor_images.fetch_add(1, std::memory_order_relaxed);
#else
	(void)image; (void)mask; (void)w; (void)h; (void)hot_x; (void)hot_y;
#endif
}

void VNCServerSetCursorPosition(int x, int y, bool visible)
{
#ifdef HAVE_LIBVNCSERVER
	std::lock_guard<std::mutex> lifecycle_lock(vnc_lifecycle_mutex);
	if (!vnc_server)
		return;
	vnc_cursor_arm_report();
	if (vnc_server_mutex)
		SDL_LockMutex(vnc_server_mutex);
	if (!visible) {
		/* Park it outside the framebuffer rather than dropping the image: the guest
		 * hides the cursor mid-shape-change and immediately re-shows it, and
		 * discarding the image would make every shape change flicker. */
		vnc_cursor_hidden.fetch_add(1, std::memory_order_relaxed);
		LOCK(vnc_server->cursorMutex);
		vnc_server->cursorX = -64;
		vnc_server->cursorY = -64;
		UNLOCK(vnc_server->cursorMutex);
		vnc_mark_cursor_moved();
		if (vnc_server_mutex)
			SDL_UnlockMutex(vnc_server_mutex);
		return;
	}
	LOCK(vnc_server->cursorMutex);
	vnc_server->cursorX = x;
	vnc_server->cursorY = y;
	UNLOCK(vnc_server->cursorMutex);
	vnc_mark_cursor_moved();
	if (vnc_server_mutex)
		SDL_UnlockMutex(vnc_server_mutex);
	vnc_cursor_positions.fetch_add(1, std::memory_order_relaxed);
#else
	(void)x; (void)y; (void)visible;
#endif
}

#else

void VNCServerSetCursorImage(const uint8 *image, const uint8 *mask,
	int w, int h, int hot_x, int hot_y)
{
	(void)image; (void)mask; (void)w; (void)h; (void)hot_x; (void)hot_y;
}

void VNCServerSetCursorPosition(int x, int y, bool visible)
{
	(void)x; (void)y; (void)visible;
}

bool VNCInputPhaseMarker(const SDL_Event &) { return false; }
void VNCInputPhaseKey(const SDL_Event &,bool) {}
void VNCInputPhaseForeign() {}
void VNCServerInitFromPrefs()
{
}

void VNCServerShutdown()
{
}

void VNCServerSetWindow(SDL_Window *window)
{
	(void)window;
}

void VNCServerUpdate(SDL_Surface *surface, const SDL_Rect &updated_rect,
	VNCSourceByteOrder source_byte_order, uint64_t refresh_generation)
{
	(void)surface;
	(void)updated_rect;
	(void)source_byte_order;
	(void)refresh_generation;
}

void VNCServerProcessEvents()
{
}

#endif
