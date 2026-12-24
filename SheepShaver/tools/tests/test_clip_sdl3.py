#!/usr/bin/env python3
"""Offline unit & source-contract tests for the SDL3 clipboard backend (#3813).

Compiles shared/SDL/clip_sdl3_codec.h directly with the system C++ compiler
(-std=c++11 -Wall -Wextra -Werror) so MacRoman <-> UTF-8, CR/LF normalization,
utxt UTF-16BE helpers, and the staged import/export state machine + echo guard
are tested identically on macOS and Linux CI without requiring an X11/Wayland
display. When SDL3 headers are present, also syntax-checks clip_sdl3.cpp.
"""
from __future__ import annotations

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
SHEEPSHAVER_DIR = TOOLS_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent
SDL_DIR = REPO_ROOT / "SheepShaver" / "src" / "SDL"
MACOSX_DIR = REPO_ROOT / "SheepShaver" / "src" / "MacOSX"
CODEC_HEADER = SDL_DIR / "clip_sdl3_codec.h"
CLIP_SDL3_CPP = SDL_DIR / "clip_sdl3.cpp"
UNIX_DIR = SHEEPSHAVER_DIR / "src" / "Unix"

CPP_HARNESS = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "clip_sdl3_codec.h"

using clip_sdl3::ClipboardState;
using clip_sdl3::kTypeText;
using clip_sdl3::kTypeUt16;
using clip_sdl3::kTypeUtxt;
using clip_sdl3::macroman_high_table;
using clip_sdl3::macroman_to_utf8;
using clip_sdl3::normalize_host_newlines;
using clip_sdl3::unicode_to_macroman_byte;
using clip_sdl3::utf8_to_macroman;
using clip_sdl3::utf8_to_utxt_be_normalized;
using clip_sdl3::utxt_be_to_utf8_normalized;

