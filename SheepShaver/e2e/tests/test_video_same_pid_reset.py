"""#3360: Compiled C++ behavioral + wiring tests for VideoResetForRestart()."""
from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[3]
VIDEO_CPP = REPO / "SheepShaver/src/video.cpp"
VIDEO_H = REPO / "SheepShaver/src/include/video.h"
RESIZE_H = REPO / "SheepShaver/src/include/display_resize_control.h"
VIDEO_SDL3 = REPO / "SheepShaver/src/SDL/video_sdl3.cpp"
MAIN_UNIX = REPO / "SheepShaver/src/Unix/main_unix.cpp"
MACHINE_RESTART = REPO / "SheepShaver/src/Unix/machine_restart.cpp"
NEWWORLD_MACHINE = REPO / "SheepShaver/src/machine/newworld_machine.cpp"
UNIX_SPLIT_TUS = (
    REPO / "SheepShaver/src/Unix/main_unix.cpp",
    REPO / "SheepShaver/src/Unix/ati_pm4_runtime.cpp",
    REPO / "SheepShaver/src/Unix/newworld_bus_wiring.cpp",
    REPO / "SheepShaver/src/Unix/machine_restart.cpp",
    REPO / "SheepShaver/src/Unix/unix_lifecycle.cpp",
)
GLUE_CPP = REPO / "SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp"
VM_SNAPSHOT_RT = REPO / "SheepShaver/src/Unix/vm_snapshot_runtime.cpp"
EMUL_OP = REPO / "SheepShaver/src/emul_op.cpp"


def _extract_fn(source: str, signature_prefix: str) -> str:
    idx = source.find(signature_prefix)
    assert idx != -1, f"missing {signature_prefix!r}"
    brace = source.find("{", idx)
    assert brace != -1, f"missing opening brace for {signature_prefix!r}"
    depth = 0
    for pos in range(brace, len(source)):
        ch = source[pos]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return source[idx:pos + 1]
    raise AssertionError(f"unclosed function {signature_prefix!r}")


@pytest.mark.host_integration
def test_compiled_video_reset_for_restart_behavior(tmp_path):
    """Compile and execute verbatim VideoResetForRestart(), VideoDisposePrivateData(), dm_set_display_mode_tvect(), and NSDisplayResizeControl."""
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        pytest.skip("no host C++ compiler available")

    video_src = VIDEO_CPP.read_text()
    reset_fn = _extract_fn(video_src, "void VideoResetForRestart(void)")
    ndrv_id_fn = _extract_fn(video_src, "void VideoSetATIResolutionNDRVIdentity(int16 refnum, uint32 tvector)")
    dispose_fn = _extract_fn(video_src, "static void VideoDisposePrivateData(void)")
    tvect_fn = _extract_fn(video_src, "static uint32 dm_set_display_mode_tvect(void)")

    harness = f"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "display_resize_control.h"

typedef uint32_t uint32;
typedef uint64_t uint64;
typedef int16_t int16;
static const int16 noErr = 0;
static const long APPLE_W_640x480 = 0x82;
static const long APPLE_8_BIT = 0x83;
static const long APPLE_1024x768 = 0x85;
static const long APPLE_32_BIT = 0x85;

struct VideoDMProbeSnapshot {{
    uint64 sequence;
    uint32 active;
    uint32 device;
    uint32 requested_id;
    uint32 requested_depth;
    uint32 display_state;
    uint32 stub;
    uint32 seam;
}};
struct VideoATIResolutionProbeSnapshot {{
    uint64 sequence;
    uint32 active;
    uint32 device;
    uint32 refnum;
    uint32 parameter_block;
    uint32 previous_id;
    uint32 ndrv_entries;
    uint32 exact_identity_entries;
}};
struct VideoATIResolutionClientSummary {{
    uint32 attempted;
    uint32 complete;
    uint32 modes;
    uint32 calls;
    uint32 joined_calls;
}};

enum {{
    DM_DIAGNOSTIC_IDLE = 0,
    DM_DIAGNOSTIC_ARMING = 1,
    DM_DIAGNOSTIC_ARMED = 2,
    DM_DIAGNOSTIC_CONSUMED = 3
}};
enum DMEndValidatedKind {{ DM_END_NONE, DM_END_PS, DM_END_DEFAULT }};
struct DMEndOwner {{
    uint32 handle = 0, record = 0;
    int16 refnum = 0;
    bool valid = false;
}};

struct VidLocals {{
    uint32 gammaTable = 0;
    uint32 regEntryID = 0;
}};
static VidLocals *private_data = nullptr;
static int g_mac_sysfree_calls = 0;
static void Mac_sysfree(uint32) {{ g_mac_sysfree_calls++; }}

static int g_find_lib_calls = 0;
static uint32 g_find_lib_next_tvect = 0;
static uint32 FindLibSymbol(const char *, const char *) {{
    g_find_lib_calls++;
    return g_find_lib_next_tvect;
}}
static bool dm_symbol_is_routine_descriptor(const char *, uint32) {{ return false; }}

static int g_platform_reset_calls = 0;
extern "C" void VideoPlatformResetForRestart(void) {{ g_platform_reset_calls++; }}

static long save_conf_id = APPLE_W_640x480;
static long save_conf_mode = APPLE_8_BIT;

static uint32 iocic_tvect = 0;
static uint32 vslnewis_tvect = 0;
static uint32 vsldisposeis_tvect = 0;
static uint32 vsldois_tvect = 0;
static uint32 nqdmisc_tvect = 0;
static uint32 video_import_table = 0;
static bool video_private_native = false;
static bool video_closure_live = false;

static std::atomic<uint32_t> dynamic_mode_request(0);
static std::atomic<uint32_t> diagnostic_dm_state(DM_DIAGNOSTIC_IDLE);
static std::atomic<uint32_t> diagnostic_dm_id(0);
static std::atomic<uint32_t> diagnostic_dm_depth(0);
static std::atomic<bool> diagnostic_ati_live(false);
static bool native_dm_resize_call_active = false;
static NSDisplayResizeControl display_resize_control;
static uint32 dynamic_mode_last_switch_ticks = 0;

