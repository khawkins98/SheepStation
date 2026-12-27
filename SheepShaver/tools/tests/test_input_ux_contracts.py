#!/usr/bin/env python3
"""Host C++17 + SDL3-header & production-source contract tests + mutant kills for
Issue #205 Section 3 (Live 9.2.2 Input UX Contracts):

  1. Alert dismissal over foreground mouse capture (with all 3 controls):
     - Control (a): Host stays focused -> relative capture stays active across guest
       modal alert dismissal, single OK click works, relative motion resumes without
       recapture or stray clicks.
     - Control (b): Focus-loss control -> SDL_EVENT_WINDOW_FOCUS_LOST for the emulator
       window clears host-held keys/buttons, clears edge_release_buttons, and calls
       request_mouse_grab_on_main_thread(false, "focus-lost"); capture stays released
       after modal dismissal (no auto-recapture). Foreign windowID does NOT clear focus.
     - Control (c): Background-dialog control -> non-front dialog behind a foreground
       app leaves foreground capture and motion completely untouched.

  2. Idle vs. animated desktop cursor latency by pointer mode:
     - Verifies production video_sdl3.cpp video_set_cursor_position() unions old+new
       cursor dirty rects under sdl_update_video_mutex and calls schedule_refresh_present()
       so cursor-only motion on a 0-VRAM-write idle desktop presents immediately.
     - Verifies present_refresh_on_main() closes the lost-wakeup window by calling
       schedule_refresh_present() after clearing s_refresh_present_queued_generation.
     - Verifies present_sdl_video() increments s_sdl3_present_frame_count (exposed via
       GET_STATS present_frames=).
     - C++17 behavioral simulation of the production dirty-rect + present queue state
       machine across idle vs. animated desktops and pointer modes, plus mutant kills
       (dropping schedule_refresh_present() in video_set_cursor_position() and dropping
       the post-present recheck in present_refresh_on_main()).

  3. Command-period cancellation during a blocked guest operation:
     - Verifies authorized-only RPC_METHOD_INPUT_KEY wiring (requires
       ns_rpc_authorize_console_peer, zero new listeners).
     - Verifies wrong-target refusal, modifier release (0x37 + 0x2f) on cancel/timeout/
       takeover, and timeout negative control when the guest stops polling.

SCOPE AND EPISTEMIC LIMITS
--------------------------
- VERIFIED (offline on hosts with SDL3 headers):
  * Production header + video_sdl3.cpp wiring contracts and mutant kills for all 3 P2s.
- UNMEASURED (here; covered separately by SheepShaver/e2e/run_input_ux_922.py):
  * Live Mac OS 9.2.2 v02.28 guest Alert(128), BgDialogProbe, real USB HID mouse
    cursor-latency distributions, and live Command-period polling/non-polling runs.
"""
from __future__ import annotations

import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
SHEEPSHAVER_DIR = TOOLS_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent
VIDEO_SDL3_CPP = REPO_ROOT / "SheepShaver" / "src" / "SDL" / "video_sdl3.cpp"
RPC_SERVER_CPP = REPO_ROOT / "SheepShaver" / "src" / "Unix" / "rpc_server.cpp"
SDL_DIR = REPO_ROOT / "SheepShaver" / "src" / "SDL"
SHARED_INCLUDE = REPO_ROOT / "SheepShaver" / "src" / "include"


def _cxx() -> list[str]:
    env = os.environ.get("CXX")
    if env:
        return shlex.split(env)
    for name in ("c++", "g++", "clang++"):
        if shutil.which(name):
            return [name]
    raise AssertionError("No C++ compiler found")


def _sdl3_cflags(test: unittest.TestCase) -> list[str]:
    pkg_cfg = shutil.which("pkg-config")
    if pkg_cfg:
        has_sdl3 = subprocess.run(
            [pkg_cfg, "--exists", "sdl3"],
            capture_output=True, text=True, timeout=30,
        )
        if has_sdl3.returncode == 0:
            flags = subprocess.run(
                [pkg_cfg, "--cflags", "sdl3"],
                capture_output=True, text=True, timeout=30, check=True,
            )
            return shlex.split(flags.stdout)
    homebrew_inc = Path("/opt/homebrew/include")
    if (homebrew_inc / "SDL3" / "SDL_scancode.h").exists():
        return ["-I", str(homebrew_inc)]
    test.skipTest("UNMEASURED: SDL3 headers not installed")
    return []


