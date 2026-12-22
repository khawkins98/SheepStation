#!/usr/bin/env python3
"""Offline tests for the #3741 clipboard font lookup (no nested Font Manager calls).

Why: the host clipboard bridge (shared/MacOSX/clip_macosx64.mm) runs inside the
GetScrap/PutScrap EmulOps, so each guest call it makes is a nested Execute68k at
execute depth 2, where DEC and external interrupts stay deferred until the EmulOp
returns. On Mac OS 9.2.2 with guest VM on, the Font Manager's GetFNum ($A900),
reached from the RTF -> 'styl' import, waited on that deferred work and froze the
Mac. The fix resolves fonts host-side (shared/MacOSX/clip_font_map.h).

This file checks two things:
  1. clip_font_map.h maps the fixed classic family IDs and script ranges correctly
     (compiled with the system C++ compiler; no AppKit needed, so it runs on Linux CI).
  2. clip_macosx64.mm's 68k thunks contain none of the Font Manager / Resource
     Manager traps the old lookup used, and its font helpers use clip_font_map.

Each check has mutation controls that must turn it red. What this does NOT test:
the live guest behaviour (the e2e `clipboard` lane in run_apps_922.py does), or
that the remaining nested calls (Memory, Scrap and Script Manager) can never wait.
"""
from __future__ import annotations

import os
import re
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parents[1]
MACOSX_DIR = REPO_ROOT / "SheepShaver" / "src" / "MacOSX"
HEADER = MACOSX_DIR / "clip_font_map.h"
CLIP_MM = MACOSX_DIR / "clip_macosx64.mm"

HARNESS = r'''
#include <cstdio>
#include <cstring>
#include "clip_font_map.h"
using namespace clip_font_map;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
int main() {
    // Fixed classic family IDs (Inside Macintosh: Text; Universal Interfaces kFontID*).
    CHECK(family_to_id("New York") == 2);
    CHECK(family_to_id("Geneva") == 3);
    CHECK(family_to_id("Monaco") == 4);
    CHECK(family_to_id("Times") == 20);
    CHECK(family_to_id("Helvetica") == 21);
    CHECK(family_to_id("Courier") == 22);
    CHECK(family_to_id("Symbol") == 23);
    CHECK(family_to_id("helvetica") == 21);          // host names differ in case only
    CHECK(family_to_id("Helvetica Neue") == -1);     // exact family, never a prefix
    CHECK(family_to_id("Charcoal") == -1);           // per-system ID: unknown here
    CHECK(family_to_id("") == -1);
    CHECK(family_to_id(nullptr) == -1);
    // systemFont/applFont are aliases, never table entries.
    CHECK(id_to_family(0) == nullptr);
    CHECK(id_to_family(1) == nullptr);
    CHECK(id_to_family(21) && std::strcmp(id_to_family(21), "Helvetica") == 0);
    CHECK(id_to_family(20) && std::strcmp(id_to_family(20), "Times") == 0);
    CHECK(id_to_family(4) && std::strcmp(id_to_family(4), "Monaco") == 0);
    CHECK(id_to_family(1000) == nullptr);
    for (const FamilyId &f : kFixedFamilies)
        CHECK(family_to_id(f.family) == f.id && id_to_family(f.id) == f.family);
    // Script ranges.
    CHECK(script_for_id(0, 1) == 1);                 // systemFont follows the system script
    CHECK(script_for_id(1, 1) == 1);                 // applFont too
    CHECK(script_for_id(21, 1) == 0);
    CHECK(script_for_id(0x3fff, 1) == 0);
    CHECK(script_for_id(0x4000, 0) == 1);            // first block: script 1 (Japanese)
    CHECK(script_for_id(0x41ff, 0) == 1);
    CHECK(script_for_id(0x4200, 0) == 2);
    CHECK(script_for_id((int16_t)0x7fff, 0) == 32);
    CHECK(script_for_id((int16_t)0x8000, 3) == 0);   // negative IDs: no script block
    if (fails) return 1;
    std::printf("clip_font_map checks passed\n");
    return 0;
}
'''