static uint32 deferred_dm_proc_area = 0;
static uint32 deferred_dm_display_state = 0;
static uint32 deferred_dm_set_ticks = 0;
static uint32 deferred_dm_caller_a5 = 0;
static int16 deferred_dm_set_err = noErr;
static bool deferred_dm_finishing = false;
static uint32 deferred_dm_confirmed_sequence = 0;
static uint64 deferred_dm_install_token = 0;
static bool deferred_dm_short_candidate = false;

static VideoDMProbeSnapshot dm_probe_snapshot = {{}};
static VideoATIResolutionProbeSnapshot ati_resolution_probe_snapshot = {{}};
static VideoATIResolutionClientSummary ati_resolution_client_summary = {{}};
static uint32 ati_resolution_ndrv_tvector = 0;
static int16 ati_resolution_ndrv_refnum = 0;
static uint32 ati_resolution_ndrv_identity_matches = 0;

bool ns_dm_end_call_active = false;
bool ns_dm_end_irq_active = false;
static DMEndValidatedKind validated_dm_set_kind = DM_END_NONE;
static DMEndValidatedKind deferred_dm_end_kind = DM_END_NONE;
static uint32 deferred_dm_begin_seam = 0;
static DMEndOwner deferred_dm_owner;
static bool end_irq_watchdog = false;
static bool end_ext_watchdog = false;

static uint32 dm_set_display_mode_cached_tvect = 0;
static bool dm_set_display_mode_resolved = false;
static int dm_present_cached = -1;
static bool ati_resolution_chain_attempted = false;
static bool ati_public_catalogue_attempted = false;

{ndrv_id_fn}

{tvect_fn}

{dispose_fn}

{reset_fn}