int main() {
    // 1. Full 0x00..0xFF MacRoman round-trip (ASCII + all 128 high bytes)
    {
        std::vector<uint8_t> all_bytes;
        for (int b = 0x20; b <= 0xff; ++b) {
            if (b == 0x7f)
                continue;
            all_bytes.push_back(static_cast<uint8_t>(b));
        }
        const std::string utf8 = macroman_to_utf8(all_bytes.data(), all_bytes.size());
        const std::vector<uint8_t> back = utf8_to_macroman(utf8);
        assert(back == all_bytes);

        // Specific Apple MacRoman characters: smart quotes, em-dash, bullet, Euro, Apple logo.
        // 0xD2 U+201C, 0xD3 U+201D, 0xD1 U+2014, 0xA5 U+2022, 0xDB U+20AC, 0xF0 U+F8FF
        const std::string mac_special = "\xd2Hi\xd3\xd1\xa5\xdb\xf0";
        const std::string expected_utf8 =
            "\xe2\x80\x9cHi\xe2\x80\x9d" "\xe2\x80\x94" "\xe2\x80\xa2"
            "\xe2\x82\xac" "\xef\xa3\xbf";
        assert(macroman_to_utf8(mac_special) == expected_utf8);
        const std::vector<uint8_t> encoded_special = utf8_to_macroman(expected_utf8);
        assert(std::string(encoded_special.begin(), encoded_special.end()) == mac_special);
        assert(macroman_high_table()[0x5b] == 0x20ac); // 0xDB - 0x80
        assert(macroman_high_table()[0x70] == 0xf8ff); // 0xF0 - 0x80
        assert(unicode_to_macroman_byte(0xf8ff) == 0xf0);
    }

    // 2. CR / LF / CRLF line-ending normalization
    {
        const std::vector<uint8_t> mac_crlf = utf8_to_macroman("a\r\nb\nc\rd");
        assert(std::string(mac_crlf.begin(), mac_crlf.end()) == "a\rb\rc\rd");
        assert(macroman_to_utf8("a\r\nb\rc\nd") == "a\nb\nc\nd");

        assert(normalize_host_newlines("x\r\ny\rz\n") == "x\ny\nz\n");
        const std::vector<uint8_t> utxt = utf8_to_utxt_be_normalized("a\r\nb\nc");
        const std::vector<uint8_t> expected_utxt = {
            0x00, 'a', 0x00, '\r', 0x00, 'b', 0x00, '\r', 0x00, 'c'
        };
        assert(utxt == expected_utxt);
        assert(utxt_be_to_utf8_normalized(utxt.data(), utxt.size()) == "a\nb\nc");
    }

    // 3. Unrepresentable characters fall back to '?' in MacRoman while utxt stays lossless
    {
        // U+3042 ('あ') + U+1F600 ('😀') + ASCII '!'
        const std::string mixed = "\xe3\x81\x82\xf0\x9f\x98\x80!";
        const std::vector<uint8_t> mac = utf8_to_macroman(mixed);
        assert(std::string(mac.begin(), mac.end()) == "?\x3f!");

        const std::vector<uint8_t> utxt = utf8_to_utxt_be_normalized(mixed);
        const std::vector<uint8_t> expected_utxt = {
            0x30, 0x42, 0xd8, 0x3d, 0xde, 0x00, 0x00, '!'
        };
        assert(utxt == expected_utxt);
        assert(utxt_be_to_utf8_normalized(utxt.data(), utxt.size()) == mixed);

        // Invalid UTF-8 sequences must produce '?' rather than looping or mis-decoding.
        const std::vector<uint8_t> invalid = utf8_to_macroman("\xc3\xc0\xaf\xed\xa0\x80");
        assert(std::string(invalid.begin(), invalid.end()) == "??????");
    }

    // 4. noclipboard disables both stage and put_scrap
    {
        ClipboardState st;
        st.init(false);
        std::string host_clip = "hello";
        auto reader = [&](std::string &out) { out = host_clip; return true; };
        assert(!st.stage(0x1000, 0x8000, 10, reader));
        std::string exported;
        st.zero_scrap();
        assert(!st.put_scrap(kTypeText, "abc", 3, exported));
    }

    // 5. Staged import + echo guard + guest->host export + unchanged suppression
    {
        ClipboardState st;
        st.init(true);
        std::string host_clip;
        auto reader = [&](std::string &out) { out = host_clip; return true; };

        // Initially empty host clipboard does not trigger a guest ZeroScrap import.
        assert(!st.stage(0x1000, 0x8000, 10, reader));
        assert(!st.stage(0x1000, 0x8000, 20, reader));

        // Host copies UTF-8 text with non-MacRoman emoji + MacRoman é + newline.
        host_clip = "caf\xc3\xa9\n\xf0\x9f\x98\x80";
        assert(st.stage(0x1000, 0x8000, 30, reader));
        assert(st.convert() == 2); // 'TEXT' and 'utxt'

        // First item: 'TEXT' (MacRoman with '\r' and '?' fallback)
        uint32_t item_type = 0, item_len = 0;
        const uint8_t *item_ptr = st.current(&item_type, &item_len);
        assert(item_type == kTypeText && item_len == 6);
        assert(std::string(reinterpret_cast<const char *>(item_ptr), item_len) == "caf\x8e\r?");
        assert(st.next_length() == 6);
        st.filled(true, true);
        std::string exported;
        // Replay's own PutScrap must be swallowed by the echo guard.
        assert(!st.put_scrap(kTypeText, item_ptr, static_cast<int32_t>(item_len), exported));
        st.put_result(0);

        // Second item: 'utxt' (lossless UTF-16BE)
        item_ptr = st.current(&item_type, &item_len);
        assert(item_type == kTypeUtxt && item_len == 14);
        st.filled(true, true);
        assert(!st.put_scrap(kTypeUtxt, item_ptr, static_cast<int32_t>(item_len), exported));
        st.put_result(0);
        assert(st.next_length() == 0);

        clip_import::Stats stats;
        size_t staged_count = 0;
        unsigned long text_bytes = 0, utxt_bytes = 0;
        assert(st.finish(stats, staged_count, text_bytes, utxt_bytes));
        assert(staged_count == 2 && stats.put_ok == 2 && stats.swallowed == 2);
        assert(text_bytes == 6 && utxt_bytes == 14);

        // Unchanged host clipboard is not re-imported.
        assert(!st.stage(0x1000, 0x8000, 40, reader));

        // Guest copies 'TEXT' ("?") then 'utxt' ("あ") in one ZeroScrap cycle.
        st.zero_scrap();
        assert(st.put_scrap(kTypeText, "?", 1, exported));
        assert(exported == "?");
        host_clip = exported;
        const uint8_t utxt_a[] = {0x30, 0x42};
        assert(st.put_scrap(kTypeUtxt, utxt_a, sizeof(utxt_a), exported));
        assert(exported == "\xe3\x81\x82");
        host_clip = exported;

        // Writing identical 'TEXT' after 'utxt' in the same cycle does not clobber 'utxt'
        // and deduplicates the host write.
        st.zero_scrap();
        assert(st.put_scrap(kTypeUtxt, utxt_a, sizeof(utxt_a), exported));
        assert(exported == "\xe3\x81\x82");
        assert(!st.put_scrap(kTypeText, "?", 1, exported));

        // Guest's own export must NOT bounce back as a host import.
        host_clip = "\xe3\x81\x82";
        assert(!st.stage(0x1000, 0x8000, 50, reader));

        // A genuinely new host copy IS imported.
        host_clip = "next";
        assert(st.stage(0x1000, 0x8000, 60, reader));
        assert(st.convert() == 2);
        // Nested GetScrap from inside the replay must be refused.
        ClipboardState::StageInfo nested_info;
        assert(!st.stage(0x1000, 0x7f00, 61, reader, &nested_info));
        assert(nested_info.nested_refused);
        // Stale replay from a different process resets cleanly.
        ClipboardState::StageInfo stale_info;
        host_clip = "fresh";
        assert(st.stage(0x2000, 0x8000, 62, reader, &stale_info));
        assert(stale_info.stale_reset);
    }

    std::printf("clip_sdl3 checks passed\n");
    return 0;
}
'''


def _cxx():
    env = os.environ.get("CXX")
    if env:
        return shlex.split(env)
    for name in ("c++", "clang++", "g++"):
        if shutil.which(name):
            return [name]
    raise AssertionError("No C++ compiler found")


def compile_and_run(header_text: str, workdir: Path) -> tuple[int | str, str]:
    (workdir / "clip_sdl3_codec.h").write_text(header_text, encoding="utf-8")
    shutil.copy2(MACOSX_DIR / "clip_utxt_conv.h", workdir / "clip_utxt_conv.h")
    shutil.copy2(MACOSX_DIR / "clip_import_queue.h", workdir / "clip_import_queue.h")
    cpp = workdir / "test_clip_sdl3.cpp"
    exe = workdir / "test_clip_sdl3"
    cpp.write_text(CPP_HARNESS, encoding="utf-8")
    cc = subprocess.run(
        [*_cxx(), "-std=c++11", "-O1", "-Wall", "-Wextra", "-Werror",
         "-I", str(workdir), "-o", str(exe), str(cpp)],
        capture_output=True, text=True, timeout=120,
    )
    if cc.returncode != 0:
        return "compile", cc.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    return run.returncode, run.stdout + run.stderr


MUTATIONS = {
    "euro-mapping-dropped": (
        "0x00FF, 0x0178, 0x2044, 0x20AC,",
        "0x00FF, 0x0178, 0x2044, 0x00A4,",
    ),
    "echo-guard-removed": (
        "if (import_queue.consume_put(type, length))\n\t\t\treturn false;",
        "if (false && import_queue.consume_put(type, length))\n\t\t\treturn false;",
    ),
    "utxt-preference-dropped": (
        "if (choice == clip_utxt::ClipTextSource::Utxt)\n\t\t\tresolved = utxt_utf8;",
        "if (false && choice == clip_utxt::ClipTextSource::Utxt)\n\t\t\tresolved = utxt_utf8;",
    ),
    "lf-to-cr-dropped": (
        "else if (b0 == '\\n') {\n\t\t\t\tout.push_back('\\r');",
        "else if (b0 == '\\n') {\n\t\t\t\tout.push_back('\\n');",
    ),
}


class ClipSDL3Tests(unittest.TestCase):
    def test_codec_and_state_machine_pass(self):
        header_text = CODEC_HEADER.read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory() as tmp:
            rc, out = compile_and_run(header_text, Path(tmp))
        self.assertEqual(rc, 0, out)
        self.assertIn("clip_sdl3 checks passed", out)

    def test_mutations_fail(self):
        orig = CODEC_HEADER.read_text(encoding="utf-8")
        for name, (old, new) in MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertIn(old, orig, f"mutation anchor missing for {name}")
                mutated = orig.replace(old, new, 1)
                with tempfile.TemporaryDirectory() as tmp:
                    rc, out = compile_and_run(mutated, Path(tmp))
                self.assertNotEqual(rc, 0, f"mutation {name} unexpectedly passed: {out}")

    def test_clip_sdl3_cpp_syntax_with_sdl3_headers(self):
        pkg_cfg = shutil.which("pkg-config")
        if not pkg_cfg:
            self.skipTest("pkg-config not installed")
        has_sdl3 = subprocess.run([pkg_cfg, "--exists", "sdl3"], capture_output=True, timeout=30)
        if has_sdl3.returncode != 0:
            self.skipTest("sdl3 pkg-config package not installed")
        sdl3_cflags = shlex.split(subprocess.check_output(
            [pkg_cfg, "--cflags", "sdl3"], text=True, timeout=30
        ))
        with tempfile.TemporaryDirectory() as tmp:
            inc_dir = Path(tmp) / "inc"
            inc_dir.mkdir()
            (inc_dir / "config.h").write_text(
                "#ifndef CONFIG_H\n#define CONFIG_H\n"
                "#define USE_SDL3 1\n"
                "#define HAVE_UNISTD_H 1\n"
                "#include <stdint.h>\n"
                "typedef uint8_t uint8;\n"
                "typedef int32_t int32;\n"
                "typedef uint32_t uint32;\n"
                "#endif\n",
                encoding="utf-8",
            )
            cmd = [
                *_cxx(), "-fsyntax-only", "-std=c++11", "-Wall", "-Werror",
                *sdl3_cflags,
                "-I", str(inc_dir),
                "-I", str(SHEEPSHAVER_DIR / "src" / "include"),
                "-I", str(UNIX_DIR),
                "-I", str(MACOSX_DIR),
                str(CLIP_SDL3_CPP),
            ]
            cc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(cc.returncode, 0, cc.stdout + cc.stderr)


if __name__ == "__main__":
    unittest.main()
