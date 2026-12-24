"""Real SDL3 input-lockout regression and source contracts (#3335).

Compiles and runs a C++17 harness against real SDL3 and the shared production
predicate header (shared/SDL/input_lockout.h), including an explicit negative
control proving SDL_AddEventWatch() fails to drop events while
SDL_SetEventFilter() enforces lockout.
"""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[3]


def optional_sdl3_flags(test, *, libs=True):
    """Optional development metadata is not integration coverage when absent."""
    pkg = shutil.which("pkg-config")
    if not pkg:
        test.skipTest("UNMEASURED: pkg-config not available for SDL3 input-lockout fixture")
    flags = subprocess.run(
        [pkg, "--cflags", *(["--libs"] if libs else []), "sdl3"],
        capture_output=True,
        text=True, timeout=120,
    )
    if flags.returncode:
        test.skipTest(
            "UNMEASURED: SDL3 development metadata not known to pkg-config: "
            + flags.stderr.strip()
        )
    return flags.stdout.split()


def extract_function(source, name):
    match = re.search(
        r"^(?:static )?(?:inline )?[^\n;]*\b" + re.escape(name) + r"\([^;]*?\)\s*\{",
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


HARNESS_CPP = r'''
#include <SDL3/SDL.h>
#include "input_lockout.h"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static std::atomic<bool> g_lockout{false};
static SDL_EventFilter g_prev_filter = nullptr;
static void *g_prev_userdata = nullptr;
static int g_sentinel_calls = 0;

static bool SDLCALL lockout_filter(void *, SDL_Event *event) {
    if (ns_input_lockout_should_drop_event(event, g_lockout.load(std::memory_order_acquire)))
        return false;
    if (g_prev_filter)
        return g_prev_filter(g_prev_userdata, event);
    return true;
}

static bool SDLCALL sentinel_filter(void *, SDL_Event *) {
    g_sentinel_calls++;
    return true;
}

static SDL_Event make_motion(SDL_MouseID which, float x, float y) {
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.which = which;
    e.motion.x = x;
    e.motion.y = y;
    return e;
}

static SDL_Event make_button(Uint32 type, SDL_MouseID which, Uint8 button) {
    SDL_Event e{};
    e.type = type;
    e.button.which = which;
    e.button.button = button;
    return e;
}

static SDL_Event make_wheel(SDL_MouseID which, float y) {
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_WHEEL;
    e.wheel.which = which;
    e.wheel.y = y;
    return e;
}

static SDL_Event make_key(Uint32 type, SDL_KeyboardID which, SDL_Keycode key) {
    SDL_Event e{};
    e.type = type;
    e.key.which = which;
    e.key.key = key;
    return e;
}

static SDL_Event make_simple(Uint32 type) {
    SDL_Event e{};
    e.type = type;
    return e;
}

static void push_host_core_events() {
    SDL_Event evs[] = {
        make_motion(1, 100.0f, 200.0f),
        make_button(SDL_EVENT_MOUSE_BUTTON_DOWN, 1, SDL_BUTTON_LEFT),
        make_button(SDL_EVENT_MOUSE_BUTTON_UP, 1, SDL_BUTTON_LEFT),
        make_wheel(1, -1.0f),
        make_key(SDL_EVENT_KEY_DOWN, 1, SDLK_A),
        make_key(SDL_EVENT_KEY_UP, 1, SDLK_A),
    };
    for (auto &ev : evs) {
        SDL_PushEvent(&ev);
    }
}

static void push_host_extra_events() {
    SDL_Event evs[] = {
        make_simple(SDL_EVENT_TEXT_INPUT),
        make_simple(SDL_EVENT_TEXT_EDITING),
        make_simple(SDL_EVENT_DROP_FILE),
        make_simple(SDL_EVENT_DROP_TEXT),
    };
    for (auto &ev : evs) {
        SDL_PushEvent(&ev);
    }
}

static std::vector<SDL_Event> peep_all() {
    std::vector<SDL_Event> out;
    SDL_Event buf[32];
    int n = 0;
    while ((n = SDL_PeepEvents(buf, 32, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST)) > 0) {
        for (int i = 0; i < n; i++) out.push_back(buf[i]);
    }
    return out;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    assert(SDL_Init(SDL_INIT_EVENTS));
    const std::string mode = argv[1];
    const Uint32 custom_phase_type = SDL_RegisterEvents(1);
    assert(custom_phase_type != 0);

    // Clear any init-time events.
    peep_all();

    if (mode == "negative_watch") {
        // Negative control: SDL_AddEventWatch ignores the false return value,
        // so host input still leaks into SDL's event queue.
        g_lockout.store(true, std::memory_order_release);
        assert(SDL_AddEventWatch(lockout_filter, nullptr));
        push_host_core_events();
        auto got = peep_all();
        assert(got.size() == 6);
        SDL_RemoveEventWatch(lockout_filter, nullptr);
    } else if (mode == "lockout_on_filter") {
        g_lockout.store(true, std::memory_order_release);
        SDL_SetEventFilter(lockout_filter, nullptr);
        push_host_core_events();
        push_host_extra_events();
        auto got = peep_all();
        assert(got.empty());
        SDL_SetEventFilter(nullptr, nullptr);
    } else if (mode == "vnc_and_custom_passthrough") {
        g_lockout.store(true, std::memory_order_release);
        SDL_SetEventFilter(lockout_filter, nullptr);
        SDL_Event vnc_evs[] = {
            make_motion(VNC_SYNTHETIC_INPUT_ID, 320.0f, 240.0f),
            make_button(SDL_EVENT_MOUSE_BUTTON_DOWN, VNC_SYNTHETIC_INPUT_ID, SDL_BUTTON_LEFT),
            make_button(SDL_EVENT_MOUSE_BUTTON_UP, VNC_SYNTHETIC_INPUT_ID, SDL_BUTTON_LEFT),
            make_wheel(VNC_SYNTHETIC_INPUT_ID, 1.0f),
            make_key(SDL_EVENT_KEY_DOWN, (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID, SDLK_B),
            make_key(SDL_EVENT_KEY_UP, (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID, SDLK_B),
            make_simple(custom_phase_type),
            make_simple(SDL_EVENT_WINDOW_EXPOSED),
            make_simple(SDL_EVENT_QUIT),
        };
        for (auto &ev : vnc_evs) {
            assert(SDL_PushEvent(&ev));
        }
        auto got = peep_all();
        assert(got.size() == 9);
        assert(got[0].type == SDL_EVENT_MOUSE_MOTION && got[0].motion.which == VNC_SYNTHETIC_INPUT_ID);
        assert(got[1].type == SDL_EVENT_MOUSE_BUTTON_DOWN && got[1].button.which == VNC_SYNTHETIC_INPUT_ID);
        assert(got[2].type == SDL_EVENT_MOUSE_BUTTON_UP && got[2].button.which == VNC_SYNTHETIC_INPUT_ID);
        assert(got[3].type == SDL_EVENT_MOUSE_WHEEL && got[3].wheel.which == VNC_SYNTHETIC_INPUT_ID);
        assert(got[4].type == SDL_EVENT_KEY_DOWN && got[4].key.which == (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID);
        assert(got[5].type == SDL_EVENT_KEY_UP && got[5].key.which == (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID);
        assert(got[6].type == custom_phase_type);
        assert(got[7].type == SDL_EVENT_WINDOW_EXPOSED);
        assert(got[8].type == SDL_EVENT_QUIT);
        SDL_SetEventFilter(nullptr, nullptr);
    } else if (mode == "dynamic_toggle_drain") {
        // Queue host + VNC + custom events while lockout is OFF, then flip
        // lockout ON before draining (mirroring handle_events() defense-in-depth).
        g_lockout.store(false, std::memory_order_release);
        SDL_SetEventFilter(lockout_filter, nullptr);
        SDL_Event pre_toggle[] = {
            make_motion(1, 10.0f, 20.0f),
            make_key(SDL_EVENT_KEY_DOWN, 1, SDLK_X),
            make_motion(VNC_SYNTHETIC_INPUT_ID, 50.0f, 60.0f),
            make_key(SDL_EVENT_KEY_DOWN, (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID, SDLK_Y),
            make_simple(custom_phase_type),
        };
        for (auto &ev : pre_toggle) {
            assert(SDL_PushEvent(&ev));
        }
        g_lockout.store(true, std::memory_order_release);
        std::vector<SDL_Event> delivered;
        SDL_Event ev{};
        while (SDL_PollEvent(&ev)) {
            if (ns_input_lockout_should_drop_event(&ev, g_lockout.load(std::memory_order_acquire)))
                continue;
            delivered.push_back(ev);
        }
        assert(delivered.size() == 3);
        assert(delivered[0].type == SDL_EVENT_MOUSE_MOTION && delivered[0].motion.which == VNC_SYNTHETIC_INPUT_ID);
        assert(delivered[1].type == SDL_EVENT_KEY_DOWN && delivered[1].key.which == (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID);
        assert(delivered[2].type == custom_phase_type);
        SDL_SetEventFilter(nullptr, nullptr);
    } else if (mode == "lockout_off_passthrough") {
        g_lockout.store(false, std::memory_order_release);
        SDL_SetEventFilter(lockout_filter, nullptr);
        push_host_core_events();
        push_host_extra_events();
        auto got = peep_all();
        assert(got.size() == 10);
        for (const auto &ev : got) {
            assert(!ns_input_lockout_should_drop_event(&ev, false));
        }
        SDL_SetEventFilter(nullptr, nullptr);
    } else if (mode == "release_host_holds") {
        SDLInputLockout lockout;
        SDLInputHolds<128> keys;
        SDLInputHolds<3> buttons;
        assert(keys.update(0x36, false, true)); // host Ctrl
        assert(keys.update(0x38, true, true));  // VNC Shift
        assert(!keys.update(0x38, false, true)); // host also holds Shift
        assert(buttons.update(0, false, true));
        assert(buttons.update(1, true, true));
        assert(!buttons.update(1, false, true));

        // RPC can toggle twice before a redraw poll. The host releases are
        // still owed, and the same guest input held by VNC must stay down.
        assert(lockout.set(true) && lockout.enabled());
        lockout.set(false);
        assert(!lockout.enabled() && lockout.take_release());
        std::vector<unsigned> key_ups, button_ups;
        keys.release_host([&](unsigned code) { key_ups.push_back(code); });
        buttons.release_host([&](unsigned code) { button_ups.push_back(code); });
        assert(key_ups == std::vector<unsigned>{0x36});
        assert(button_ups == std::vector<unsigned>{0});
        assert(!lockout.take_release());
        assert(!keys.update(0x36, false, false));  // late physical key-up
        assert(!keys.update(0x38, false, false));  // cannot release VNC Shift
        assert(!buttons.update(0, false, false));
        assert(!buttons.update(1, false, false));
        assert(keys.held(0x38) && buttons.held(1));
        assert(keys.update(0x38, true, false));
        assert(buttons.update(1, true, false));
        assert(keys.update(0x36, false, true));   // normal input resumes
        assert(keys.update(0x36, false, false));
        assert(buttons.update(0, false, true));
        assert(buttons.update(0, false, false));
    } else if (mode == "filter_chaining_and_restore") {
        g_sentinel_calls = 0;
        SDL_SetEventFilter(sentinel_filter, nullptr);
        assert(SDL_GetEventFilter(&g_prev_filter, &g_prev_userdata));
        assert(g_prev_filter == sentinel_filter);
        g_lockout.store(true, std::memory_order_release);
        SDL_SetEventFilter(lockout_filter, nullptr);

        SDL_Event host_key = make_key(SDL_EVENT_KEY_DOWN, 1, SDLK_Z);
        SDL_PushEvent(&host_key);
        assert(g_sentinel_calls == 0);

        SDL_Event vnc_key = make_key(SDL_EVENT_KEY_DOWN, (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID, SDLK_Z);
        assert(SDL_PushEvent(&vnc_key));
        assert(g_sentinel_calls == 1);
        auto got = peep_all();
        assert(got.size() == 1 && got[0].type == SDL_EVENT_KEY_DOWN);

        // Restore previous filter cleanly and verify host events reach it again.
        SDL_SetEventFilter(g_prev_filter, g_prev_userdata);
        g_prev_filter = nullptr;
        g_prev_userdata = nullptr;
        SDL_EventFilter cur = nullptr;
        void *cur_ud = nullptr;
        assert(SDL_GetEventFilter(&cur, &cur_ud) && cur == sentinel_filter);
        assert(SDL_PushEvent(&host_key));
        assert(g_sentinel_calls == 2);
        got = peep_all();
        assert(got.size() == 1);
        SDL_SetEventFilter(nullptr, nullptr);
    } else {
        fprintf(stderr, "unknown mode: %s\n", mode.c_str());
        return 2;
    }

    SDL_Quit();
    fprintf(stderr, "PASS %s real SDL3\n", argv[1]);
    return 0;
}
'''


class RealSDLInputLockout(unittest.TestCase):
    def test_real_sdl3_lockout_filter_and_controls(self):
        flags = optional_sdl3_flags(self, libs=True)
        with tempfile.TemporaryDirectory(prefix="input-lockout-sdl3-") as directory:
            path = Path(directory)
            cpp = path / "test_input_lockout.cpp"
            cpp.write_text(HARNESS_CPP)
            build = subprocess.run(
                [
                    "c++",
                    "-std=c++17",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-I" + str(ROOT / "SheepShaver/src/SDL"),
                    str(cpp),
                    "-o",
                    str(path / "test_input_lockout"),
                    *flags,
                ],
                capture_output=True,
                text=True, timeout=120,
            )
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            modes = (
                "negative_watch",
                "lockout_on_filter",
                "vnc_and_custom_passthrough",
                "dynamic_toggle_drain",
                "lockout_off_passthrough",
                "release_host_holds",
                "filter_chaining_and_restore",
            )
            for mode in modes:
                with self.subTest(mode=mode):
                    run = subprocess.run(
                        [str(path / "test_input_lockout"), mode],
                        capture_output=True,
                        text=True,
                        timeout=4,
                    )
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                    self.assertIn(f"PASS {mode} real SDL3", run.stderr)


class SourceContracts(unittest.TestCase):
    def setUp(self):
        self.video = (ROOT / "SheepShaver/src/SDL/video_sdl3.cpp").read_text()
        self.header = (ROOT / "SheepShaver/src/SDL/input_lockout.h").read_text()
        self.main_unix = (ROOT / "SheepShaver/src/Unix/main_unix.cpp").read_text()
        self.rpc_server = (ROOT / "SheepShaver/src/Unix/rpc_server.cpp").read_text()

    def test_video_sdl3_uses_event_filter_not_watch(self):
        self.assertNotIn("SDL_AddEventWatch(&on_sdl_event_generated", self.video)
        self.assertNotIn("SDL_AddEventWatch(on_sdl_event_generated", self.video)
        install_fn = extract_function(self.video, "install_sdl_event_filter")
        self.assertIn("SDL_SetEventFilter(&on_sdl_event_generated", install_fn)
        self.assertIn("SDL_GetEventFilter(", install_fn)
        uninstall_fn = extract_function(self.video, "uninstall_sdl_event_filter")
        self.assertIn("SDL_SetEventFilter(prev, prev_userdata)", uninstall_fn)
        self.assertLess(
            uninstall_fn.index("current == &on_sdl_event_generated"),
            uninstall_fn.index("prev_event_filter = NULL;"),
        )
        video_exit = extract_function(self.video, "VideoExit")
        self.assertIn("uninstall_sdl_event_filter()", video_exit)

    def test_video_init_arms_lockout_before_vnc_and_window_open(self):
        start = self.video.index("bool VideoInit(void)")
        end = self.video.index("void SDL_monitor_desc::video_close(void)", start)
        video_init = self.video[start:end]
        pos_env = video_init.index('getenv("NS_INPUT_LOCKOUT")')
        pos_filter = video_init.index("install_sdl_event_filter()")
        pos_vnc = video_init.index("VNCServerInitFromPrefs()")
        pos_open = video_init.index("monitor->video_open()")
        self.assertLess(pos_env, pos_filter)
        self.assertLess(pos_filter, pos_vnc)
        self.assertLess(pos_vnc, pos_open)

    def test_shared_predicate_used_in_filter_and_handle_events(self):
        on_gen = extract_function(self.video, "on_sdl_event_generated")
        pos_lockout = on_gen.index("if (ns_input_lockout_should_drop_event(event, ns_input_lockout_enabled()))")
        pos_phase = on_gen.index("if (NSInputPhaseEnabled())")
        self.assertLess(pos_lockout, pos_phase)

        handle = extract_function(self.video, "handle_events")
        self.assertIn("ns_input_lockout_should_drop_event(&event, ns_input_lockout_enabled())", handle)

    def test_atomic_state_and_grab_release(self):
        self.assertIn("static SDLInputLockout s_input_lockout", self.video)
        self.assertNotRegex(self.video, r"\bbool\s+input_lockout\s*=")
        setter = extract_function(self.video, "ns_input_lockout_set")
        self.assertIn('request_mouse_grab_on_main_thread(false, "input-lockout")', setter)

    def test_consumer_releases_held_input_before_processing_the_queue(self):
        handle = extract_function(self.video, "handle_events")
        self.assertLess(handle.index("release_locked_out_input()"), handle.index("SDL_PeepEvents("))
        self.assertLess(handle.rindex("release_locked_out_input()"), handle.index("VNCInputPhaseMarker("))
        release = extract_function(self.video, "release_locked_out_input")
        self.assertIn("guest_keys.release_host", release)
        self.assertIn("ADBKeyUp(code)", release)
        self.assertIn("guest_buttons.release_host", release)
        self.assertIn("HostMouseUp(button)", release)

    def test_rpc_server_uses_thread_safe_api(self):
        self.assertNotIn("extern bool input_lockout", self.main_unix)
        self.assertNotIn("extern bool input_lockout", self.rpc_server)
        self.assertIn('#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)', self.rpc_server)
        self.assertIn('#include "../SDL/input_lockout.h"', self.rpc_server)
        rpc_fn = extract_function(self.rpc_server, "ns_rpc_handle_input_lockout")
        self.assertIn("ns_input_lockout_set(", rpc_fn)
        self.assertIn("ns_input_lockout_enabled()", rpc_fn)

    def test_ctrl_f5_hotkey_is_symmetric_main_thread_and_ignores_vnc(self):
        self.assertIn("std::atomic<bool> suppress_hotkey_f5_release", self.video)
        on_gen = extract_function(self.video, "on_sdl_event_generated")
        self.assertNotIn("drv->toggle_mouse_grab()", on_gen)
        self.assertIn("case SDL_EVENT_KEY_DOWN:", on_gen)
        self.assertIn("case SDL_EVENT_KEY_UP:", on_gen)
        # Slice inside the main switch (after WINDOW_FOCUS_LOST, skipping the NSInputPhaseEnabled switch).
        focus_pos = on_gen.index("case SDL_EVENT_WINDOW_FOCUS_LOST:")
        down_pos = on_gen.index("case SDL_EVENT_KEY_DOWN:", focus_pos)
        up_pos = on_gen.index("case SDL_EVENT_KEY_UP:", down_pos)
        drop_pos = on_gen.index("case SDL_EVENT_DROP_FILE:", up_pos)
        down_block = on_gen[down_pos:up_pos]
        up_block = on_gen[up_pos:drop_pos]
        self.assertIn("key.key == SDLK_F5", down_block)
        self.assertIn("key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID", down_block)
        self.assertIn("suppress_hotkey_f5_release.store(true", down_block)
        self.assertIn("return EVENT_DROP_FROM_QUEUE;", down_block)
        self.assertIn("key.key == SDLK_F5", up_block)
        self.assertIn("key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID", up_block)
        self.assertIn("suppress_hotkey_f5_release.exchange(false", up_block)
        self.assertIn("drv && sdl_window", up_block)
        self.assertIn('request_mouse_grab_on_main_thread(!mouse_grabbed, "hotkey")', up_block)
        self.assertIn("return EVENT_DROP_FROM_QUEUE;", up_block)
        # Focus loss and lockout engagement clear any armed suppression.
        focus_block = on_gen[focus_pos:down_pos]
        self.assertIn("suppress_hotkey_f5_release.store(false", focus_block)
        setter = extract_function(self.video, "ns_input_lockout_set")
        self.assertIn("suppress_hotkey_f5_release.store(false", setter)

    def test_header_blocks_expected_host_events(self):
        for ev in (
            "SDL_EVENT_MOUSE_MOTION",
            "SDL_EVENT_MOUSE_BUTTON_DOWN",
            "SDL_EVENT_MOUSE_BUTTON_UP",
            "SDL_EVENT_MOUSE_WHEEL",
            "SDL_EVENT_KEY_DOWN",
            "SDL_EVENT_KEY_UP",
            "SDL_EVENT_TEXT_INPUT",
            "SDL_EVENT_TEXT_EDITING",
            "SDL_EVENT_DROP_FILE",
            "SDL_EVENT_DROP_TEXT",
        ):
            self.assertIn(ev, self.header)

    def test_runtime_control_keeps_edge_release_only(self):
        refresh = extract_function(self.video, "do_video_refresh")
        rc_pos = refresh.index('fopen("runtime_control", "r")')
        rc_block = refresh[rc_pos:]
        self.assertIn('!strcmp(key, "edge_release")', rc_block)
        for retired in ('"input_lockout"', '"frameskip"', '"mouse_grab"', '"runtime-control"'):
            self.assertNotIn(retired, rc_block)
        for rpc_method in (
            "RPC_METHOD_INPUT_LOCKOUT",
            "RPC_METHOD_FRAMESKIP",
            "RPC_METHOD_MOUSE_GRAB",
        ):
            self.assertIn(rpc_method, self.rpc_server)


class OptionalDependencies(unittest.TestCase):
    def test_missing_pkg_config_is_unmeasured(self):
        with mock.patch("test_input_lockout_sdl.shutil.which", return_value=None), \
                mock.patch("subprocess.run") as run:
            with self.assertRaisesRegex(unittest.SkipTest, "UNMEASURED: pkg-config not available"):
                RealSDLInputLockout("test_real_sdl3_lockout_filter_and_controls").test_real_sdl3_lockout_filter_and_controls()
            run.assert_not_called()

    def test_missing_sdl3_metadata_is_unmeasured(self):
        with mock.patch("test_input_lockout_sdl.shutil.which", return_value="/fixture/pkg-config"), \
                mock.patch(
                    "subprocess.run",
                    return_value=subprocess.CompletedProcess([], 1, "", "Package 'sdl3' not found"),
                ) as run:
            with self.assertRaisesRegex(unittest.SkipTest, "UNMEASURED:.*sdl3"):
                RealSDLInputLockout("test_real_sdl3_lockout_filter_and_controls").test_real_sdl3_lockout_filter_and_controls()
            run.assert_called_once_with(
                ["/fixture/pkg-config", "--cflags", "--libs", "sdl3"],
                capture_output=True,
                text=True, timeout=120,
            )

    def test_compile_failure_remains_failure(self):
        with mock.patch("test_input_lockout_sdl.shutil.which", return_value="/fixture/pkg-config"), \
                mock.patch(
                    "subprocess.run",
                    side_effect=[
                        subprocess.CompletedProcess([], 0, "-I/fixture/include -lSDL3", ""),
                        subprocess.CompletedProcess([], 1, "", "fixture compile failure"),
                    ],
                ) as run:
            with self.assertRaisesRegex(AssertionError, "fixture compile failure"):
                RealSDLInputLockout("test_real_sdl3_lockout_filter_and_controls").test_real_sdl3_lockout_filter_and_controls()
            self.assertEqual(run.call_count, 2)
            self.assertEqual(run.call_args.args[0][0], "c++")


if __name__ == "__main__":
    unittest.main()