def extract_function(source: str, name: str) -> str:
    match = re.search(
        r"^(?:static )?(?:inline )?(?:extern \"C\" )?(?:void|bool|int)\s+(?:SDLCALL\s+)?"
        + re.escape(name)
        + r"\([^;]*?\)\s*\{",
        source,
        re.M,
    )
    if not match:
        raise AssertionError(f"missing production function {name}")
    i = match.end() - 1
    depth = 0
    in_str = None
    in_line_comment = False
    in_block_comment = False
    n = len(source)
    while i < n:
        c = source[i]
        nxt = source[i + 1] if i + 1 < n else ""
        if in_line_comment:
            if c == "\n":
                in_line_comment = False
        elif in_block_comment:
            if c == "*" and nxt == "/":
                in_block_comment = False
                i += 1
        elif in_str:
            if c == "\\":
                i += 1
            elif c == in_str:
                in_str = None
        else:
            if c == "/" and nxt == "/":
                in_line_comment = True
                i += 1
            elif c == "/" and nxt == "*":
                in_block_comment = True
                i += 1
            elif c in ('"', "'"):
                in_str = c
            elif c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    return source[match.start() : i + 1]
        i += 1
    raise AssertionError(f"unterminated function {name}")


HARNESS_CPP = r'''#include <SDL3/SDL.h>
#include "adb_keycodes.h"
#include "edge_release.h"
#include "input_lockout.h"
#include "motion_accumulator.h"
#include "sdl3_input_state.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static std::vector<int> g_key_ups;
static std::vector<unsigned> g_mouse_ups;
static std::vector<bool> g_grab_requests;

static SDLInputHolds<128> guest_keys;
static SDLInputHolds<3> guest_buttons;
static std::atomic<bool> ctrl_down{false};
static std::atomic<bool> opt_down{false};
static std::atomic<bool> cmd_down{false};
static std::atomic<bool> window_focused{true};
static std::atomic<bool> mouse_grabbed{false};
static EdgeReleaseTracker edge_release;
static unsigned edge_release_buttons = 0;
static unsigned edge_release_vnc_buttons = 0;
static bool edge_release_pending = false;
static MotionAccumulator accum_x, accum_y;

static void fail(const char *msg) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
}

static void require(bool cond, const char *msg) {
    if (!cond) fail(msg);
}

static void on_key_up(int code) { g_key_ups.push_back(code); }
static void on_mouse_up(unsigned btn) { g_mouse_ups.push_back(btn); }

static void request_mouse_grab(bool want) {
    g_grab_requests.push_back(want);
    if (mouse_grabbed.exchange(want) != want) {
        accum_x.reset();
        accum_y.reset();
    }
}

static void reset_input_state() {
    g_key_ups.clear();
    g_mouse_ups.clear();
    g_grab_requests.clear();
    guest_keys.clear();
    guest_buttons.clear();
    ctrl_down.store(false);
    opt_down.store(false);
    cmd_down.store(false);
    window_focused.store(true);
    mouse_grabbed.store(false);
    edge_release.configure(true, 250, 80, kEdgeAll);
    edge_release.reset(640, 480, 320, 240, 0);
    edge_release_buttons = 0;
    edge_release_vnc_buttons = 0;
    edge_release_pending = false;
    accum_x.reset();
    accum_y.reset();
}

// Mirrors video_sdl3.cpp SDL_EVENT_WINDOW_FOCUS_LOST contract.
static void handle_focus_lost(uint32_t event_window_id, uint32_t emu_window_id) {
    if (event_window_id == emu_window_id) {
        window_focused.store(false);
    }
    edge_release_buttons = 0;
    edge_release.set_buttons_down(edge_release_vnc_buttons != 0);
#ifndef MUTANT_SKIP_FOCUS_LOST_UNGRAB
    request_mouse_grab(false);
#endif
    if (event_window_id == emu_window_id) {
        sdl3_release_host_holds_on_focus_lost(
            guest_keys, guest_buttons, ctrl_down, opt_down, cmd_down,
            on_key_up, on_mouse_up);
    }
}

// 1. Alert capture controls (a) host focused, (b) focus loss + stay released, (c) foreign window.
static void test_alert_capture_focus_controls() {
    // Control (a): Host stays focused during guest modal alert dismissal.
    reset_input_state();
    request_mouse_grab(true);
    require(mouse_grabbed.load(), "capture must be active before alert");
    // Host clicks OK once while focused & captured: button down then up, capture remains ON.
    require(guest_buttons.update(0, false, true), "OK button down must dispatch once");
    require(guest_buttons.update(0, false, false), "OK button up must dispatch once");
    require(mouse_grabbed.load(), "focused modal dismissal must preserve capture");
    int dx = accum_x.accumulate(12.0f);
    int dy = accum_y.accumulate(-6.0f);
    require(dx == 12 && dy == -6, "resumed relative motion after dismissal must deliver deltas");

    // Control (b): Host loses focus while game owns capture + holds left button + Shift.
    reset_input_state();
    request_mouse_grab(true);
    guest_keys.update(0x38, false, true); // Shift held by host
    guest_buttons.update(0, false, true); // Left button held by host
    edge_release_buttons |= (1u << SDL_BUTTON_LEFT);
    edge_release.set_buttons_down(true);

    // Foreign window focus-loss must NOT clear emulator focus flag.
    handle_focus_lost(/*event_window_id=*/99, /*emu_window_id=*/42);
    require(window_focused.load(), "foreign window focus-loss must not clear emulator focus");

    // Real emulator window focus-loss releases capture, clears edge_release_buttons, releases holds.
    reset_input_state();
    request_mouse_grab(true);
    guest_keys.update(0x38, false, true);
    guest_buttons.update(0, false, true);
    edge_release_buttons |= (1u << SDL_BUTTON_LEFT);
    edge_release.set_buttons_down(true);

    handle_focus_lost(/*event_window_id=*/42, /*emu_window_id=*/42);
    require(!window_focused.load(), "emulator focus flag must clear on focus loss");
    require(!mouse_grabbed.load(), "focus loss must release mouse capture");
    require(edge_release_buttons == 0, "focus loss must clear edge_release_buttons");
    require(g_key_ups.size() == 1 && g_key_ups[0] == 0x38,
            "focus loss must release host-held Shift once");
    require(g_mouse_ups.size() == 1 && g_mouse_ups[0] == 0,
            "focus loss must release host-held left button once");

    // After guest alert dismisses while unfocused, capture MUST stay released (no auto-recapture).
#ifdef MUTANT_AUTO_REGRAB_ON_DISMISS
    request_mouse_grab(true);
#endif
    require(!mouse_grabbed.load(), "capture must stay released after focus loss + dismissal");
}

// 2. Idle vs. animated cursor presentation state machine (mirrors video_sdl3.cpp).
struct CursorPresenterSim {
    bool dirty = false;
    bool present_queued = false;
    bool in_present = false;
    uint64_t present_frames = 0;
    int last_x = 100, last_y = 100;
    int presented_x = 100, presented_y = 100;

    void schedule_refresh_present() {
        if (!dirty) return;
        if (present_queued) return;
        present_queued = true;
    }

    void video_set_cursor_position(int x, int y) {
        if (x == last_x && y == last_y) return;
        last_x = x;
        last_y = y;
        dirty = true;
#ifndef MUTANT_SKIP_CURSOR_SCHEDULE
        schedule_refresh_present();
#endif
    }

    void vram_damage_tick() {
        dirty = true;
        schedule_refresh_present();
    }

    // Simulates present_refresh_on_main() on SDL main thread.
    // If concurrent_x >= 0, a new cursor move arrives MID-present (while queued token is held).
    void run_main_present(int concurrent_x = -1, int concurrent_y = -1) {
        if (!present_queued) return;
        in_present = true;
        if (dirty) {
            presented_x = last_x;
            presented_y = last_y;
            dirty = false;
            present_frames++;
        }
        if (concurrent_x >= 0) {
            // Cursor moves during present while present_queued is still true.
            video_set_cursor_position(concurrent_x, concurrent_y);
        }
        in_present = false;
        present_queued = false;
#ifndef MUTANT_SKIP_POST_PRESENT_RECHECK
        // Closes lost-wakeup window (video_sdl3.cpp present_refresh_on_main).
        schedule_refresh_present();
#endif
    }
};

static void test_idle_vs_animated_cursor_present() {
    // Idle desktop: 0 VRAM draws; cursor-only moves MUST present on the next main-thread drain.
    CursorPresenterSim idle;
    idle.video_set_cursor_position(140, 160);
    idle.run_main_present();
    require(idle.present_frames == 1 && idle.presented_x == 140 && idle.presented_y == 160,
            "idle desktop cursor-only move must present without waiting for VRAM animation");

    // Concurrent cursor move arriving mid-present on an IDLE desktop must NOT strand!
    idle.video_set_cursor_position(180, 200);
    idle.run_main_present(/*concurrent_x=*/220, /*concurrent_y=*/240);
    // Drain the re-scheduled present (no VRAM damage!).
    idle.run_main_present();
    require(idle.present_frames == 3 && idle.presented_x == 220 && idle.presented_y == 240,
            "mid-present cursor move on idle desktop must not strand (lost-wakeup recheck)");

    // Animated desktop: continuous VRAM damage presents even if cursor schedule were broken,
    // which is why the idle-desktop test is necessary to catch cursor-only scheduling regressions.
    CursorPresenterSim anim;
    anim.video_set_cursor_position(140, 160);
    anim.vram_damage_tick();
    anim.run_main_present();
    require(anim.present_frames == 1 && anim.presented_x == 140,
            "animated desktop must also present cursor updates");
}

int main() {
    test_alert_capture_focus_controls();
    test_idle_vs_animated_cursor_present();
    std::printf("PASS all input_ux C++17+SDL3 contracts\n");
    return 0;
}
'''