int main() {{
    // Gen-1: resolve dm_set_display_mode_tvect() and verify caching.
    g_find_lib_next_tvect = 0x00111111u;
    assert(dm_set_display_mode_tvect() == 0x00111111u);
    assert(g_find_lib_calls == 1);
    g_find_lib_next_tvect = 0x00999999u;
    assert(dm_set_display_mode_tvect() == 0x00111111u);
    assert(g_find_lib_calls == 1);

    // Seed Gen-1 active ATI, Display Manager, deferred transaction, and resize state.
    private_data = new VidLocals{{0x00115000u, 0x00115100u}};
    iocic_tvect = 0x11111111u;
    vslnewis_tvect = 0x22222222u;
    vsldisposeis_tvect = 0x33333333u;
    vsldois_tvect = 0x44444444u;
    nqdmisc_tvect = 0x55555555u;
    video_import_table = 0x00800100u;
    video_private_native = true;
    video_closure_live = true;

    save_conf_id = APPLE_1024x768;
    save_conf_mode = APPLE_32_BIT;
    dm_present_cached = 1;
    ati_resolution_chain_attempted = true;
    ati_public_catalogue_attempted = true;

    dynamic_mode_request.store((1024u << 16) | 768u);
    diagnostic_ati_live.store(true);
    diagnostic_dm_state.store(DM_DIAGNOSTIC_ARMED);
    diagnostic_dm_id.store(0x85u);
    diagnostic_dm_depth.store(0x85u);
    native_dm_resize_call_active = true;
    dynamic_mode_last_switch_ticks = 98765u;

    deferred_dm_proc_area = 0x00123400u;
    deferred_dm_display_state = 0x00123500u;
    deferred_dm_set_ticks = 98700u;
    deferred_dm_caller_a5 = 0x00abcdefu;
    deferred_dm_set_err = -50;
    deferred_dm_finishing = true;
    deferred_dm_confirmed_sequence = 7u;
    deferred_dm_install_token = 42u;
    deferred_dm_short_candidate = true;

    dm_probe_snapshot.sequence = 3u;
    dm_probe_snapshot.active = 1u;
    ati_resolution_probe_snapshot.sequence = 4u;
    ati_resolution_probe_snapshot.active = 1u;
    ati_resolution_client_summary.attempted = 2u;
    VideoSetATIResolutionNDRVIdentity(-51, 0x00a10000u);
    assert(ati_resolution_ndrv_identity_matches == 1u);
    assert(ati_resolution_ndrv_refnum == -51);
    assert(ati_resolution_ndrv_tvector == 0x00a10000u);

    ns_dm_end_call_active = true;
    ns_dm_end_irq_active = true;
    validated_dm_set_kind = DM_END_PS;
    deferred_dm_end_kind = DM_END_PS;
    deferred_dm_begin_seam = 1u;
    deferred_dm_owner.handle = 0x00200000u;
    deferred_dm_owner.record = 0x00200100u;
    deferred_dm_owner.refnum = -51;
    deferred_dm_owner.valid = true;
    end_irq_watchdog = true;
    end_ext_watchdog = true;

    // Put display_resize_control into an active DEFERRED phase with Gen-1 guest handles.
    auto s1 = display_resize_control.request(1, 0, 1280, 800, 1000);
    assert(s1.sequence == 1u && s1.phase == NS_RESIZE_PLANNING);
    NSDisplayResizeState proposal;
    proposal.mode = 0x85u;
    proposal.depth = 0x85u;
    proposal.current_mode = 0x83u;
    proposal.current_depth = 0x85u;
    proposal.device = 0x00200000u;
    proposal.device_record = 0x00200100u;
    proposal.refnum = -51;
    proposal.choice_count = 1u;
    proposal.choices[0] = NSDisplayResizeChoice(1280, 800, 0x85u, 0x85u, 32u);
    assert(display_resize_control.planned(1, proposal, NS_RESIZE_READY));
    auto s2 = display_resize_control.request(2, 1, 0, 0, 2000);
    assert(s2.phase == NS_RESIZE_QUEUED);
    assert(display_resize_control.begin(1, 3000));
    display_resize_control.step(NS_RESIZE_DEFERRED, 4000);
    assert(display_resize_control.snapshot().phase == NS_RESIZE_DEFERRED);

    // Run same-PID Restart reset.
    VideoResetForRestart();

    assert(private_data == nullptr);
    assert(g_mac_sysfree_calls == 0);
    assert(g_platform_reset_calls == 1);
    // Gen-2 kInitializeCommand calling VideoDisposePrivateData() must NOT call Mac_sysfree().
    VideoDisposePrivateData();
    assert(g_mac_sysfree_calls == 0);

    assert(iocic_tvect == 0u);
    assert(vslnewis_tvect == 0u);
    assert(vsldisposeis_tvect == 0u);
    assert(vsldois_tvect == 0u);
    assert(nqdmisc_tvect == 0u);
    assert(video_import_table == 0u);
    assert(!video_private_native);
    assert(!video_closure_live);

    assert(save_conf_id == APPLE_W_640x480);
    assert(save_conf_mode == APPLE_8_BIT);
    assert(dm_present_cached == -1);
    assert(!ati_resolution_chain_attempted);
    assert(!ati_public_catalogue_attempted);

    assert(dynamic_mode_request.load() == 0u);
    assert(!diagnostic_ati_live.load());
    assert(diagnostic_dm_state.load() == DM_DIAGNOSTIC_IDLE);
    assert(diagnostic_dm_id.load() == 0u);
    assert(diagnostic_dm_depth.load() == 0u);
    assert(!native_dm_resize_call_active);
    assert(dynamic_mode_last_switch_ticks == 0u);

    assert(deferred_dm_proc_area == 0u);
    assert(deferred_dm_display_state == 0u);
    assert(deferred_dm_set_ticks == 0u);
    assert(deferred_dm_caller_a5 == 0u);
    assert(deferred_dm_set_err == noErr);
    assert(!deferred_dm_finishing);
    assert(deferred_dm_confirmed_sequence == 0u);
    assert(deferred_dm_install_token == 0u);
    assert(!deferred_dm_short_candidate);

    assert(dm_probe_snapshot.sequence == 0u && dm_probe_snapshot.active == 0u);
    assert(ati_resolution_probe_snapshot.sequence == 0u && ati_resolution_probe_snapshot.active == 0u);
    assert(ati_resolution_client_summary.attempted == 0u);
    assert(ati_resolution_ndrv_tvector == 0u);
    assert(ati_resolution_ndrv_refnum == 0);
    assert(ati_resolution_ndrv_identity_matches == 0u);

    assert(!ns_dm_end_call_active);
    assert(!ns_dm_end_irq_active);
    assert(validated_dm_set_kind == DM_END_NONE);
    assert(deferred_dm_end_kind == DM_END_NONE);
    assert(deferred_dm_begin_seam == 0u);
    assert(!deferred_dm_owner.valid && deferred_dm_owner.handle == 0u);
    assert(!end_irq_watchdog && !end_ext_watchdog);

    assert(dm_set_display_mode_cached_tvect == 0u);
    assert(!dm_set_display_mode_resolved);

    // Gen-2 dm_set_display_mode_tvect() re-resolves cleanly instead of returning Gen-1's address.
    g_find_lib_next_tvect = 0x00222222u;
    assert(dm_set_display_mode_tvect() == 0x00222222u);
    assert(g_find_lib_calls == 2);

    // Gen-2 ATI NDRV registration succeeds cleanly with matches == 1 (not ambiguous == 2).
    VideoSetATIResolutionNDRVIdentity(-52, 0x00b20000u);
    assert(ati_resolution_ndrv_identity_matches == 1u);
    assert(ati_resolution_ndrv_refnum == -52);
    assert(ati_resolution_ndrv_tvector == 0x00b20000u);

    // display_resize_control is idle, guest fields cleared, sequence monotonic -> new Gen-2 ticket works.
    auto after = display_resize_control.snapshot();
    assert(after.phase == NS_RESIZE_IDLE);
    assert(after.sequence == 1u);
    assert(after.device == 0u && after.device_record == 0u && after.refnum == 0);
    assert(after.choice_count == 0u);
    auto gen2 = display_resize_control.request(1, 0, 1024, 768, 5000);
    assert(gen2.sequence == 2u && gen2.phase == NS_RESIZE_PLANNING);
    return 0;
}}
"""
    src = tmp_path / "test_video_restart.cpp"
    exe = tmp_path / "test_video_restart"
    src.write_text(harness)
    subprocess.run(
        [cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror",
         f"-I{RESIZE_H.parent}", str(src), "-o", str(exe)],
        check=True,
        timeout=120,
    )
    subprocess.run([str(exe)], check=True, timeout=30)


@pytest.mark.host_integration
def test_sdl3_integer_scale_fits_both_axes_and_recovers(tmp_path):
    """Integer presentation clips below 1x. Reevaluate the preference on every resize."""
    cxx = shutil.which("c++")
    if not cxx:
        pytest.skip("no host C++ compiler available")
    presentation = _extract_fn(VIDEO_SDL3.read_text(), "static bool apply_logical_presentation(")
    src = tmp_path / "presentation.cpp"
    src.write_text("""
