#!/usr/bin/env python3
"""Offline tests for the #3741 staged clipboard import (trigger 2).

Why: the host -> guest clipboard import used to run ZeroScrap/PutScrap as nested
Execute68k calls inside the GetScrap EmulOp (execute depth 2, DEC and external
interrupts deferred). A large PutScrap waited on one of them and the guest froze,
with guest VM on and off. Now the EmulOp only stages host bytes (shared/MacOSX/clip_import_queue.h)
and the GetScrap ROM stub replays them as depth-1 guest calls
(SheepShaver/src/include/scrap_import_stub_bytes.hpp; its encoding and behaviour are
tested by SheepShaver/rom-inspect/test_scrap_import_stub.cpp).

This file checks:
  1. clip_import_queue.h: staging rules (one entry per type, no empty data), the
     replay cursor, skip accounting, and the single-shot (type, length) echo guard
     that keeps the replay's own PutScrap from being exported back to the host.
  2. clip_macosx64.mm: no guest call can run while the import converts. The only
     Execute68k site is GetMacScriptManagerVariable, which checks
     g_clip_staging before calling the guest; ClipImportConvert sets the flag
     around the conversion; PutScrap uses the queue's echo guard.
  3. emul_op.cpp: OP_GET_SCRAP refuses entries without the stub magic and makes no
     nested call.
  4. A STAGE while an import is in flight: refused only when it comes from inside
     the replay (same CurrentA5, deeper A7, within 60 s of Ticks); otherwise the
     abandoned replay is reset so later GetScraps import again (#3748 review).

Each has mutation controls that must turn it red. NOT tested here: live guest
behaviour (make e2e-clipboard-922), or the other EmulOps that still nest guest
calls (listed in the #3741 PR body).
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
SHEEPSHAVER_DIR = TOOLS_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent
MACOSX_DIR = REPO_ROOT / "SheepShaver" / "src" / "MacOSX"
HEADER = MACOSX_DIR / "clip_import_queue.h"
CLIP_MM = MACOSX_DIR / "clip_macosx64.mm"
EMUL_OP = SHEEPSHAVER_DIR / "src" / "emul_op.cpp"

HARNESS = r'''
#include <cstdio>
#include <cstdint>
#include "clip_import_queue.h"
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); fails++; } } while (0)
int main() {
    clip_import::Queue q;
    const char text[] = "hello", other[] = "xy";
    CHECK(q.add(0x54455854, text, 5));
    CHECK(!q.add(0x54455854, other, 2));       // one entry per type: first wins
    CHECK(!q.add(0x75747874, text, 0));        // empty data is not staged
    CHECK(!q.add(0x75747874, nullptr, 3));
    CHECK(q.add(0x75747874, other, 2));
    CHECK(q.size() == 2 && q.has_type(0x75747874));

    // Replay order and lengths.
    CHECK(q.next_length() == 5 && q.current()->type == 0x54455854);
    CHECK(!q.consume_put(0x54455854, 5));      // nothing armed before FILL
    q.filled(true, true);
    CHECK(q.expecting());
    CHECK(!q.consume_put(0x75747874, 5));      // wrong type: a real guest copy, exported
    CHECK(!q.consume_put(0x54455854, 4));      // wrong length: exported
    CHECK(q.consume_put(0x54455854, 5));       // the replay's own put: swallowed
    CHECK(!q.consume_put(0x54455854, 5));      // single-shot
    q.put_result(0);
    CHECK(q.next_length() == 2);
    q.filled(false, false);                    // allocation failure: skipped, nothing armed
    CHECK(!q.expecting());
    CHECK(!q.consume_put(0x75747874, 2));
    CHECK(q.next_length() == 0 && q.current() == nullptr);
    CHECK(q.stats().put_ok == 1 && q.stats().skipped_alloc == 1 && q.stats().swallowed == 1);

    // DONE ends an armed expectation even if PutScrap never reached the patch.
    clip_import::Queue r;
    r.add(1, text, 5);
    r.filled(true, true);
    r.put_result(-108);
    CHECK(!r.expecting() && !r.consume_put(1, 5));
    CHECK(r.stats().put_failed == 1);
    r.clear();
    CHECK(r.size() == 0 && r.next_length() == 0);

    // STAGE while an import is in flight (#3748 review): nested vs abandoned.
    using clip_import::Owner;
    using clip_import::StageVerdict;
    using clip_import::stage_verdict;
    const Owner o = {0x1000, 0x8000, 100};
    const Owner idle = {0x1000, 0x8000, 100};
    CHECK(stage_verdict(false, o, idle) == StageVerdict::start);
    const Owner deeper = {0x1000, 0x7f00, 130};
    CHECK(stage_verdict(true, o, deeper) == StageVerdict::nested);      // from inside the replay
    const Owner same_depth = {0x1000, 0x8000, 400};
    CHECK(stage_verdict(true, o, same_depth) == StageVerdict::stale);   // old frame gone
    const Owner shallower = {0x1000, 0x8100, 400};
    CHECK(stage_verdict(true, o, shallower) == StageVerdict::stale);
    const Owner other_process = {0x2000, 0x7f00, 130};
    CHECK(stage_verdict(true, o, other_process) == StageVerdict::stale);
    const Owner late = {0x1000, 0x7f00, 100 + clip_import::kNestedWindowTicks + 1};
    CHECK(stage_verdict(true, o, late) == StageVerdict::stale);         // A5 reuse, deeper, long after
    const Owner edge = {0x1000, 0x7f00, 100 + clip_import::kNestedWindowTicks};
    CHECK(stage_verdict(true, o, edge) == StageVerdict::nested);
    const Owner wrap_o = {0x1000, 0x8000, 0xfffffff0u};
    const Owner wrap_now = {0x1000, 0x7f00, 0x10};                       // Ticks wrapped
    CHECK(stage_verdict(true, wrap_o, wrap_now) == StageVerdict::nested);
    return fails ? 1 : 0;
}
'''

HEADER_MUTATIONS = {
    "echo guard ignores type": ("type != expect_type_ || ", ""),
    "echo guard not single-shot": ("\t\texpect_ = false;\n\t\tstats_.swallowed++;", "\t\tstats_.swallowed++;"),
    "duplicate types staged": ("\t\t\tif (it.type == type)\n\t\t\t\treturn false;\n\t\tconst", "\t\tconst"),
    "skip arms the echo guard": ("\t\tif (copied) {", "\t\tif (true) {"),
    "DONE keeps expectation": ("\t\tif (err == 0) stats_.put_ok++; else stats_.put_failed++;\n\t\texpect_ = false;",
                               "\t\tif (err == 0) stats_.put_ok++; else stats_.put_failed++;"),
    "stale replay never reset": ("\treturn StageVerdict::stale;\n}", "\treturn StageVerdict::nested;\n}"),
    "nested ignores process": ("if (now.a5 == owner.a5 && now.sp", "if (now.sp"),
    "nested ignores depth": ("now.a5 == owner.a5 && now.sp < owner.sp &&", "now.a5 == owner.a5 &&"),
    "nested has no time bound": ("\t    (uint32_t)(now.ticks - owner.ticks) <= kNestedWindowTicks)",
                                 "\t    true)"),
    "time bound not wrap-safe": ("(uint32_t)(now.ticks - owner.ticks) <= kNestedWindowTicks",
                                 "now.ticks >= owner.ticks && now.ticks - owner.ticks <= kNestedWindowTicks"),
}


def _cxx():
    env = os.environ.get("CXX")
    if env:
        return shlex.split(env)
    for name in ("c++", "clang++", "g++"):
        if shutil.which(name):
            return [name]
    return None


def compile_and_run(header_text: str, workdir: Path) -> tuple[int, str]:
    (workdir / "clip_import_queue.h").write_text(header_text, encoding="utf-8")
    (workdir / "t.cpp").write_text(HARNESS, encoding="utf-8")
    exe = workdir / "t"
    cc = subprocess.run(_cxx() + ["-std=c++11", "-Wall", "-Wextra", "-Werror",
                                  "-I", str(workdir), "-o", str(exe), str(workdir / "t.cpp")],
                        capture_output=True, text=True, timeout=120)
    if cc.returncode != 0:
        return 2, cc.stdout + cc.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    return run.returncode, run.stdout + run.stderr


def function_body(src: str, signature: str) -> str:
    start = src.index(signature)
    brace = src.index("{", start)
    depth = 0
    for i in range(brace, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[brace:i + 1]
    raise AssertionError(f"unterminated body for {signature}")


def code_only(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return "\n".join(line.split("//", 1)[0] for line in text.splitlines())


NESTED_HELPERS = ("static int GetMacScriptManagerVariable(",)


def clip_contract_failures(src: str) -> list[str]:
    """Why the clip bridge could run guest code during import staging, if it can."""
    fails = []
    code = code_only(src)
    # Every Execute68k must sit in the guarded Script Manager helper.
    allowed = []
    for sig in NESTED_HELPERS:
        if sig not in code:
            fails.append(f"missing helper {sig}")
            continue
        body = function_body(code, sig)
        allowed.append(body)
        first_call = body.find("Execute68k")
        guard = body.find("g_clip_staging")
        if first_call >= 0 and (guard < 0 or guard > first_call):
            fails.append(f"{sig} can call the guest before checking g_clip_staging")
    stripped = code
    for body in allowed:
        stripped = stripped.replace(body, "")
    if "Execute68k" in stripped:
        fails.append("Execute68k outside the guarded Script Manager helpers")
    conv = function_body(code, "uint32 ClipImportConvert(")
    on, call, off = (conv.find("g_clip_staging = true"), conv.find("ConvertHostPasteboardToMacScrap()"),
                     conv.find("g_clip_staging = false"))
    if not (0 <= on < call < off):
        fails.append("ClipImportConvert does not hold g_clip_staging around the conversion")
    put = function_body(code, "void PutScrap(")
    if "g_import.consume_put(type, length)" not in put:
        fails.append("PutScrap lacks the (type, length) echo guard")
    if "we_put_this_data" in code:
        fails.append("the old any-type we_put_this_data flag is back")
    stage = function_body(code, "bool ClipImportStage(")
    stale = stage.find("StageVerdict::stale")
    if "clip_import::stage_verdict(" not in stage or stale < 0 or \
            "g_import_active = false" not in stage[stale:] or "g_import_pending = false" not in stage[stale:]:
        fails.append("ClipImportStage does not reset a replay abandoned before FINISH")
    if "g_import_owner = now" not in stage:
        fails.append("ClipImportStage does not record who staged the import")
    return fails


def emul_contract_failures(src: str) -> list[str]:
    m = re.search(r"case OP_GET_SCRAP:(.*?)case OP_DEBUG_STR:", code_only(src), re.S)
    if not m:
        return ["OP_GET_SCRAP arm not found"]
    arm = m.group(1)
    fails = []
    if "kScrapImportMagic" not in arm:
        fails.append("no magic check")
    if "Execute68k" in arm:
        fails.append("nested guest call in OP_GET_SCRAP")
    for step in ("Stage", "Convert", "Next", "Fill", "Done", "Finish"):
        if f"kScrapImportStep{step}" not in arm:
            fails.append(f"step {step} not handled")
    return fails


@unittest.skipIf(_cxx() is None, "no C++ compiler")
class QueueTest(unittest.TestCase):
    def test_queue(self):
        with tempfile.TemporaryDirectory() as d:
            rc, out = compile_and_run(HEADER.read_text(encoding="utf-8"), Path(d))
            self.assertEqual(rc, 0, out)

    def test_queue_mutations_fail(self):
        src = HEADER.read_text(encoding="utf-8")
        for name, (old, new) in HEADER_MUTATIONS.items():
            with self.subTest(name):
                self.assertIn(old, src)
                with tempfile.TemporaryDirectory() as d:
                    rc, out = compile_and_run(src.replace(old, new, 1), Path(d))
                    self.assertNotEqual(rc, 0, f"mutation {name} survived:\n{out}")


class SourceContractTest(unittest.TestCase):
    def test_clip_bridge_stages_without_guest_calls(self):
        self.assertEqual(clip_contract_failures(CLIP_MM.read_text(encoding="utf-8")), [])

    def test_op_get_scrap_is_host_only(self):
        self.assertEqual(emul_contract_failures(EMUL_OP.read_text(encoding="utf-8")), [])

    def test_restoring_nested_putscrap_turns_red(self):
        src = CLIP_MM.read_text(encoding="utf-8")
        nested = src.replace(
            "static bool StageDataForMacClipboard(NSData *pbData, uint32_t type)\n{",
            "static bool StageDataForMacClipboard(NSData *pbData, uint32_t type)\n{\n"
            "\tM68kRegisters r;\n\tExecute68k(0, &r);\t// nested PutScrap", 1)
        self.assertNotEqual(nested, src)
        self.assertIn("Execute68k outside the guarded Script Manager helpers",
                      clip_contract_failures(nested))

    def test_unguarded_script_helper_turns_red(self):
        src = CLIP_MM.read_text(encoding="utf-8")
        mutated = src.replace("\tif (g_clip_staging) {\n\t\tif (varID == smMacSysScript)",
                              "\tif (false) {\n\t\tif (varID == smMacSysScript)", 1)
        self.assertNotEqual(mutated, src)
        self.assertTrue(any("GetMacScriptManagerVariable" in f for f in clip_contract_failures(mutated)))

    def test_any_type_echo_flag_turns_red(self):
        src = CLIP_MM.read_text(encoding="utf-8")
        mutated = src.replace("if (g_import.consume_put(type, length))",
                              "if (we_put_this_data)", 1)
        self.assertNotEqual(mutated, src)
        self.assertTrue(clip_contract_failures(mutated))

    def test_stale_replay_left_blocking_turns_red(self):
        src = CLIP_MM.read_text(encoding="utf-8")
        mutated = src.replace("\t\tg_import_active = false;\n\t\tg_import_pending = false;\n\t\tg_import.clear();",
                              "", 1)
        self.assertNotEqual(mutated, src)
        self.assertIn("ClipImportStage does not reset a replay abandoned before FINISH",
                      clip_contract_failures(mutated))

    def test_missing_magic_check_turns_red(self):
        src = EMUL_OP.read_text(encoding="utf-8")
        mutated = src.replace("if (r->d[2] != kScrapImportMagic) {", "if (false) {", 1)
        self.assertNotEqual(mutated, src)
        self.assertIn("no magic check", emul_contract_failures(mutated))


if __name__ == "__main__":
    unittest.main()