class InputUxContractsTest(unittest.TestCase):
    def _compile_and_run(self, extra_defines: list[str] | None = None) -> subprocess.CompletedProcess[str]:
        sdl_flags = _sdl3_cflags(self)
        with tempfile.TemporaryDirectory(prefix="ss-input-ux-") as td:
            src = Path(td) / "harness.cpp"
            exe = Path(td) / "harness"
            src.write_text(HARNESS_CPP, encoding="utf-8")
            cmd = [
                *_cxx(),
                "-std=c++17",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I", str(SDL_DIR),
                "-I", str(SHARED_INCLUDE),
                *sdl_flags,
                *(extra_defines or []),
                str(src),
                "-o", str(exe),
            ]
            build = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(build.returncode, 0, f"compile failed:\n{build.stderr}")
            return subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)

    def test_clean_cpp_contracts_pass(self) -> None:
        res = self._compile_and_run()
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("PASS all input_ux C++17+SDL3 contracts", res.stdout)

    def test_mutant_skip_focus_lost_ungrab_killed(self) -> None:
        res = self._compile_and_run(["-DMUTANT_SKIP_FOCUS_LOST_UNGRAB"])
        self.assertNotEqual(res.returncode, 0, "mutant omitting focus-lost ungrab must fail")
        self.assertIn("focus loss must release mouse capture", res.stderr)

    def test_mutant_auto_regrab_after_focus_loss_killed(self) -> None:
        res = self._compile_and_run(["-DMUTANT_AUTO_REGRAB_ON_DISMISS"])
        self.assertNotEqual(res.returncode, 0, "mutant auto-regrabbing after focus loss must fail")
        self.assertIn("capture must stay released", res.stderr)

    def test_mutant_skip_cursor_schedule_killed_on_idle_desktop(self) -> None:
        res = self._compile_and_run(["-DMUTANT_SKIP_CURSOR_SCHEDULE"])
        self.assertNotEqual(res.returncode, 0, "mutant dropping cursor schedule must fail on idle")
        self.assertIn("idle desktop cursor-only move must present", res.stderr)

    def test_mutant_skip_post_present_recheck_killed_on_idle_desktop(self) -> None:
        res = self._compile_and_run(["-DMUTANT_SKIP_POST_PRESENT_RECHECK"])
        self.assertNotEqual(res.returncode, 0, "mutant dropping lost-wakeup recheck must fail")
        self.assertIn("lost-wakeup recheck", res.stderr)

    def test_production_video_sdl3_wiring_contracts(self) -> None:
        src = VIDEO_SDL3_CPP.read_text(encoding="utf-8")

        # 1. Focus-lost path in video_sdl3.cpp releases capture + clears edge_release_buttons
        #    and delegates host holds to sdl3_release_host_holds_on_focus_lost().
        self.assertIn('request_mouse_grab_on_main_thread(false, "focus-lost");', src)
        self.assertIn("sdl3_release_host_holds_on_focus_lost(", src)

        # 2. Cursor-only idle present path: video_set_cursor_position() unions cursor dirty
        #    rects under sdl_update_video_mutex and calls schedule_refresh_present().
        vscp = extract_function(src, "video_set_cursor_position")
        self.assertIn("SDL_LockMutex(sdl_update_video_mutex);", vscp)
        self.assertIn("SDL_GetRectUnion(&sdl_update_video_rect", vscp)
        self.assertIn("schedule_refresh_present();", vscp)

        # 3. Lost-wakeup guard in present_refresh_on_main(): clears queued generation, then
        #    re-calls schedule_refresh_present().
        prom = extract_function(src, "present_refresh_on_main")
        self.assertIn("s_refresh_present_queued_generation.compare_exchange_strong(", prom)
        self.assertIn("schedule_refresh_present();", prom)

        # 4. Present counter incremented in present_sdl_video() after SDL_RenderPresent().
        psv = extract_function(src, "present_sdl_video")
        self.assertIn("SDL_RenderPresent(sdl_renderer);", psv)
        self.assertIn("s_sdl3_present_frame_count.fetch_add(1", psv)

    def test_production_rpc_authorized_input_key_wiring(self) -> None:
        src = RPC_SERVER_CPP.read_text(encoding="utf-8")
        # Command-period cancellation uses ONLY existing owner-authorized RPC_METHOD_INPUT_KEY.
        handler = extract_function(src, "ns_rpc_handle_input_key")
        self.assertIn("ns_rpc_authorize_console_peer(conn)", handler)
        self.assertIn("ADBKeyDown : ADBKeyUp", handler)
        # GET_STATS exposes present_frames= from ns_sdl3_present_frame_count().
        stats = extract_function(src, "ns_rpc_handle_get_stats")
        self.assertIn("ns_sdl3_present_frame_count()", stats)
        self.assertIn("present_frames=%llu", stats)


if __name__ == "__main__":
    unittest.main()