#include <cassert>
#include <cstdio>
static int sdl_renderer, w, h, mode;
static bool integer = true, available = true;
enum { SDL_LOGICAL_PRESENTATION_INTEGER_SCALE, SDL_LOGICAL_PRESENTATION_LETTERBOX };
static bool PrefsFindBool(const char *) { return integer; }
static bool SDL_GetRenderOutputSize(int, int *x, int *y) {
    *x = w; *y = h; return available;
}
static bool SDL_SetRenderLogicalPresentation(int, int, int, int m) { mode = m; return true; }
static const char *SDL_GetError() { return ""; }
""" + presentation + """
static void resize(int width, int height, int expected) {
    w = width; h = height;
    assert(apply_logical_presentation(1152, 900));
    assert(mode == expected);
}
int main() {
    resize(1152, 900, SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
    resize(1151, 900, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    resize(1152, 899, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    resize(640, 480, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    resize(2304, 1800, SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
    available = false;
    resize(2304, 1800, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    available = true;
    integer = false;
    resize(2304, 1800, SDL_LOGICAL_PRESENTATION_LETTERBOX);
}
""")
    exe = tmp_path / "presentation"
    subprocess.run([cxx, str(src), "-o", str(exe)], check=True, timeout=30)
    subprocess.run([str(exe)], check=True, timeout=10)


@pytest.mark.host_integration
def test_compiled_sdl3_platform_restart_restores_followed_surface_geometry(tmp_path):
    """Compile and execute verbatim SDL3 VideoPlatformPause/Reset/ResumeForRestart(), verifying 640x480 -> 800x600 restoration."""
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        pytest.skip("no host C++ compiler available")

    sdl3_src = VIDEO_SDL3.read_text()
    pause_fn = _extract_fn(sdl3_src, 'extern "C" void VideoPlatformPauseForRestart(void)')
    reset_fn = _extract_fn(sdl3_src, 'extern "C" void VideoPlatformResetForRestart(void)')
    resume_fn = _extract_fn(sdl3_src, 'extern "C" void VideoPlatformResumeAfterRestart(void)')
    follow_fn = _extract_fn(sdl3_src, "static bool ati_follow_staging_on_renderer_locked(void)")

    harness = f"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "sdl3_gamma_lut.h"
#include "display_modes.h"
// Stub SDL3 event enums/types so input_lockout.h stays self-contained without
// conflicting with the local SDL_Surface/SDL_Texture/SDL_Renderer stubs below.
#define SDL_MAJOR_VERSION 3
#define SDL_VERSION_ATLEAST(X, Y, Z) 1
using SDL_MouseID = uint32_t;
using SDL_KeyboardID = uint32_t;
enum {{
    SDL_EVENT_MOUSE_MOTION = 1,
    SDL_EVENT_MOUSE_BUTTON_DOWN,
    SDL_EVENT_MOUSE_BUTTON_UP,
    SDL_EVENT_MOUSE_WHEEL,
    SDL_EVENT_KEY_DOWN,
    SDL_EVENT_KEY_UP,
    SDL_EVENT_TEXT_INPUT,
    SDL_EVENT_TEXT_EDITING,
    SDL_EVENT_DROP_FILE,
    SDL_EVENT_DROP_TEXT,
}};
struct SDL_Event {{
    uint32_t type;
    struct {{ SDL_MouseID which; }} motion;
    struct {{ SDL_MouseID which; }} button;
    struct {{ SDL_MouseID which; }} wheel;
    struct {{ SDL_KeyboardID which; }} key;
}};
#include "sdl3_input_state.h"
#include "motion_accumulator.h"
#include "sdl3_restart_rel_mode.h"

struct SDL_Surface {{ int w, h; uint32_t format; }};
struct SDL_Texture {{ int w, h; }};
struct SDL_Renderer {{ int dummy; }};
struct SDL_Rect {{ int x, y, w, h; }};
struct SDL_Mutex {{ int locked = 0; }};
struct VIDEO_MODE {{ uint32_t x, y; }};
struct DriverStub {{ VIDEO_MODE mode; SDL_Surface *s = nullptr; }};
#define VIDEO_MODE_X (mode.x)
#define VIDEO_MODE_Y (mode.y)
#define SDL_PIXELFORMAT_ARGB8888 1
#define SDL_TEXTUREACCESS_STREAMING 1
#define SDL_BLENDMODE_NONE 0
#define SDL_SCALEMODE_NEAREST 0
#define SHEEPSHAVER 1

static bool redraw_thread_active = false;
static volatile bool redraw_thread_cancel = false;
static std::atomic<bool> thread_stop_req{{false}};
static std::atomic<bool> thread_stop_ack{{false}};
static bool s_restart_redraw_paused = false;
static void Delay_usec(uint32_t) {{ thread_stop_ack.store(true, std::memory_order_release); }}

static uint8_t g_buffer_copy_storage[64];
static uint8_t *the_buffer_copy = g_buffer_copy_storage;
static uint32_t the_buffer_size = sizeof(g_buffer_copy_storage);

static bool s_ati_native_scanout_active = false;
static std::atomic<bool> s_ati_restored_scanout{{false}};
static bool s_ati_texture_resync_needed = false;
static std::atomic<bool> s_ati_native_scanout_reset_requested{{false}};
static std::atomic<int> s_ati_guest_width{{0}};
static std::atomic<int> s_ati_guest_height{{0}};
static std::atomic<int> s_ati_host_width{{0}};
static std::atomic<int> s_ati_host_height{{0}};
static bool last_cursor_visible = false;
static MotionAccumulator motion_accum_x, motion_accum_y;
static std::atomic<bool> s_sdl3_mouse_grabbed{{false}};
static bool host_relative = false;
static void HostMouseSetRelMode(bool relative) {{ host_relative = relative; }}
static void reset_motion_accumulators(void) {{
    motion_accum_x.reset();
    motion_accum_y.reset();
}}
static SDLInputHolds<128> guest_keys;
static SDLInputHolds<3> guest_buttons;
static std::atomic<bool> ctrl_down{{false}}, opt_down{{false}}, cmd_down{{false}};
static std::atomic<bool> suppress_capture_click_release{{false}};
static std::atomic<bool> suppress_hotkey_f5_release{{false}};
static std::atomic<uint32_t> s_sleep_swallow_scancode{{0}};
static std::atomic<uint32_t> s_sleep_swallow_mouse_button{{0}};
static EdgeReleaseTracker edge_release;
static unsigned edge_release_buttons = 0;
static unsigned edge_release_vnc_buttons = 0;
static bool edge_release_pending = false;
static void edge_release_lock_acquire(void) {{}}
static void edge_release_lock_release(void) {{}}

static DriverStub *drv = nullptr;
static SDL_Surface *guest_surface = nullptr;
static SDL_Surface *host_surface = nullptr;
static SDL_Renderer g_renderer{{0}};
static SDL_Renderer *sdl_renderer = &g_renderer;
static SDL_Texture *sdl_texture = nullptr;
static std::vector<SDL_Surface *> s_ati_retired_surfaces;
static SDL_Mutex g_mutex;
static SDL_Mutex *sdl_update_video_mutex = &g_mutex;
static SDL_Mutex g_palette_mutex;
static SDL_Mutex *sdl_palette_lock = &g_palette_mutex;
#define LOCK_PALETTE SDL_LockMutex(sdl_palette_lock)
#define UNLOCK_PALETTE SDL_UnlockMutex(sdl_palette_lock)
static SDL_Rect sdl_update_video_rect{{0, 0, 0, 0}};
static uint16_t last_gamma_red[256];
static uint16_t last_gamma_green[256];
static uint16_t last_gamma_blue[256];
static bool s_last_gamma_valid = false;
static Sdl3GammaLut s_gamma_lut = sdl3_gamma_lut_identity();
static uint64_t s_last_presented_gamma_gen = 0;
static NSDisplayFullscreenSync s_fullscreen_mode_sync = {{}};
static void SDL_LockMutex(SDL_Mutex *m) {{ m->locked++; }}
static void SDL_UnlockMutex(SDL_Mutex *m) {{ m->locked--; }}
static SDL_Surface *SDL_CreateSurface(int w, int h, uint32_t fmt) {{
    return new SDL_Surface{{w, h, fmt}};
}}
static void SDL_DestroySurface(SDL_Surface *s) {{ delete s; }}
static bool SDL_GetTextureSize(SDL_Texture *t, float *w, float *h) {{
    *w = (float)t->w; *h = (float)t->h; return true;
}}
static SDL_Texture *SDL_CreateTexture(SDL_Renderer *, int, int, int w, int h) {{
    return new SDL_Texture{{w, h}};
}}
static void SDL_DestroyTexture(SDL_Texture *t) {{ delete t; }}
static void SDL_SetTextureBlendMode(SDL_Texture *, int) {{}}
static void SDL_SetTextureScaleMode(SDL_Texture *, int) {{}}
static bool PrefsFindBool(const char *) {{ return false; }}
static const char *SDL_GetError(void) {{ return "stub"; }}
static void apply_logical_presentation(int, int) {{}}
static void ati_fit_window_to_staging_on_main(void *) {{}}
static void SDL_RunOnMainThread(void (*)(void *), void *, bool) {{}}

static bool frame_enabled = false;
static int frame_invalidations = 0;
static bool console_frame_enabled() {{ return frame_enabled; }}
static void invalidate_console_frame() {{ ++frame_invalidations; }}

{follow_fn}

{pause_fn}

{reset_fn}

{resume_fn}

int main() {{
    // 1. Pause/resume with active redraw_thread.
    redraw_thread_active = true;
    VideoPlatformPauseForRestart();
    assert(thread_stop_req && s_restart_redraw_paused);

    // 2. Seed Gen-1 640x480 s_follow_guest surface + 640x480 sdl_texture + dirty the_buffer_copy on an 800x600 prefs screen.
    memset(g_buffer_copy_storage, 0x5a, sizeof(g_buffer_copy_storage));
    SDL_Surface *followed = new SDL_Surface{{640, 480, 0x1234u}};
    sdl_texture = new SDL_Texture{{640, 480}};
    DriverStub driver{{{{800u, 600u}}, followed}};
    drv = &driver;
    guest_surface = host_surface = followed;
    s_ati_native_scanout_active = true;
    s_ati_restored_scanout.store(true);
    s_ati_guest_width.store(640);
    s_ati_guest_height.store(480);
    s_ati_host_width.store(640);
    s_ati_host_height.store(480);
    last_cursor_visible = true;
    s_last_gamma_valid = true;
    memset(last_gamma_red, 0x22, sizeof(last_gamma_red));
    memset(last_gamma_green, 0x33, sizeof(last_gamma_green));
    memset(last_gamma_blue, 0x44, sizeof(last_gamma_blue));
    s_gamma_lut.non_identity = true;
    s_gamma_lut.generation = 3;
    s_gamma_lut.r[10] = 0x99u;
    s_last_presented_gamma_gen = 3;
    s_fullscreen_mode_sync.pre_fs_guest_w = 1024;
    s_fullscreen_mode_sync.pre_fs_guest_h = 768;
    s_fullscreen_mode_sync.last_fs_guest_w = 1920;
    s_fullscreen_mode_sync.last_fs_guest_h = 1080;
    s_fullscreen_mode_sync.switched_mode = true;
    s_fullscreen_mode_sync.restore_pending = true;
    assert(motion_accum_x.accumulate(0.5f) == 0);
    assert(motion_accum_y.accumulate(-0.5f) == 0);
    guest_keys.update(0x38, false, true);
    guest_buttons.update(0, false, true);
    guest_buttons.update(1, true, true);
    ctrl_down.store(true);
    opt_down.store(true);
    cmd_down.store(true);
    suppress_capture_click_release.store(true);
    suppress_hotkey_f5_release.store(true);
    s_sleep_swallow_scancode.store(0x04);
    s_sleep_swallow_mouse_button.store(1);
    edge_release_buttons = 1u;
    edge_release_vnc_buttons = 2u;
    edge_release_pending = true;
    edge_release.set_buttons_down(true);
    host_relative = true;  // left on by a gesture that Restart cancelled

    VideoPlatformResetForRestart();

    assert(!host_relative);
    assert(motion_accum_x.accumulate(0.5f) == 0);
    assert(motion_accum_y.accumulate(-0.5f) == 0);
    assert(!guest_keys.held(0x38));
    assert(!guest_buttons.held(0) && !guest_buttons.held(1));
    assert(!ctrl_down.load() && !opt_down.load() && !cmd_down.load());
    assert(!suppress_capture_click_release.load() && !suppress_hotkey_f5_release.load());
    assert(s_sleep_swallow_scancode.load() == 0 && s_sleep_swallow_mouse_button.load() == 0);
    assert(edge_release_buttons == 0 && edge_release_vnc_buttons == 0 && !edge_release_pending);

    for (uint8_t b : g_buffer_copy_storage) assert(b == 0u);
    assert(s_ati_native_scanout_reset_requested.load());
    assert(!s_ati_native_scanout_active);
    assert(!s_ati_restored_scanout.load());
    assert(s_ati_texture_resync_needed);
    assert(s_ati_guest_width.load() == 0 && s_ati_guest_height.load() == 0);
    assert(s_ati_host_width.load() == 0 && s_ati_host_height.load() == 0);
    assert(!last_cursor_visible);
    assert(g_mutex.locked == 0);
    assert(g_palette_mutex.locked == 0);
    assert(!s_last_gamma_valid);
    assert(last_gamma_red[0] == 0 && last_gamma_green[0] == 0 && last_gamma_blue[0] == 0);
    assert(!s_gamma_lut.non_identity);
    assert(s_gamma_lut.generation == 0);
    assert(s_gamma_lut.r[10] == 10u);
    assert(s_last_presented_gamma_gen == 0);
    assert(!s_fullscreen_mode_sync.switched_mode);
    assert(!s_fullscreen_mode_sync.restore_pending);
    assert(s_fullscreen_mode_sync.pre_fs_guest_w == 0 && s_fullscreen_mode_sync.pre_fs_guest_h == 0);
    // Surface restored to VIDEO_MODE_X x VIDEO_MODE_Y (800x600) so static bbox cannot OOB-write.
    assert(drv->s != followed && drv->s == guest_surface && drv->s == host_surface);
    assert(drv->s->w == 800 && drv->s->h == 600 && drv->s->format == 0x1234u);
    assert(sdl_update_video_rect.w == 800 && sdl_update_video_rect.h == 600);
    assert(s_ati_retired_surfaces.size() == 1u && s_ati_retired_surfaces[0] == followed);

    // 3. Renderer-side ati_follow_staging_on_renderer_locked() must still resync sdl_texture
    //    from 640x480 -> 800x600 even though s_ati_native_scanout_active == false!
    assert(ati_follow_staging_on_renderer_locked());
    assert(sdl_texture->w == 800 && sdl_texture->h == 600);
    assert(!s_ati_texture_resync_needed);
    assert(s_ati_retired_surfaces.empty());

    assert(frame_invalidations == 0);
    frame_enabled = true;
    s_sdl3_mouse_grabbed.store(true);  // a captured pointer must stay relative
    VideoPlatformResetForRestart();
    assert(host_relative);
    assert(frame_invalidations == 1);
    assert(g_mutex.locked == 0);

    VideoPlatformResumeAfterRestart();
    assert(!thread_stop_req && !s_restart_redraw_paused);

    delete drv->s;
    delete sdl_texture;
    return 0;
}}
"""
    src = tmp_path / "test_sdl3_restart.cpp"
    exe = tmp_path / "test_sdl3_restart"
    src.write_text(harness)
    subprocess.run(
        [cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror",
         f"-I{REPO / 'SheepShaver/src/SDL'}",
         f"-I{REPO / 'SheepShaver/src/include'}",
         str(src),
         str(REPO / "SheepShaver/src/machine/display_modes.cpp"),
         "-o", str(exe)],
        check=True,
        timeout=120,
    )
    subprocess.run([str(exe)], check=True, timeout=30)


@pytest.mark.host_integration
def test_compiled_sdl3_redraw_pause_fences_subframe_input(tmp_path):
    """Keep the real redraw loop paused across multiple sub-frame polling windows."""
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        pytest.skip("no host C++ compiler available")
    sdl3_src = VIDEO_SDL3.read_text()
    subframe_gate = _extract_fn(sdl3_src, "static bool redraw_subframe_poll_active(void)\n{")
    redraw = _extract_fn(sdl3_src, "static int redraw_func(void *arg)\n{")
    harness = f"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

using int32 = int32_t;
using int64 = int64_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
#define DEBUG 1
#define D(x) x
template <typename... Args> void bug(const char *, Args...) {{}}

static constexpr int VIDEO_REFRESH_DELAY = 10000;
static constexpr int VIDEO_REFRESH_HZ = 100;
static std::atomic<bool> thread_stop_req{{false}}, thread_stop_ack{{false}};
static std::atomic<bool> s_native_window_visible{{true}};
static std::atomic<bool> s_sdl_video_driver_headless{{false}};
static bool g_input_lockout = false;
static bool ns_input_lockout_enabled() {{ return g_input_lockout; }}
static bool redraw_thread_cancel = false;
static uint64 fake_now = 0;
static unsigned polls_before = 0, polls_after = 0, sleeps_after_ack = 0;
static unsigned poll_receipts = 0;

static uint64 GetTicks_usec() {{ return fake_now; }}
static void Delay_usec(uint32 us) {{
    fake_now += us;
    if (fake_now == 2000)
        thread_stop_req.store(true, std::memory_order_release);
    if (thread_stop_ack.load(std::memory_order_acquire) && thread_stop_req)
        ++sleeps_after_ack;
    if (fake_now == 55000) {{
        assert(thread_stop_ack && sleeps_after_ack >= 20);
        thread_stop_req.store(false, std::memory_order_release);
    }}
}}
static void handle_events() {{
    // A poll already in progress may finish before the pause ACK.
    if (thread_stop_ack) {{
        assert(!thread_stop_req);
        ++polls_after;
    }} else {{
        ++polls_before;
    }}
}}
static void vrstat_note_poll() {{ ++poll_receipts; }}
static void do_video_refresh() {{
    assert(thread_stop_ack && !thread_stop_req);
    redraw_thread_cancel = true;
}}

{subframe_gate}

{redraw}

int main() {{
    assert(setenv("NS_INPUT_POLL_HZ", "1000", 1) == 0);
    assert(redraw_func(nullptr) == 0);
    assert(polls_before > 0 && polls_after > 0);
    assert(poll_receipts == polls_before + polls_after);
}}
"""
    src = tmp_path / "test_sdl3_redraw_pause.cpp"
    exe = tmp_path / "test_sdl3_redraw_pause"
    src.write_text(harness)
    subprocess.run(
        [cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
         str(src), "-o", str(exe)],
        check=True,
        timeout=120,
    )
    subprocess.run([str(exe)], check=True, timeout=30)


@pytest.mark.host_integration
def test_compiled_sdl3_redraw_idle_sleeps_per_frame_when_hidden_or_headless(tmp_path):
    """Hidden/headless/locked-out redraw loop sleeps once per 60 Hz frame instead of 1000 Hz."""
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        pytest.skip("no host C++ compiler available")
    sdl3_src = VIDEO_SDL3.read_text()
    subframe_gate = _extract_fn(sdl3_src, "static bool redraw_subframe_poll_active(void)\n{")
    redraw = _extract_fn(sdl3_src, "static int redraw_func(void *arg)\n{")
    harness = f"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

using int32 = int32_t;
using int64 = int64_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
#define DEBUG 1
#define D(x) x
template <typename... Args> void bug(const char *, Args...) {{}}

static constexpr int VIDEO_REFRESH_DELAY = 16667;
static constexpr int VIDEO_REFRESH_HZ = 60;
static std::atomic<bool> thread_stop_req{{false}}, thread_stop_ack{{false}};
static std::atomic<bool> s_native_window_visible{{false}};
static std::atomic<bool> s_sdl_video_driver_headless{{false}};
static bool g_input_lockout = false;
static bool ns_input_lockout_enabled() {{ return g_input_lockout; }}
static bool redraw_thread_cancel = false;
static uint64 fake_now = 0;
static unsigned delay_calls = 0, subframe_polls = 0, refreshes = 0;

static uint64 GetTicks_usec() {{ return fake_now; }}
static void Delay_usec(uint32 us) {{ fake_now += us; ++delay_calls; }}
static void handle_events() {{ ++subframe_polls; }}
static void vrstat_note_poll() {{}}
static void do_video_refresh() {{
    ++refreshes;
    if (refreshes == 5) {{
        // Hidden: exactly 1 sleep per frame, zero sub-frame polls.
        assert(delay_calls == 5 && subframe_polls == 0);
        s_native_window_visible.store(true, std::memory_order_release);
        s_sdl_video_driver_headless.store(true, std::memory_order_release);
    }} else if (refreshes == 10) {{
        // Headless driver: still 1 sleep per frame, zero sub-frame polls.
        assert(delay_calls == 10 && subframe_polls == 0);
        s_sdl_video_driver_headless.store(false, std::memory_order_release);
        g_input_lockout = true;
    }} else if (refreshes == 15) {{
        // Input lockout: still 1 sleep per frame, zero sub-frame polls.
        assert(delay_calls == 15 && subframe_polls == 0);
        g_input_lockout = false;
    }} else if (refreshes == 17) {{
        // Visible + interactive: sub-frame polling resumed automatically.
        assert(subframe_polls >= 16);
        redraw_thread_cancel = true;
    }}
}}

{subframe_gate}

{redraw}

int main() {{
    assert(setenv("NS_INPUT_POLL_HZ", "1000", 1) == 0);
    assert(redraw_func(nullptr) == 0);
    assert(refreshes == 17);
}}
"""
    src = tmp_path / "test_sdl3_redraw_idle.cpp"
    exe = tmp_path / "test_sdl3_redraw_idle"
    src.write_text(harness)
    subprocess.run(
        [cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
         str(src), "-o", str(exe)],
        check=True,
        timeout=120,
    )
    subprocess.run([str(exe)], check=True, timeout=30)


def test_video_reset_wiring_after_ram_wipe_and_never_in_emul_op():
    """VideoPauseForRestart() must precede RAM wipe, VideoResetForRestart() must follow RAM wipe, never in EmulOpResetGuestServices()."""
    video_h = VIDEO_H.read_text()
    assert "extern void VideoPauseForRestart(void);" in video_h
    assert "extern void VideoResetForRestart(void);" in video_h
    assert "extern void VideoResumeAfterRestart(void);" in video_h

    reset_machine = _extract_fn(MACHINE_RESTART.read_text(), "bool ns_newworld_reset_machine(void)")
    pause_idx = reset_machine.find("VideoPauseForRestart();")
    resume_idx = reset_machine.find("VideoResumeAfterRestart();")
    ram_wipe_idx = reset_machine.find("memset(RAMBaseHost, 0, RAMSize);")
    emu_wipe_idx = reset_machine.find("memset((void *)(uintptr_t)ns_m18_natmem_emu_base, 0, 0x4000);")
    video_reset_idx = reset_machine.find("VideoResetForRestart();")
    assert all(i != -1 for i in (pause_idx, resume_idx, ram_wipe_idx, emu_wipe_idx, video_reset_idx))
    assert pause_idx < ram_wipe_idx, "VideoPauseForRestart() must run before RAMBaseHost wipe"
    assert video_reset_idx > ram_wipe_idx, "VideoResetForRestart() must run after RAMBaseHost wipe"
    assert video_reset_idx > emu_wipe_idx, "VideoResetForRestart() must run after NATMEM_EMU wipe"

    emul_reset = _extract_fn(EMUL_OP.read_text(), "void EmulOpResetGuestServices(void)")
    assert "VideoResetForRestart" not in emul_reset
    assert "VideoPauseForRestart" not in emul_reset

    sdl3_src = VIDEO_SDL3.read_text()
    assert 'extern "C" void VideoPlatformPauseForRestart(void)' in sdl3_src
    assert 'extern "C" void VideoPlatformResetForRestart(void)' in sdl3_src
    assert 'extern "C" void VideoPlatformResumeAfterRestart(void)' in sdl3_src
    tick_fn = _extract_fn(sdl3_src, "static bool ns_ati_native_scanout_tick(void)")
    assert "s_ati_native_scanout_reset_requested.exchange(false" in tick_fn
    assert "s_ati_native_scanout_active = false;" in tick_fn


def test_newworld_reset_clears_webcam_irp_staged_and_no_pthread_cancel():
    """Same-PID Restart resets webcam capture, irp_staged, and g_nw_live_irp; Quit uses cooperative shutdown."""
    reset_machine = _extract_fn(MACHINE_RESTART.read_text(), "bool ns_newworld_reset_machine(void)")
    assert "SheepResetNewWorldBootLatches();" in reset_machine
    assert "webcam_reset();" in reset_machine
    assert "g_nw_irp_staged.store(false" in reset_machine

    glue_src = GLUE_CPP.read_text()
    reset_latches = _extract_fn(glue_src, 'extern "C" void SheepResetNewWorldBootLatches(void)')
    assert "g_nw_live_kdp = 0;" in reset_latches
    assert "__atomic_store_n(&g_nw_live_irp, 0u, __ATOMIC_RELEASE);" in reset_latches
    restore_exc = _extract_fn(glue_src, "static void ss_restore_exc_from(const SsExcCoreSnapshot *in)")
    assert "nw_live_irp" in restore_exc

    webcam_h = (REPO / "SheepShaver/src/include/webcam.h").read_text()
    assert "extern void webcam_reset(void);" in webcam_h
    assert "extern void webcam_stop_capture(void);" in webcam_h

    for tu in UNIX_SPLIT_TUS:
        assert "pthread_cancel(" not in tu.read_text(), tu.name


def test_snapshot_pci_shared_irq_sync_preserves_openpic_and_checks_ati_irq_fn():
    """Snapshot PCI wire-OR sync updates only host levels and gates ATI on irq_fn != nullptr."""
    nw_src = NEWWORLD_MACHINE.read_text()
    sync_fn = _extract_fn(nw_src, "void NewWorldMachine::PciSharedIrqSyncLocked(void *opaque)")
    sync_code = re.sub(r"//.*?$|/\*.*?\*/", "", sync_fn, flags=re.MULTILINE | re.DOTALL)
    assert "s->machine->pci_shared_display_level_ = s->display;" in sync_code
    assert "s->machine->pci_shared_usb_level_ = s->usb;" in sync_code
    assert "OpenPICRaiseInput" not in sync_code
    assert "OpenPICLowerInput" not in sync_code

    snap_src = VM_SNAPSHOT_RT.read_text()
    restore_devs = _extract_fn(snap_src, "static bool RestoreDevicesSection(")
    assert "nw->ati_rage128_probe().irq_fn != nullptr" in restore_devs
    assert "nw->SyncPciSharedIRQLevels(display_asserted, usb_asserted);" in restore_devs


def test_restart_resets_bus_wiring_before_rebind(tmp_path):
    wiring = (MACHINE_RESTART.parent / "newworld_bus_wiring.cpp").read_text()
    restart = _extract_fn(MACHINE_RESTART.read_text(), "bool ns_newworld_reset_machine(")
    assert (restart.index("newworld_runtime_stop()") < restart.index("ResetRuntimeForRestart()")
            < restart.index("newworld_bus_wiring_reset_for_restart()") < restart.index("BindRuntime()"))
    reset = _extract_fn(wiring, "bool newworld_bus_wiring_reset_for_restart(")
    route = _extract_fn(wiring, "static void reset_usb_route_locked(")
    cpp = tmp_path / "restart.cpp"
    cpp.write_text("""
#include <atomic>
#include <cassert>
#include <cstdint>
struct Route { bool relative, absolute_valid; int buttons; };
Route usb_host_mouse_route{true, true, 1};
bool usb_mouse_selected = false, usb_mouse_initial_selection = true;
bool usb_on = true, usb_hid_claim_warned = true, usb_hid_gamepad_configured_logged = true;
int usb_hid_claim_frames = 99, g_adb_tail = 1, g_adb_retire_gate = 1;
bool g_adb_retire_gate_init = true, bridge_known = true, bridge_was_ready = true;
int bridge_keyboard_addr = 1, bridge_mouse_addr = 2;
std::atomic<int> g_atapi_pacing_pending_deadline{3};
constexpr int USB_OHCI_CORE99_BASE = 1;
bool MMIOBusWithRegion(int, void (*fn)(void *), void *arg) { fn(arg); return true; }
""" + route + "\n" + reset + """
int main() {
    assert(newworld_bus_wiring_reset_for_restart());
    assert(usb_mouse_selected && usb_host_mouse_route.relative);
    assert(!usb_host_mouse_route.buttons && !usb_host_mouse_route.absolute_valid);
    assert(!usb_hid_claim_frames && !usb_hid_claim_warned && !usb_hid_gamepad_configured_logged);
    assert(!g_adb_tail && !g_adb_retire_gate && !g_adb_retire_gate_init);
    assert(!bridge_known && !bridge_was_ready && !bridge_keyboard_addr && !bridge_mouse_addr);
    assert(!g_atapi_pacing_pending_deadline);
}
""")
    exe = tmp_path / "restart"
    subprocess.run(["c++", "-std=c++17", str(cpp), "-o", str(exe)], check=True, timeout=30)
    subprocess.run([str(exe)], check=True, timeout=10)


def test_unclassic_snapshot_guards():
    source = VM_SNAPSHOT_RT.read_text()
    assert source.count("if (ns_unclassic_snapshot_blocked())") == 2
    guard = _extract_fn(EMUL_OP.read_text(), "bool ns_unclassic_snapshot_blocked(")
    for condition in ("NS_UNCLASSIC_DIR", "NS_UNCLASSIC_PAIR", "unclassic.active_sessions()"):
        assert condition in guard
    restore = _extract_fn(EMUL_OP.read_text(), "void ns_emul_op_on_snapshot_restore(")
    assert "unclassic.reset();" in restore