# 68k thunk words the old font lookup used. Each can make the guest load a
# resource or take a page-in, which a nested Execute68k cannot wait for (#3741).
BLOCKING_THUNK_WORDS = {
    "GetFNum": "0xa9, 0x00",
    "GetFontName": "0xa8, 0xff",
    "CountResources": "0xa9, 0x9c",
    "GetIndResource": "0xa9, 0x9d",
    "SetResLoad": "0xa9, 0x9b",
    "GetResInfo": "0xa9, 0xa8",
    "FontToScript selector": "0x82, 0x02, 0x00, 0x06",
}


# The same traps reached through Execute68kTrap(<word>, ...) instead of a thunk byte
# array, in any hex case. #3741 review: the byte-pair scan alone missed that form.
BLOCKING_TRAP_WORDS = {
    "GetFNum": 0xA900, "GetFontName": 0xA8FF, "CountResources": 0xA99C,
    "GetIndResource": 0xA99D, "SetResLoad": 0xA99B, "GetResInfo": 0xA9A8,
    "ScriptUtil": 0xA8B5,
}
# ScriptUtil selectors that reach the Font Manager or a Script Manager table through a
# nested call at GetScrap depth: FontToScript ($82020006) and GetScriptVariable ($8404000C).
BLOCKING_SCRIPTUTIL_SELECTORS = {
    "FontToScript selector": (0x82, 0x02, 0x00, 0x06),
    "GetScriptVariable selector": (0x84, 0x04, 0x00, 0x0C),
}


def _strip_comments(src: str) -> str:
    code = "\n".join(line.split("//", 1)[0] for line in src.splitlines())
    return re.sub(r"/\*.*?\*/", "", code, flags=re.S)


def _byte_seq_re(words) -> re.Pattern:
    return re.compile(r"\s*,\s*".join(rf"0x0*{w:x}\b" for w in words), re.I)


def blocking_guest_calls(src: str) -> list[str]:
    """Names of blocking guest calls present in code (comments stripped), whether
    written as thunk bytes (any hex case or spacing) or as Execute68kTrap(<word>)."""
    code = _strip_comments(src)
    found = []
    for name, word in BLOCKING_THUNK_WORDS.items():
        parts = [int(x, 16) for x in word.split(",")]
        if _byte_seq_re(parts).search(code):
            found.append(name)
    for name, sel in BLOCKING_SCRIPTUTIL_SELECTORS.items():
        if _byte_seq_re(sel).search(code) and name not in found:
            found.append(name)
    for name, trap in BLOCKING_TRAP_WORDS.items():
        if re.search(rf"Execute68kTrap\s*\(\s*0x0*{trap:x}\b", code, re.I) and name not in found:
            found.append(name)
    return found


def font_helpers_use_map(src: str) -> bool:
    name = re.search(r"static NSString \*FontNameFromFontID\(int16_t fontID\)\n\{(.*?)\n\}", src, re.S)
    fid = re.search(r"static int16_t FontIDFromFontNameAndScript\(NSString \*fontName, ScriptCode script\)\n\{(.*?)\n\}", src, re.S)
    script = re.search(r"static ScriptCode ScriptNumberForFontID\(int16_t fontID\)\n\{(.*?)\n\}", src, re.S)
    return bool(
        name and "clip_font_map::id_to_family" in name.group(1) and "Execute68k" not in name.group(1)
        and fid and "clip_font_map::family_to_id" in fid.group(1)
        and script and "clip_font_map::script_for_id" in script.group(1)
        and "Execute68k" not in script.group(1)
    )


def compile_and_run(include_dir: Path, workdir: Path):
    cpp = workdir / "t.cpp"
    exe = workdir / "t"
    cpp.write_text(HARNESS, encoding="utf-8")
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    cc = subprocess.run([*cxx, "-std=c++11", "-Wall", "-Wextra", "-Werror", "-I", str(include_dir),
                         "-o", str(exe), str(cpp)], capture_output=True, text=True, timeout=120)
    if cc.returncode != 0:
        return "compile", cc.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    return run.returncode, run.stdout + run.stderr


HEADER_MUTATIONS = {
    "helvetica-id-wrong": ('{21, "Helvetica"},', '{22, "Helvetica"},'),
    "case-sensitive-match": ("strcasecmp(f.family, family)", "strcmp(f.family, family)"),
    "script-block-off-by-one": ("return ((id - 0x4000) >> 9) + 1;", "return ((id - 0x4000) >> 9);"),
    "aliases-ignore-system-script": ("if (id == 0 || id == 1)\n\t\treturn system_script;",
                                     "if (false)\n\t\treturn system_script;"),
    "negative-ids-get-a-block": ("\tif (id < 0x4000)\n", "\tif (id >= 0 && id < 0x4000)\n"),
}


