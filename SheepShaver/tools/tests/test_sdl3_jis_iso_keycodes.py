#!/usr/bin/env python3
"""Offline C++ unit test for JIS and ISO physical scancode mapping in video_sdl3.cpp."""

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


HARNESS_PRE = r'''#include <SDL3/SDL.h>
#include "adb_keycodes.h"
#include "sdl3_keymap.h"

#include <cassert>
#include <cstdio>

#define CODE_INVALID -1
#define CODE_HOTKEY  -2
#define D(x)
#define bug(...) do {} while (0)

struct StubDriver { void suspend() {} };
static StubDriver g_stub_drv;
static StubDriver *drv = &g_stub_drv;
static bool toggle_fullscreen = false;
static bool quit_full_screen = false;
static bool emerg_quit = false;
static inline bool console_managed(void) { return false; }
static inline bool ns_should_trigger_emerg_quit(bool) { return true; }
static inline void SysMountFirstFloppy(void) {}
static inline bool is_hotkey_down(SDL_KeyboardEvent const &) { return false; }
'''

HARNESS_MAIN = r'''
static int translate(SDL_Scancode scancode, SDL_Keycode keycode, bool key_down) {
    SDL_KeyboardEvent ev{};
    ev.scancode = scancode;
    ev.key = keycode;
    return event2keycode(ev, key_down);
}

static void expect_code(const char *label, SDL_Scancode scancode, SDL_Keycode keycode, int expected) {
    const bool downs[2] = {true, false};
    for (int i = 0; i < 2; ++i) {
        const bool down = downs[i];
        int got = translate(scancode, keycode, down);
        if (got != expected) {
            std::fprintf(stderr, "FAIL %s (down=%d scancode=%d key=0x%x): got 0x%x expected 0x%x\n",
                         label, down ? 1 : 0, (int)scancode, (unsigned)keycode, got, expected);
            std::fflush(stderr);
            assert(got == expected);
        }
    }
}

int main() {
    // SDL3 headers sanity: exact HID scancode values from SDL_scancode.h.
    assert(SDL_SCANCODE_NONUSBACKSLASH == 100);
    assert(SDL_SCANCODE_KP_COMMA == 133);
    assert(SDL_SCANCODE_INTERNATIONAL1 == 135);
    assert(SDL_SCANCODE_INTERNATIONAL3 == 137);
    assert(SDL_SCANCODE_LANG1 == 144);
    assert(SDL_SCANCODE_LANG2 == 145);

    // 1. JIS & ISO physical keys when SDL3 reports SDLK_UNKNOWN (e.g. Cocoa Eisu/Kana).
    expect_code("LANG1 (Kana) + UNKNOWN",           SDL_SCANCODE_LANG1,          SDLK_UNKNOWN, 0x68);
    expect_code("LANG2 (Eisu) + UNKNOWN",           SDL_SCANCODE_LANG2,          SDLK_UNKNOWN, 0x66);
    expect_code("INTERNATIONAL1 (Ro) + UNKNOWN",    SDL_SCANCODE_INTERNATIONAL1, SDLK_UNKNOWN, 0x5e);
    expect_code("INTERNATIONAL3 (Yen) + UNKNOWN",   SDL_SCANCODE_INTERNATIONAL3, SDLK_UNKNOWN, 0x5d);
    expect_code("KP_COMMA + UNKNOWN",               SDL_SCANCODE_KP_COMMA,       SDLK_UNKNOWN, 0x5f);
    expect_code("NONUSBACKSLASH (ISO) + UNKNOWN",   SDL_SCANCODE_NONUSBACKSLASH, SDLK_UNKNOWN, 0x0a);

    // 2. JIS & ISO physical keys when host keymap also supplies a layout-dependent SDLK_*.
    expect_code("NONUSBACKSLASH + SDLK_GRAVE",      SDL_SCANCODE_NONUSBACKSLASH, SDLK_GRAVE,      0x0a);
    expect_code("NONUSBACKSLASH + SDLK_BACKSLASH",  SDL_SCANCODE_NONUSBACKSLASH, SDLK_BACKSLASH,  0x0a);
    expect_code("NONUSBACKSLASH + SDLK_LESS",       SDL_SCANCODE_NONUSBACKSLASH, SDLK_LESS,       0x0a);
    expect_code("NONUSBACKSLASH + section (0xa7)",  SDL_SCANCODE_NONUSBACKSLASH, 167u,            0x0a);
    expect_code("INTERNATIONAL1 + SDLK_UNDERSCORE", SDL_SCANCODE_INTERNATIONAL1, SDLK_UNDERSCORE, 0x5e);
    expect_code("INTERNATIONAL1 + SDLK_BACKSLASH",  SDL_SCANCODE_INTERNATIONAL1, SDLK_BACKSLASH,  0x5e);
    expect_code("INTERNATIONAL3 + SDLK_BACKSLASH",  SDL_SCANCODE_INTERNATIONAL3, SDLK_BACKSLASH,  0x5d);
    expect_code("INTERNATIONAL3 + yen (0xa5)",      SDL_SCANCODE_INTERNATIONAL3, 0x00a5u,         0x5d);
    expect_code("KP_COMMA + SDLK_KP_COMMA",         SDL_SCANCODE_KP_COMMA,       SDLK_KP_COMMA,   0x5f);
    expect_code("KP_COMMA + SDLK_COMMA",            SDL_SCANCODE_KP_COMMA,       SDLK_COMMA,      0x5f);

    // 3. ANSI and ISO top-left grave/section keys stay on their existing ADB keycodes.
    expect_code("ANSI GRAVE + SDLK_GRAVE",          SDL_SCANCODE_GRAVE,          SDLK_GRAVE,     0x32);
    expect_code("ISO top-left GRAVE + section",     SDL_SCANCODE_GRAVE,          167u,           0x32);
    expect_code("ANSI BACKSLASH + SDLK_BACKSLASH",  SDL_SCANCODE_BACKSLASH,      SDLK_BACKSLASH, 0x2a);
    expect_code("ANSI MINUS + SDLK_MINUS",          SDL_SCANCODE_MINUS,          SDLK_MINUS,     0x1b);
    expect_code("ANSI COMMA + SDLK_COMMA",          SDL_SCANCODE_COMMA,          SDLK_COMMA,     0x2b);
    expect_code("ANSI A + SDLK_A",                  SDL_SCANCODE_A,              SDLK_A,         0x00);
    expect_code("UNKNOWN + UNKNOWN",                SDL_SCANCODE_UNKNOWN,        SDLK_UNKNOWN,   CODE_INVALID);

    std::printf("test_sdl3_jis_iso_keycodes: all checks passed\n");
    return 0;
}
'''


class SDL3JisIsoKeycodesTests(unittest.TestCase):
    def test_event2keycode_maps_jis_and_iso_physical_scancodes(self):
        sdl3_cflags = _sdl3_cflags(self)
        source = VIDEO_SDL3_CPP.read_text(encoding="utf-8")
        fn_src = extract_function(source, "event2keycode")

        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            cpp = tmpdir / "test_sdl3_jis_iso_keycodes.cpp"
            exe = tmpdir / "test_sdl3_jis_iso_keycodes"
            cpp.write_text(HARNESS_PRE + "\n" + fn_src + "\n" + HARNESS_MAIN, encoding="utf-8")

            cmd = [
                *_cxx(),
                "-std=c++11",
                "-O1",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=address,undefined",
                *sdl3_cflags,
                "-I",
                str(SDL_DIR),
                "-I",
                str(SHARED_INCLUDE),
                "-o",
                str(exe),
                str(cpp),
            ]
            cc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(cc.returncode, 0, f"compile failed:\n{cc.stdout}\n{cc.stderr}")

            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, f"binary failed:\n{run.stdout}\n{run.stderr}")
            self.assertIn("all checks passed", run.stdout)


if __name__ == "__main__":
    unittest.main()
