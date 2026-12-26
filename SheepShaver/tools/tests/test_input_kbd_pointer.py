#!/usr/bin/env python3
"""Host C++17 + SDL3-header contract tests for keyboard focus release, layout vs hold timing,
and fractional motion / held-button reset across capture and warm restart (Issue #205 S3).

Compiles directly against production headers (no function-body slicing of video_sdl3.cpp
and no runtime -lSDL3 link needed):
  - SheepShaver/src/SDL/sdl3_keymap.h
  - SheepShaver/src/SDL/sdl3_input_state.h
  - SheepShaver/src/SDL/input_lockout.h
  - SheepShaver/src/include/adb_hle_key_ring.h
  - SheepShaver/src/include/adb_keycodes.h
  - SheepShaver/src/include/edge_release.h
  - SheepShaver/src/include/motion_accumulator.h

Thin source-wiring assertions verify video_sdl3.cpp delegates to those headers, matching
test_input_lockout_sdl.py's pattern.

SCOPE AND EPISTEMIC LIMITS
--------------------------
- VERIFIED (when this test passes on a host with SDL3 headers):
  * Focus-loss release of host-held modifiers/keys/buttons via sdl3_release_host_holds_on_focus_lost()
    with no stuck Shift and no duplicate release on subsequent KEY_UP/BUTTON_UP, while
    preserving VNC-held inputs and gating on SDL_GetWindowID(sdl_window).
  * Left/right Control distinctness through SDLInputHolds + adb_keycodes.h + ADB key_states
    bit layout: holding both Control keys and releasing either keeps guest Control down
    until the second release.
  * Layout mapping (sdl3_key_to_mac_keycode() plus independent synthetic US vs. German
    QWERTZ KCHR byte decoders) separated from key-hold duration (5 ms, 15 ms, 30 ms taps
    over ADBHleKeyRing with an 11 ms autopoll clock).
  * Unit-scale MotionAccumulator behavior across uninterrupted capture, grab/ungrab reset,
    and same-PID warm restart (sdl3_reset_input_holds_for_restart() +
    sdl3_reset_edge_release_buttons()), including stale held buttons/keys/edge-release masks.
  * Real production-header negative-control mutations compiled in a temp copy.
- UNMEASURED:
  * Live Mac OS 9.2.2 guest behavior (SimpleText saved bytes under real Apple US/German
    KCHR resources, real Cocoa focus-switch event ordering, real USB OHCI / ADB autopoll
    timing, and live game capture/warm-restart sessions).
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
    """Headers-only SDL3 flags (no --libs link; harness uses SDL types/enums only)."""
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
        r"^(?:static )?(?:inline )?(?:extern \"C\" )?[^\n;]*\b"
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
#include "adb_hle_key_ring.h"
#include "adb_keycodes.h"
#include "edge_release.h"
#include "input_lockout.h"
#include "motion_accumulator.h"
#include "sdl3_input_state.h"
#include "sdl3_keymap.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static std::vector<int> g_key_downs;
static std::vector<int> g_key_ups;
static std::vector<unsigned> g_mouse_ups;
static uint8_t key_states[16];
static ADBHleKeyRing g_hle_ring;
static ADBOwedKeyUps g_hle_owed;

static std::atomic<bool> ctrl_down{false};
static std::atomic<bool> opt_down{false};
static std::atomic<bool> cmd_down{false};
static std::atomic<bool> suppress_capture_click_release{false};
static std::atomic<bool> suppress_hotkey_f5_release{false};
static std::atomic<uint32_t> s_sleep_swallow_scancode{0};
static std::atomic<uint32_t> s_sleep_swallow_mouse_button{0};

static SDLInputHolds<128> guest_keys;
static SDLInputHolds<3> guest_buttons;
static MotionAccumulator motion_accum_x, motion_accum_y;
static EdgeReleaseTracker edge_release;
static unsigned edge_release_buttons = 0;
static unsigned edge_release_vnc_buttons = 0;
static bool edge_release_pending = false;

static inline bool matrix_held(int code) {
    return code >= 0 && code < 128 &&
           (key_states[code >> 3] & (1u << (~code & 7))) != 0;
}

static void fail(const char *msg) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
}

static void require(bool cond, const char *msg) {
    if (!cond) fail(msg);
}

static void ADBKeyDown(int code) {
    g_key_downs.push_back(code);
    if (code >= 0 && code < 128) {
        key_states[code >> 3] |= (uint8_t)(1u << (~code & 7));
        adb_hle_key_ring_offer(&g_hle_ring, &g_hle_owed, (uint8_t)code);
    }
}

static void ADBKeyUp(int code) {
    g_key_ups.push_back(code);
    if (code >= 0 && code < 128) {
        key_states[code >> 3] &= (uint8_t)~(1u << (~code & 7));
        adb_hle_key_ring_offer(&g_hle_ring, &g_hle_owed, (uint8_t)(code | 0x80));
    }
}

static void HostMouseUp(unsigned button) {
    g_mouse_ups.push_back(button);
}

static void reset_all(void) {
    g_key_downs.clear();
    g_key_ups.clear();
    g_mouse_ups.clear();
    std::memset(key_states, 0, sizeof(key_states));
    std::memset(&g_hle_ring, 0, sizeof(g_hle_ring));
    std::memset(&g_hle_owed, 0, sizeof(g_hle_owed));
    ctrl_down.store(false);
    opt_down.store(false);
    cmd_down.store(false);
    suppress_capture_click_release.store(false);
    suppress_hotkey_f5_release.store(false);
    s_sleep_swallow_scancode.store(0);
    s_sleep_swallow_mouse_button.store(0);
    guest_keys.clear();
    guest_buttons.clear();
    motion_accum_x.reset();
    motion_accum_y.reset();
    edge_release.configure(true, 250, 80, kEdgeAll);
    edge_release.reset(800, 600, 400, 300, 0);
    edge_release_buttons = 0;
    edge_release_vnc_buttons = 0;
    edge_release_pending = false;
}

static void feed_key(int code, bool vnc, bool down) {
    if (code >= 0 && code != 0x39 && guest_keys.update((unsigned)code, vnc, down)) {
        if (down) ADBKeyDown(code);
        else ADBKeyUp(code);
        sdl3_sync_hotkey_modifiers(guest_keys, ctrl_down, opt_down, cmd_down);
    }
}

static void feed_button(unsigned button, bool vnc, bool down) {
    if (guest_buttons.update(button, vnc, down)) {
        if (!down) HostMouseUp(button);
    }
    if (button < 32) {
        unsigned &mask = vnc ? edge_release_vnc_buttons : edge_release_buttons;
        if (down) mask |= (1u << button);
        else mask &= ~(1u << button);
    }
    edge_release.set_buttons_down((edge_release_buttons | edge_release_vnc_buttons) != 0);
}

static void do_focus_loss(void) {
    sdl3_release_host_holds_on_focus_lost(
        guest_keys, guest_buttons, ctrl_down, opt_down, cmd_down,
        [](unsigned code) { ADBKeyUp((int)code); },
        [](unsigned button) { HostMouseUp(button); });
    edge_release_buttons = 0;
    edge_release.set_buttons_down(edge_release_vnc_buttons != 0);
}

static void do_restart_reset(void) {
    motion_accum_x.reset();
    motion_accum_y.reset();
    sdl3_reset_input_holds_for_restart(
        guest_keys, guest_buttons, ctrl_down, opt_down, cmd_down,
        suppress_capture_click_release, suppress_hotkey_f5_release,
        s_sleep_swallow_scancode, s_sleep_swallow_mouse_button);
    sdl3_reset_edge_release_buttons(
        edge_release_buttons, edge_release_vnc_buttons, edge_release_pending, edge_release);
}

static int count_val(const std::vector<int> &v, int target) {
    int n = 0;
    for (int x : v) if (x == target) n++;
    return n;
}

// Independent synthetic ASCII-only KCHR decoder (no Apple tables).
// Maps raw Mac keycodes 0x00 ('a'), 0x06 (ANSI Z / DE Y), 0x10 (ANSI Y / DE Z).
static char decode_synthetic_kchr(const char *layout, int mac_code, bool shift) {
    char ch = '?';
    if (mac_code == 0x00) ch = 'a';
    else if (mac_code == 0x06) ch = (std::strcmp(layout, "de") == 0) ? 'y' : 'z';
    else if (mac_code == 0x10) ch = (std::strcmp(layout, "de") == 0) ? 'z' : 'y';
    else if (mac_code == 0x08) ch = 'c';
    else return 0;
    if (shift && ch >= 'a' && ch <= 'z') ch = (char)(ch - ('a' - 'A'));
    return ch;
}

struct TapResult {
    std::string bytes;
    int held_polls;
    char next_unmod;
    bool next_shift_held;
};

static TapResult run_tap_with_autopoll(const char *layout, int mac_code,
                                       bool with_shift, int hold_ms,
                                       bool drop_shift_up) {
    reset_all();
    // Deterministic 11 ms autopoll cadence (matching ADB autopoll note in tools.rs).
    const int kPollMs = 11;
    const int kLeadMs = with_shift ? 4 : 0;

    struct ScheduledEdge { int t_ms; int code; bool down; };
    std::vector<ScheduledEdge> edges;
    int t = 0;
    if (with_shift) {
        edges.push_back({t, ADBModifierKeycode(ADB_MODIFIER_SHIFT_LEFT), true});
        t += kLeadMs;
    }
    edges.push_back({t, mac_code, true});
    t += hold_ms;
    edges.push_back({t, mac_code, false});
    if (with_shift && !drop_shift_up) {
        t += kLeadMs;
        edges.push_back({t, ADBModifierKeycode(ADB_MODIFIER_SHIFT_LEFT), false});
    }
    const int next_a_down = t + 2 * kPollMs;
    const int next_a_up = next_a_down + 15;
    edges.push_back({next_a_down, 0x00, true});
    edges.push_back({next_a_up, 0x00, false});

    std::string saved;
    char next_ch = 0;
    bool next_shift = false;
    bool guest_shift = false;
    int held_polls = 0;
    const int key_down_t = with_shift ? kLeadMs : 0;
    const int key_up_t = key_down_t + hold_ms;

    size_t ei = 0;
    const int end_t = next_a_up + 2 * kPollMs;
    for (int now = 0; now <= end_t; now++) {
        while (ei < edges.size() && edges[ei].t_ms == now) {
            feed_key(edges[ei].code, false, edges[ei].down);
            ei++;
        }
        if (now > 0 && (now % kPollMs) == 0) {
            if (now > key_down_t && now < key_up_t && matrix_held(mac_code))
                held_polls++;
            uint8_t ev = 0;
            while (adb_hle_key_ring_pop(&g_hle_ring, &ev)) {
                adb_hle_key_ring_refill(&g_hle_ring, &g_hle_owed);
                const bool up = (ev & 0x80) != 0;
                const int code = ev & 0x7f;
                if (ADBModifierMatches(ADB_MODIFIER_SHIFT_LEFT, code)) {
                    guest_shift = !up;
                } else if (!up) {
                    const char ch = decode_synthetic_kchr(layout, code, guest_shift);
                    if (now < next_a_down) {
                        saved.push_back(ch);
                    } else {
                        next_ch = ch;
                        next_shift = guest_shift;
                    }
                }
            }
        }
    }
    require(adb_hle_key_ring_conserved(&g_hle_ring), "HLE key ring conserved");
    require(g_hle_ring.lost_up == 0, "no lost key-up");
    require(g_hle_ring.overflow == 0, "no ring overflow");
    require(g_hle_owed.count == 0, "no owed key-up left pending");
    return {saved, held_polls, next_ch, next_shift};
}

static void run_mode(const std::string &mode) {
    reset_all();
    const int lshift = ADBModifierKeycode(ADB_MODIFIER_SHIFT_LEFT);
    const int lctrl = ADBModifierKeycode(ADB_MODIFIER_CONTROL_LEFT);
    const int lopt = ADBModifierKeycode(ADB_MODIFIER_OPTION_LEFT);
    const int cmd = ADBModifierKeycode(ADB_MODIFIER_COMMAND);

    if (mode == "focus_loss_releases_once") {
        feed_key(lshift, false, true);
        feed_key(lctrl, false, true);
        feed_key(lopt, false, true);
        feed_key(cmd, false, true);
        feed_button(0, false, true);
        require(guest_keys.held(lshift) && matrix_held(lshift), "shift held before focus loss");
        require(ctrl_down && opt_down && cmd_down, "hotkeys held before focus loss");

        do_focus_loss();

        require(!guest_keys.held(lshift) && !matrix_held(lshift), "shift released on focus loss");
        require(count_val(g_key_ups, lshift) == 1, "exactly one shift release");
        require(count_val(g_key_ups, lctrl) == 1, "exactly one ctrl release");
        require(count_val(g_key_ups, lopt) == 1, "exactly one option release");
        require(count_val(g_key_ups, cmd) == 1, "exactly one cmd release");
        require(g_mouse_ups.size() == 1 && g_mouse_ups[0] == 0, "button 0 released once");
        require(!ctrl_down && !opt_down && !cmd_down, "hotkey modifiers cleared");
        require(edge_release_buttons == 0, "edge_release_buttons cleared");

        // Late synthetic KEY_UP / BUTTON_UP (e.g. from SDL_ResetKeyboard) must not duplicate.
        feed_key(sdl3_key_to_mac_keycode(SDL_SCANCODE_LSHIFT, SDLK_LSHIFT), false, false);
        feed_button(0, false, false);
        require(count_val(g_key_ups, lshift) == 1, "no duplicate shift release after late key-up");
        require(g_mouse_ups.size() == 1, "no duplicate mouse release after late button-up");

        // Next unmodified key 'a' sees Shift clear.
        feed_key(sdl3_key_to_mac_keycode(SDL_SCANCODE_A, SDLK_A), false, true);
        require(!matrix_held(lshift) && matrix_held(0x00), "next 'a' is unmodified");
        feed_key(sdl3_key_to_mac_keycode(SDL_SCANCODE_A, SDLK_A), false, false);
        return;
    }

    if (mode == "focus_loss_preserves_vnc") {
        feed_key(lshift, true, true);   // VNC holds Shift
        feed_key(lshift, false, true);  // host also holds Shift
        feed_key(lctrl, false, true);   // host-only Ctrl
        feed_button(1, true, true);     // VNC holds right button
        do_focus_loss();
        require(count_val(g_key_ups, lctrl) == 1, "host-only ctrl released");
        require(count_val(g_key_ups, lshift) == 0, "shared VNC+host shift stays down");
        require(guest_keys.held(lshift), "VNC shift still held");
        require(guest_buttons.held(1), "VNC button 1 still held");
        feed_key(lshift, false, false); // late host Shift key-up cannot release VNC Shift
        require(guest_keys.held(lshift) && count_val(g_key_ups, lshift) == 0,
                "late host key-up cannot drop VNC shift");
        feed_key(lshift, true, false);  // VNC Shift release drops it once
        require(!guest_keys.held(lshift) && count_val(g_key_ups, lshift) == 1,
                "VNC release drops shift once");
        return;
    }

    if (mode == "dual_ctrl") {
        const int lc = sdl3_key_to_mac_keycode(SDL_SCANCODE_LCTRL, SDLK_LCTRL);
        const int rc = sdl3_key_to_mac_keycode(SDL_SCANCODE_RCTRL, SDLK_RCTRL);
        require(lc == 0x36 && rc == 0x7d, "distinct ADB left/right Control codes");
        feed_key(lc, false, true);
        feed_key(rc, false, true);
        require(ctrl_down && matrix_held(lc) && matrix_held(rc), "both controls held");
        feed_key(lc, false, false);
        require(ctrl_down && !matrix_held(lc) && matrix_held(rc),
                "releasing left control keeps right control down");
        feed_key(sdl3_key_to_mac_keycode(SDL_SCANCODE_C, SDLK_C), false, true);
        require(ctrl_down && matrix_held(rc) && matrix_held(0x08),
                "chord key sees control still held");
        feed_key(sdl3_key_to_mac_keycode(SDL_SCANCODE_C, SDLK_C), false, false);
        feed_key(rc, false, false);
        require(!ctrl_down && !matrix_held(rc), "second release drops control");

        // Reverse order: release right first, left stays down.
        feed_key(lc, false, true);
        feed_key(rc, false, true);
        feed_key(rc, false, false);
        require(ctrl_down && matrix_held(lc) && !matrix_held(rc),
                "releasing right control keeps left control down");
        feed_key(lc, false, false);
        require(!ctrl_down && !matrix_held(lc), "second release drops left control");
        return;
    }

    if (mode == "layout_vs_hold") {
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_Y, SDLK_Y) == 0x10, "US Y -> 0x10");
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_Z, SDLK_Z) == 0x06, "US Z -> 0x06");
        // German QWERTZ keysym path: physical Y key reports SDLK_Z -> 0x06, Z -> SDLK_Y -> 0x10.
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_Y, SDLK_Z) == 0x06, "DE SDLK_Z -> 0x06");
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_Z, SDLK_Y) == 0x10, "DE SDLK_Y -> 0x10");
        // ISO non-US backslash key is layout-invariant by scancode.
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_NONUSBACKSLASH, SDLK_LESS) == 0x0a,
                "DE ISO < key -> 0x0a");
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_GRAVE, 167u) == 0x32,
                "DE section key -> 0x32");
        // Non-ASCII German umlauts/sharp-s are outside the ASCII keysym table.
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_APOSTROPHE, 0x00e4u) == SDL3_KEYCODE_INVALID,
                "DE a-umlaut unmapped in keysym switch");
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_SEMICOLON, 0x00f6u) == SDL3_KEYCODE_INVALID,
                "DE o-umlaut unmapped in keysym switch");
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_LEFTBRACKET, 0x00fcu) == SDL3_KEYCODE_INVALID,
                "DE u-umlaut unmapped in keysym switch");
        require(sdl3_key_to_mac_keycode(SDL_SCANCODE_MINUS, 0x00dfu) == SDL3_KEYCODE_INVALID,
                "DE sharp-s unmapped in keysym switch");

        const int holds[3] = {5, 15, 30};
        const int expected_polls[3] = {0, 1, 2};
        const char *layouts[2] = {"us", "de"};
        const int physical_y_slot = 0x10; // US 'y', DE 'z'
        for (int li = 0; li < 2; li++) {
            const char expected_plain = (li == 0) ? 'y' : 'z';
            const char expected_shift = (li == 0) ? 'Y' : 'Z';
            for (int hi = 0; hi < 3; hi++) {
                TapResult plain = run_tap_with_autopoll(
                    layouts[li], physical_y_slot, false, holds[hi], false);
                require(plain.bytes.size() == 1 && plain.bytes[0] == expected_plain,
                        "plain tap saved byte matches layout regardless of duration");
                require(plain.held_polls == expected_polls[hi],
                        "plain tap held poll count matches hold duration");
                require(plain.next_unmod == 'a' && !plain.next_shift_held,
                        "next unmodified key is lowercase 'a' after plain tap");

                const int key_down_t = (li >= 0) ? 4 : 0; // matches kLeadMs = 4
                const int key_up_t = key_down_t + holds[hi];
                const int expected_shifted_polls =
                    ((key_up_t - 1) / 11) - (key_down_t / 11);
                TapResult shifted = run_tap_with_autopoll(
                    layouts[li], physical_y_slot, true, holds[hi], false);
                require(shifted.bytes.size() == 1 && shifted.bytes[0] == expected_shift,
                        "shifted tap saved byte matches layout regardless of duration");
                require(shifted.held_polls == expected_shifted_polls,
                        "shifted tap held poll count matches hold duration");
                require(shifted.next_unmod == 'a' && !shifted.next_shift_held,
                        "next unmodified key is lowercase 'a' after shifted tap");
            }
        }
        return;
    }

    if (mode == "motion_grab_and_restart") {
        // 1. Two 0.5-unit steps within one grab emit 0 then 1 (total 1).
        motion_accum_x.reset();
        motion_accum_y.reset();
        require(motion_accum_x.accumulate(0.5f) == 0, "first 0.5 step holds residue");
        require(motion_accum_x.accumulate(0.5f) == 1, "second 0.5 step in same grab emits 1");
        require(motion_accum_y.accumulate(-0.5f) == 0, "first -0.5y holds residue");
        require(motion_accum_y.accumulate(-0.5f) == -1, "second -0.5y in same grab emits -1");

        // 2. Split across capture release/recapture: expect 0, then 1 after another 0.5.
        require(motion_accum_x.accumulate(0.5f) == 0, "seed 0.5x before ungrab");
        require(motion_accum_y.accumulate(0.5f) == 0, "seed 0.5y before ungrab");
        motion_accum_x.reset(); // ungrab_mouse()
        motion_accum_y.reset();
        motion_accum_x.reset(); // grab_mouse()
        motion_accum_y.reset();
        require(motion_accum_x.accumulate(0.5f) == 0, "post-recapture first 0.5x emits 0");
        require(motion_accum_x.accumulate(0.5f) == 1, "post-recapture second 0.5x emits 1");
        require(motion_accum_y.accumulate(0.5f) == 0, "post-recapture first 0.5y emits 0");
        require(motion_accum_y.accumulate(0.5f) == 1, "post-recapture second 0.5y emits 1");

        // 3. Split across same-PID warm restart with stale held buttons, keys, and flags.
        require(motion_accum_x.accumulate(0.5f) == 0, "seed 0.5x before warm restart");
        require(motion_accum_y.accumulate(-0.5f) == 0, "seed -0.5y before warm restart");
        feed_button(0, false, true);
        feed_button(1, true, true);
        feed_key(lshift, false, true);
        feed_key(lctrl, false, true);
        edge_release_pending = true;
        suppress_capture_click_release.store(true);
        suppress_hotkey_f5_release.store(true);
        s_sleep_swallow_scancode.store(0x04);
        s_sleep_swallow_mouse_button.store(1);

        do_restart_reset();

        require(motion_accum_x.accumulate(0.5f) == 0, "post-restart first 0.5x emits 0");
        require(motion_accum_x.accumulate(0.5f) == 1, "post-restart second 0.5x emits 1");
        require(motion_accum_y.accumulate(-0.5f) == 0, "post-restart first -0.5y emits 0");
        require(motion_accum_y.accumulate(-0.5f) == -1, "post-restart second -0.5y emits -1");

        require(!guest_buttons.held(0), "host button 0 cleared across restart");
        require(!guest_buttons.held(1), "VNC button 1 cleared across restart");
        require(guest_buttons.update(0, false, true), "Gen-2 first click not swallowed");
        require(guest_buttons.update(1, true, true), "Gen-2 first VNC click not swallowed");
        require(!guest_keys.held(lshift), "shift cleared across restart");
        require(!guest_keys.held(lctrl), "ctrl cleared across restart");
        require(!ctrl_down && !opt_down && !cmd_down, "hotkey modifiers cleared on restart");
        require(guest_keys.update(lshift, false, true), "Gen-2 first shift press not swallowed");
        require(edge_release_buttons == 0 && edge_release_vnc_buttons == 0 &&
                !edge_release_pending, "edge release state cleared on restart");
        require(!suppress_capture_click_release.load(), "capture click suppress cleared");
        require(!suppress_hotkey_f5_release.load(), "hotkey f5 suppress cleared");
        require(s_sleep_swallow_scancode.load() == 0 &&
                s_sleep_swallow_mouse_button.load() == 0, "sleep swallow cleared");
        return;
    }

    if (mode == "nc_short_tap_stuck_shift") {
        TapResult r = run_tap_with_autopoll("us", 0x10, true, 5, true);
        require(r.next_unmod == 'a' && !r.next_shift_held,
                "expected failure: dropped Shift-up turns next 'a' into 'A'");
        return;
    }

    if (mode == "nc_layout_swap") {
        TapResult de_plain = run_tap_with_autopoll("de", 0x10, false, 15, false);
        require(de_plain.bytes == "y",
                "expected failure: DE 0x10 must not match US 'y'");
        return;
    }

    if (mode == "nc_duration_conflated") {
        TapResult r = run_tap_with_autopoll("us", 0x10, false, 15, false);
        require(r.held_polls == 0,
                "expected failure: 15 ms tap must span 1 autopoll, not 0");
        return;
    }

    fail("unrecognized mode");
}

int main(int argc, char **argv) {
    if (argc != 2) fail("expected single mode argument");
    const std::string mode = argv[1];
    run_mode(mode);
    std::printf("PASS %s\n", mode.c_str());
    return 0;
}
'''


def _compile_harness(
    test: unittest.TestCase,
    tmpdir: Path,
    sdl_override: Path | None = None,
    inc_override: Path | None = None,
    name: str = "test_input_kbd_pointer",
) -> Path:
    sdl3_cflags = _sdl3_cflags(test)
    cpp = tmpdir / f"{name}.cpp"
    exe = tmpdir / name
    cpp.write_text(HARNESS_CPP, encoding="utf-8")
    sdl_inc = sdl_override if sdl_override is not None else SDL_DIR
    shared_inc = inc_override if inc_override is not None else SHARED_INCLUDE
    cmd = [
        *_cxx(),
        "-std=c++17",
        "-O1",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fsanitize=address,undefined",
        *sdl3_cflags,
        "-I",
        str(sdl_inc),
        "-I",
        str(shared_inc),
        "-o",
        str(exe),
        str(cpp),
    ]
    cc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    test.assertEqual(cc.returncode, 0, f"compile failed ({name}):\n{cc.stdout}\n{cc.stderr}")
    return exe


class InputKbdPointerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.video_src = VIDEO_SDL3_CPP.read_text(encoding="utf-8")
        cls.input_lockout_src = (SDL_DIR / "input_lockout.h").read_text(encoding="utf-8")
        cls._tmpdir = tempfile.TemporaryDirectory()
        cls.tmpdir = Path(cls._tmpdir.name)
        cls._exe: Path | None = None

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmpdir.cleanup()

    def _exe_path(self) -> Path:
        if self.__class__._exe is None:
            for hdr in ("sdl3_keymap.h", "sdl3_input_state.h"):
                self.assertTrue(
                    (SDL_DIR / hdr).exists(),
                    f"missing extracted production header SheepShaver/src/SDL/{hdr}",
                )
            self.__class__._exe = _compile_harness(self, self.tmpdir)
        return self.__class__._exe

    def _run_mode(self, mode: str, exe: Path | None = None) -> subprocess.CompletedProcess[str]:
        target = exe if exe is not None else self._exe_path()
        return subprocess.run([str(target), mode], capture_output=True, text=True, timeout=30)

    def _run_mutated_header(
        self,
        name: str,
        rel_header: tuple[str, str],
        target: str,
        replacement: str,
        mode: str,
        needle: str,
    ) -> None:
        """Copy production header directory, mutate one real production line, compile & assert FAIL."""
        base_dir, filename = rel_header
        mut_root = self.tmpdir / f"mut_{name}"
        sdl_copy = mut_root / "SDL"
        inc_copy = mut_root / "include"
        shutil.copytree(SDL_DIR, sdl_copy, dirs_exist_ok=True)
        shutil.copytree(SHARED_INCLUDE, inc_copy, dirs_exist_ok=True)
        hdr_path = (sdl_copy if base_dir == "SDL" else inc_copy) / filename
        orig = hdr_path.read_text(encoding="utf-8")
        self.assertIn(target, orig, f"mutation target missing in {filename}: {target!r}")
        hdr_path.write_text(orig.replace(target, replacement, 1), encoding="utf-8")
        exe = _compile_harness(
            self,
            mut_root,
            sdl_override=sdl_copy,
            inc_override=inc_copy,
            name=f"mut_{name}",
        )
        r = self._run_mode(mode, exe=exe)
        self.assertNotEqual(r.returncode, 0, f"mutant {name} unexpectedly passed")
        self.assertIn(needle, r.stderr, f"mutant {name} failed for wrong reason: {r.stderr}")

    def test_item1_focus_loss_wired_in_video_sdl3(self) -> None:
        handle_src = extract_function(self.video_src, "handle_events")
        self.assertIn("case SDL_EVENT_WINDOW_FOCUS_LOST:", handle_src)
        focus_idx = handle_src.index("case SDL_EVENT_WINDOW_FOCUS_LOST:")
        focus_tail = handle_src[focus_idx : focus_idx + 500]
        self.assertIn("SDL_GetWindowID(sdl_window)", focus_tail)
        self.assertIn("sdl3_release_host_holds_on_focus_lost(", focus_tail)
        self.assertIn("edge_release_buttons = 0;", focus_tail)
        sync_src = extract_function(self.video_src, "sync_hotkey_modifiers")
        self.assertIn("sdl3_sync_hotkey_modifiers(", sync_src)

    def test_item1_focus_loss_and_dual_ctrl(self) -> None:
        for mode in ("focus_loss_releases_once", "focus_loss_preserves_vnc", "dual_ctrl"):
            r = self._run_mode(mode)
            self.assertEqual(r.returncode, 0, f"{mode} failed:\n{r.stdout}\n{r.stderr}")

    def test_item1_negative_controls_mutate_production_headers(self) -> None:
        self._exe_path()  # ensure headers exist first
        # NC-1a: drop keys.release_host(key_up) from sdl3_input_state.h.
        self._run_mutated_header(
            "focus_loss_no_release",
            ("SDL", "sdl3_input_state.h"),
            "keys.release_host(key_up);",
            "(void)key_up; /* mutant: skip key release on focus loss */",
            "focus_loss_releases_once",
            "shift released on focus loss",
        )
        # NC-1b: skip dedup in SDLInputHolds::release_host by invoking release unconditionally for 0x38.
        self._run_mutated_header(
            "focus_loss_dup_release",
            ("SDL", "sdl3_input_state.h"),
            "keys.release_host(key_up);",
            "key_up(0x38); keys.release_host(key_up);",
            "focus_loss_releases_once",
            "exactly one shift release",
        )
        # NC-1c: fold right Control onto left Control (0x36) in adb_keycodes.h.
        self._run_mutated_header(
            "dual_ctrl_folded",
            ("include", "adb_keycodes.h"),
            "case ADB_MODIFIER_CONTROL_RIGHT: return 0x7d;",
            "case ADB_MODIFIER_CONTROL_RIGHT: return 0x36;",
            "dual_ctrl",
            "distinct ADB left/right Control codes",
        )

    def test_item2_keymap_wired_in_event2keycode(self) -> None:
        ev_src = extract_function(self.video_src, "event2keycode")
        self.assertIn("sdl3_key_to_mac_keycode(key.scancode, key.key)", ev_src)

    def test_item2_layout_mapping_independent_of_hold_duration(self) -> None:
        r = self._run_mode("layout_vs_hold")
        self.assertEqual(r.returncode, 0, f"layout_vs_hold failed:\n{r.stdout}\n{r.stderr}")

    def test_item2_negative_controls_fail(self) -> None:
        # NC-2a: real production mutation breaking German QWERTZ Z mapping in sdl3_keymap.h.
        self._exe_path()
        self._run_mutated_header(
            "keymap_de_z_wrong",
            ("SDL", "sdl3_keymap.h"),
            "case SDLK_Z: return 0x06;",
            "case SDLK_Z: return 0x10;",
            "layout_vs_hold",
            "US Z -> 0x06",
        )
        for mode, needle in (
            ("nc_layout_swap", "DE 0x10 must not match"),
            ("nc_short_tap_stuck_shift", "dropped Shift-up"),
            ("nc_duration_conflated", "15 ms tap must span 1 autopoll"),
        ):
            r = self._run_mode(mode)
            self.assertNotEqual(r.returncode, 0, f"mutant {mode} unexpectedly passed")
            self.assertIn(needle, r.stderr, f"mutant {mode} failed for wrong reason: {r.stderr}")

    def test_item3_grab_and_restart_wired_in_video_sdl3(self) -> None:
        self.assertIn("void clear()", self.input_lockout_src)
        grab_src = extract_function(self.video_src, "driver_base::grab_mouse")
        ungrab_src = extract_function(self.video_src, "driver_base::ungrab_mouse")
        self.assertIn("reset_motion_accumulators();", grab_src)
        self.assertIn("reset_motion_accumulators();", ungrab_src)
        acc_reset = extract_function(self.video_src, "reset_motion_accumulators")
        self.assertIn("motion_accum_x.reset();", acc_reset)
        self.assertIn("motion_accum_y.reset();", acc_reset)
        restart_src = extract_function(self.video_src, "VideoPlatformResetForRestart")
        self.assertIn("reset_motion_accumulators();", restart_src)
        self.assertIn("sdl3_reset_input_holds_for_restart(", restart_src)
        self.assertIn("sdl3_reset_edge_release_buttons(", restart_src)

    def test_item3_fractional_motion_and_held_buttons_reset(self) -> None:
        r = self._run_mode("motion_grab_and_restart")
        self.assertEqual(
            r.returncode, 0, f"motion_grab_and_restart failed:\n{r.stdout}\n{r.stderr}"
        )

    def test_item3_negative_controls_mutate_production_headers(self) -> None:
        self._exe_path()
        # NC-3a: skip residue clearing in MotionAccumulator::reset().
        self._run_mutated_header(
            "motion_no_reset",
            ("include", "motion_accumulator.h"),
            "void reset() { residue = 0.0; }",
            "void reset() { /* mutant: keep stale residue */ }",
            "motion_grab_and_restart",
            "post-recapture first 0.5x emits 0",
        )
        # NC-3b: skip buttons.clear() in sdl3_reset_input_holds_for_restart().
        self._run_mutated_header(
            "restart_stale_button",
            ("SDL", "sdl3_input_state.h"),
            "buttons.clear();",
            "(void)buttons; /* mutant: leave stale Gen-1 button held */",
            "motion_grab_and_restart",
            "host button 0 cleared across restart",
        )
        # NC-3c: skip edge_buttons reset in sdl3_reset_edge_release_buttons().
        self._run_mutated_header(
            "restart_stale_edge_mask",
            ("SDL", "sdl3_input_state.h"),
            "edge_buttons = 0;",
            "(void)edge_buttons; /* mutant: leave stale edge-release mask */",
            "motion_grab_and_restart",
            "edge release state cleared on restart",
        )


if __name__ == "__main__":
    unittest.main()
