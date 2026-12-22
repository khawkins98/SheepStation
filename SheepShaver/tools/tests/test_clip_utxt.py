#!/usr/bin/env python3
"""Offline unit & source-contract tests for Unicode ('utxt') clipboard conversion (#3733).

Compiles the production header shared/MacOSX/clip_utxt_conv.h directly with the
system C++ compiler (-std=c++11 -Wall -Wextra -Werror) so it runs identically on
macOS and Linux CI without AppKit/Cocoa dependencies.
"""
from pathlib import Path
import os
import re
import shlex
import shutil
import subprocess
import tempfile
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
SHEEPSHAVER_DIR = TOOLS_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent
MACOSX_DIR = REPO_ROOT / "SheepShaver" / "src" / "MacOSX"
CLIP_HEADER = MACOSX_DIR / "clip_utxt_conv.h"
CLIP_MM = MACOSX_DIR / "clip_macosx64.mm"
EMUL_OP = SHEEPSHAVER_DIR / "src" / "emul_op.cpp"

CPP_HARNESS = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "clip_utxt_conv.h"

using clip_utxt::ClipTextSource;
using clip_utxt::choose_clip_text_source;
using clip_utxt::utf8_to_utxt_be;
using clip_utxt::utxt_be_to_utf8;

static void check_roundtrip(const std::string &utf8_in,
                            const std::vector<uint8_t> &expected_be,
                            const std::string &expected_utf8_back) {
    const std::vector<uint8_t> encoded = utf8_to_utxt_be(utf8_in);
    assert(encoded == expected_be);
    const std::string decoded = utxt_be_to_utf8(encoded.data(), encoded.size());
    assert(decoded == expected_utf8_back);
}

