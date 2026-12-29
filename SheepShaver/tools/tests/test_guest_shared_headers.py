#!/usr/bin/env python3
"""The guest headers SheepStation-Apps vendors match their manifest and the engine.

These headers are a contract across repositories: Apps carries byte-identical copies and
checks them against its copy of shared-headers.json, so an edit here without a manifest update
would leave the two repositories disagreeing silently.
"""

import hashlib
import json
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

SHAVER = Path(__file__).resolve().parents[2]
LAUNCHER = SHAVER / "tools" / "guest-tools-launcher"
MANIFEST = LAUNCHER / "shared-headers.json"
HEADERS = ("gt_host_guard.h", "guest_tools_common.h", "restart_request.h")

# emul_op.h and xlowmem.h are the engine's own definitions, compiled rather than parsed.
ENGINE_CONTRACT = """
#include <cstdint>
typedef uint16_t uint16;
typedef uint32_t uint32;
struct M68kRegisters;
#include "emul_op.h"
#include "xlowmem.h"
#include "gt_host_guard.h"
static_assert(kGtHostCallOpcode == M68K_EMUL_OP_DEBUG_STR, "host-call opcode");
static_assert(kGtSheepStationSigAddr == XLM_SHEEPSTATION_SIG, "signature address");
static_assert(kGtSheepStationSig2Addr == XLM_SHEEPSTATION_SIG2, "second signature address");
#define FOURCC(a, b, c, d) \\
    (((uint32)(a) << 24) | ((uint32)(b) << 16) | ((uint32)(c) << 8) | (uint32)(d))
static_assert(kGtSheepStationSig == %s, "signature word");
static_assert(kGtSheepStationSig2 == %s, "second signature word");
"""


class GuestSharedHeadersTest(unittest.TestCase):
    def test_manifest_matches_headers(self):
        manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
        self.assertEqual(set(manifest), {"schema", "version", "files"})
        self.assertEqual(manifest["schema"], "sheepstation-guest-shared-headers/1")
        self.assertIs(type(manifest["version"]), int)
        self.assertGreater(manifest["version"], 0)
        actual = {name: hashlib.sha256((LAUNCHER / name).read_bytes()).hexdigest()
                  for name in HEADERS}
        self.assertEqual(manifest["files"], actual,
                         "header changed: update its hash and raise version in shared-headers.json, "
                         "then run guest_contract.py --sync in SheepStation-Apps")

    def test_headers_are_self_contained(self):
        """A vendored copy cannot reach any other SheepStation header."""
        for name in HEADERS:
            text = (LAUNCHER / name).read_text(encoding="utf-8")
            local = set(re.findall(r'#\s*include\s+"([^"]+)"', text))
            self.assertLessEqual(local, set(HEADERS), name)

    def compile_contract(self, launcher):
        source = (SHAVER / "src" / "emul_op.cpp").read_text(encoding="utf-8")
        words = []
        for name in ("want_sig1", "want_sig2"):
            found = re.findall(rf"const uint32 {name} = (FOURCC\([^;]*\));", source)
            self.assertEqual(len(found), 1, f"emul_op.cpp no longer defines {name} once")
            words.append(found[0])
        with tempfile.TemporaryDirectory() as tmp:
            unit = Path(tmp) / "contract.cpp"
            unit.write_text(ENGINE_CONTRACT % tuple(words), encoding="utf-8")
            return subprocess.run(
                ["c++", "-std=c++17", "-fsyntax-only", "-I", str(launcher),
                 "-I", str(SHAVER / "src" / "include"), str(unit)],
                capture_output=True, text=True, timeout=60)

    def test_constants_equal_the_engine(self):
        result = self.compile_contract(LAUNCHER)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_each_wrong_constant_is_caught(self):
        original = (LAUNCHER / "gt_host_guard.h").read_text(encoding="utf-8")
        for good, bad, message in (
                ("kGtHostCallOpcode = 0xfe67", "kGtHostCallOpcode = 0xfe68", "host-call opcode"),
                ("SigAddr = 0x2860u", "SigAddr = 0x2868u", "signature address"),
                ("Sig2Addr = 0x2864u", "Sig2Addr = 0x286cu", "second signature address"),
                ("Sig = 0x53485354u", "Sig = 0x53485355u", "signature word"),
                ("Sig2 = 0x42616168u", "Sig2 = 0x42616169u", "second signature word")):
            with self.subTest(message), tempfile.TemporaryDirectory() as tmp:
                self.assertEqual(original.count(good), 1)
                (Path(tmp) / "gt_host_guard.h").write_text(original.replace(good, bad),
                                                          encoding="utf-8")
                result = self.compile_contract(tmp)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(message, result.stderr)
                self.assertEqual(result.stderr.count("error:"), 1, result.stderr)


if __name__ == "__main__":
    unittest.main()