@unittest.skipIf(shutil.which("c++") is None and not os.environ.get("CXX"), "no C++ compiler")
class ClipFontMapTest(unittest.TestCase):
    def test_mapping(self):
        with tempfile.TemporaryDirectory() as d:
            rc, out = compile_and_run(MACOSX_DIR, Path(d))
            self.assertEqual(rc, 0, out)
            self.assertIn("clip_font_map checks passed", out)

    def test_mapping_mutations_fail(self):
        text = HEADER.read_text(encoding="utf-8")
        for name, (old, new) in HEADER_MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(text.count(old), 1, f"anchor for {name} must appear once")
                with tempfile.TemporaryDirectory() as d:
                    inc = Path(d) / "inc"
                    inc.mkdir()
                    (inc / HEADER.name).write_text(text.replace(old, new), encoding="utf-8")
                    rc, out = compile_and_run(inc, Path(d))
                    self.assertNotEqual(rc, 0, f"mutation {name} survived:\n{out}")


class ClipNoNestedFontManagerTest(unittest.TestCase):
    def setUp(self):
        self.src = CLIP_MM.read_text(encoding="utf-8")

    def test_no_blocking_thunks(self):
        self.assertEqual(blocking_guest_calls(self.src), [])

    def test_font_helpers_use_host_map(self):
        self.assertIn('#include "clip_font_map.h"', self.src)
        self.assertTrue(font_helpers_use_map(self.src))

    def test_reinserting_getfnum_turns_red(self):
        # Mutation control: the pre-#3741 GetFNum thunk, put back.
        mutated = self.src.replace(
            "static NSString *FontNameFromFontID(int16_t fontID)\n",
            "static uint8_t ns3741_mut[] = {\n\t0x2f, 0x0a,\n\t0x2f, 0x0b,\n\t0xa9, 0x00,\t// GetFNum()\n};\n"
            "static NSString *FontNameFromFontID(int16_t fontID)\n", 1)
        self.assertNotEqual(mutated, self.src)
        self.assertEqual(blocking_guest_calls(mutated), ["GetFNum"])

    def test_each_blocking_word_is_detected(self):
        for name, word in BLOCKING_THUNK_WORDS.items():
            with self.subTest(trap=name):
                self.assertIn(name, blocking_guest_calls(self.src + f"\nstatic uint8_t m[] = {{ {word} }};\n"))

    def test_scan_catches_other_spellings_and_trap_calls(self):
        # #3741 review: uppercase hex, odd spacing, Execute68kTrap(<word>) and the
        # GetScriptVariable selector must all be caught, not only "0xa9, 0x00".
        cases = {
            "GetFNum": "static uint8_t m[] = { 0xA9,0x00 };",
            "GetFontName": "Execute68kTrap(0xA8FF, &r);",
            "CountResources": "Execute68kTrap( 0xa99c , &r);",
            "GetScriptVariable selector": "static uint8_t m[] = { 0x84, 0x04, 0x00, 0x0C };",
            "ScriptUtil": "Execute68kTrap(0xa8b5, &r);",
        }
        for name, snippet in cases.items():
            with self.subTest(name=name):
                self.assertIn(name, blocking_guest_calls(self.src + "\n" + snippet + "\n"))

    def test_commented_word_is_not_code(self):
        self.assertEqual(blocking_guest_calls("// 0xa9, 0x00 GetFNum\n/* 0xa8, 0xff */\n"), [])

    def test_guest_font_name_lookup_turns_red(self):
        # Mutation control: a FontNameFromFontID that goes back to the guest.
        mutated = re.sub(
            r"(static NSString \*FontNameFromFontID\(int16_t fontID\)\n\{)(.*?)(\n\})",
            lambda m: m.group(1) + "\n\tM68kRegisters r;\n\tExecute68k(0, &r);\n\treturn nil;" + m.group(3),
            self.src, count=1, flags=re.S)
        self.assertNotEqual(mutated, self.src)
        self.assertFalse(font_helpers_use_map(mutated))


if __name__ == "__main__":
    unittest.main()