int main() {
    // 1. Empty input
    {
        const std::vector<uint8_t> empty_enc = utf8_to_utxt_be("");
        assert(empty_enc.empty());
        assert(utxt_be_to_utf8(nullptr, 0).empty());
        assert(utxt_be_to_utf8(nullptr, 4).empty());
        const uint8_t dummy[2] = {0x00, 0x41};
        assert(utxt_be_to_utf8(dummy, 0).empty());
    }

    // 2. ASCII
    {
        const std::vector<uint8_t> expected = {0x00, 'H', 0x00, 'i', 0x00, '!'};
        check_roundtrip("Hi!", expected, "Hi!");
    }

    // 3. Latin / MacRoman-representable BMP (e.g. 'café' = U+00E9)
    {
        // "caf\xc3\xa9" -> 0063 0061 0066 00E9
        const std::vector<uint8_t> expected = {
            0x00, 'c', 0x00, 'a', 0x00, 'f', 0x00, 0xe9
        };
        check_roundtrip("caf\xc3\xa9", expected, "caf\xc3\xa9");
    }

    // 4. BMP non-MacRoman: U+3042 ('あ') and U+20AC ('€')
    {
        // "\xe3\x81\x82\xe2\x82\xac" -> 3042 20AC
        const std::vector<uint8_t> expected = {0x30, 0x42, 0x20, 0xac};
        check_roundtrip("\xe3\x81\x82\xe2\x82\xac", expected, "\xe3\x81\x82\xe2\x82\xac");
    }

    // 5. Astral surrogate pairs: U+1F600 ('😀')
    {
        // "\xf0\x9f\x98\x80" -> D83D DE00
        const std::vector<uint8_t> expected = {0xd8, 0x3d, 0xde, 0x00};
        check_roundtrip("\xf0\x9f\x98\x80", expected, "\xf0\x9f\x98\x80");
    }

    // 6. Line endings: host '\n' -> Mac '\r' -> host '\n'
    {
        const std::vector<uint8_t> expected = {
            0x00, 'a', 0x00, '\r', 0x00, 'b', 0x00, '\r'
        };
        check_roundtrip("a\nb\n", expected, "a\nb\n");
    }

    // 7. No BOM emitted by utf8_to_utxt_be; optional leading BE BOM stripped on decode
    {
        const std::vector<uint8_t> enc = utf8_to_utxt_be("A");
        assert(enc.size() == 2 && enc[0] == 0x00 && enc[1] == 'A');

        const uint8_t with_bom[] = {0xfe, 0xff, 0x00, 'A', 0x00, 'B'};
        assert(utxt_be_to_utf8(with_bom, sizeof(with_bom)) == "AB");

        const uint8_t bom_only[] = {0xfe, 0xff};
        assert(utxt_be_to_utf8(bom_only, sizeof(bom_only)).empty());

        // Mid-string U+FEFF must be preserved (only leading BOM stripped)
        const uint8_t mid_bom[] = {0x00, 'A', 0xfe, 0xff, 0x00, 'B'};
        assert(utxt_be_to_utf8(mid_bom, sizeof(mid_bom)) == "A\xef\xbb\xbf" "B");
    }

    // 8. Odd-length guard (drop trailing odd byte without reading past usable_len)
    {
        const uint8_t one_byte[] = {0x41};
        assert(utxt_be_to_utf8(one_byte, sizeof(one_byte)).empty());

        const uint8_t odd_bytes[] = {0x00, 'A', 0x00, 'B', 0xff};
        assert(utxt_be_to_utf8(odd_bytes, sizeof(odd_bytes)) == "AB");
    }

    // 9. Unpaired surrogates handled safely -> U+FFFD
    {
        const std::string fffd = "\xef\xbf\xbd";

        // Lone high surrogate
        const uint8_t lone_hi[] = {0xd8, 0x00};
        assert(utxt_be_to_utf8(lone_hi, sizeof(lone_hi)) == fffd);

        // High surrogate followed by ASCII
        const uint8_t hi_ascii[] = {0xd8, 0x00, 0x00, 'X'};
        assert(utxt_be_to_utf8(hi_ascii, sizeof(hi_ascii)) == fffd + "X");

        // Lone low surrogate
        const uint8_t lone_lo[] = {0xdc, 0x00};
        assert(utxt_be_to_utf8(lone_lo, sizeof(lone_lo)) == fffd);

        // Reversed surrogate pair (low then high)
        const uint8_t reversed[] = {0xdc, 0x00, 0xd8, 0x00};
        assert(utxt_be_to_utf8(reversed, sizeof(reversed)) == fffd + fffd);
    }

    // 10. Invalid UTF-8 sequences -> U+FFFD
    {
        const std::vector<uint8_t> fffd_be = {0xff, 0xfd};
        // UTF-8 encoding of surrogate U+D800 (ED A0 80)
        assert(utf8_to_utxt_be("\xed\xa0\x80") == std::vector<uint8_t>({0xff, 0xfd, 0xff, 0xfd, 0xff, 0xfd}));
        // Truncated 2-byte sequence
        assert(utf8_to_utxt_be("\xc3") == fffd_be);
        // Overlong 2-byte sequence
        assert(utf8_to_utxt_be("\xc0\xaf") == std::vector<uint8_t>({0xff, 0xfd, 0xff, 0xfd}));
    }

    // 11. 'utxt' vs 'TEXT' + 'styl' precedence
    {
        // Pure MacRoman with 'styl': preserve RTF via TEXT+styl
        assert(choose_clip_text_source(true, "Hello", true, "Hello", true) == ClipTextSource::TextAndStyl);
        // Non-MacRoman in 'utxt' while 'TEXT' has lossy '?' fallback + 'styl': prefer 'utxt'
        assert(choose_clip_text_source(true, "\xe3\x81\x82", true, "?", true) == ClipTextSource::Utxt);
        // Plain 'TEXT' without 'styl': prefer 'utxt'
        assert(choose_clip_text_source(true, "Hello", true, "Hello", false) == ClipTextSource::Utxt);
        // 'utxt' without 'TEXT': use 'utxt'
        assert(choose_clip_text_source(true, "Hello", false, "", false) == ClipTextSource::Utxt);
        // Only 'TEXT' (+ 'styl'): use TEXT+styl
        assert(choose_clip_text_source(false, "", true, "Hello", true) == ClipTextSource::TextAndStyl);
        // Malformed/empty 'utxt' with valid 'TEXT': fall back to TEXT+styl
        assert(choose_clip_text_source(true, "", true, "Hello", false) == ClipTextSource::TextAndStyl);
        // Nothing
        assert(choose_clip_text_source(false, "", false, "", false) == ClipTextSource::None);
    }

    std::printf("clip_utxt checks passed\n");
    return 0;
}
'''


def compile_and_run(include_dir: Path, workdir: Path):
    cpp = workdir / "test_clip_utxt.cpp"
    exe = workdir / "test_clip_utxt"
    cpp.write_text(CPP_HARNESS, encoding="utf-8")
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    cc = subprocess.run(
        [*cxx, "-std=c++11", "-O1", "-Wall", "-Wextra", "-Werror",
         "-I", str(include_dir), "-o", str(exe), str(cpp)],
        capture_output=True, text=True, timeout=120,
    )
    if cc.returncode != 0:
        return "compile", cc.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    return run.returncode, run.stdout + run.stderr


MUTATIONS = {
    "odd-byte-mask-dropped": (
        "const size_t usable_len = len & ~size_t(1);",
        "const size_t usable_len = len;",
    ),
    "leading-bom-not-stripped": (
        "if (first == 0xfeffu)\n\t\ti = 2;",
        "if (false)\n\t\ti = 2;",
    ),
    "cr-not-normalized": (
        "append_utf8_cp(out, (cu == '\\r') ? '\\n' : cu);",
        "append_utf8_cp(out, cu);",
    ),
    "lf-not-normalized": (
        "cp = (b0 == '\\n') ? '\\r' : b0;",
        "cp = b0;",
    ),
    "precedence-ignores-lossy-text": (
        "if (has_text && has_styl && utxt_utf8 == text_utf8)",
        "if (has_text && has_styl)",
    ),
}


@unittest.skipIf(shutil.which("c++") is None and not os.environ.get("CXX"), "no C++ compiler")
class ClipUtxtConversionTest(unittest.TestCase):
    def test_conversion_and_precedence(self):
        with tempfile.TemporaryDirectory() as d:
            rc, out = compile_and_run(MACOSX_DIR, Path(d))
            self.assertEqual(rc, 0, out)
            self.assertIn("clip_utxt checks passed", out)

    def test_mutations_fail(self):
        text = CLIP_HEADER.read_text(encoding="utf-8")
        for name, (old, new) in MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(text.count(old), 1, f"anchor for {name} must appear once")
                with tempfile.TemporaryDirectory() as d:
                    inc = Path(d) / "inc"
                    inc.mkdir()
                    (inc / CLIP_HEADER.name).write_text(text.replace(old, new), encoding="utf-8")
                    rc, out = compile_and_run(inc, Path(d))
                    self.assertNotEqual(rc, 0, f"mutation {name} survived:\n{out}")


class ClipSourceContractTest(unittest.TestCase):
    def test_clip_macosx64_contracts(self):
        src = CLIP_MM.read_text(encoding="utf-8")
        code_lines = [line.split("//", 1)[0] for line in src.splitlines()]
        self.assertFalse(any("Mac2HostAddr(" in line for line in code_lines))
        self.assertIn('#include "clip_utxt_conv.h"', src)
        # #3741: flavours are staged for the GetScrap stub's depth-1 replay.
        self.assertIn("StageDataForMacClipboard(utxtData, TYPE_UTXT)", src)
        self.assertIn("StageDataForMacClipboard(textData, TYPE_TEXT)", src)
        self.assertIn("[g_pboard clearContents];", src)
        self.assertIn("writeObjects:", src)
        self.assertNotIn("setString:", src)

    def test_op_get_scrap_vm_safe_contract(self):
        src = EMUL_OP.read_text(encoding="utf-8")
        m = re.search(r"case OP_GET_SCRAP:(.*?)case OP_DEBUG_STR:", src, re.S)
        self.assertIsNotNone(m)
        arm = m.group(1)
        self.assertNotIn("Mac2HostAddr(", arm)
        # #3741: the arm is host-only; it writes the staged bytes page-wise with
        # write intent and never reads the caller's stack arguments. STAGE passes
        # the A7 *value* as a caller identity (stale-replay check); nothing may
        # dereference it or address relative to it.
        code_only = re.sub(r"/\*.*?\*/", "", arm, flags=re.S)
        self.assertEqual(code_only.count("r->a[7]"), 1)
        self.assertIn("ClipImportStage(ReadMacInt32(0x904), r->a[7], ReadMacInt32(0x16a))", code_only)
        self.assertNotRegex(code_only, r"Read\w*\(\s*r->a\[7\]|r->a\[7\]\s*[+\-]")
        self.assertIn("VMGB_ACCESS_WRITE", arm)
        code = re.sub(r"/\*.*?\*/", "", arm, flags=re.S)
        self.assertNotIn("Execute68k", code)


if __name__ == "__main__":
    unittest.main()
