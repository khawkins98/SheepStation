#!/usr/bin/env python3
"""Unit tests for check_jit_codegen.py and jit-codegen.json (Wave 2 GO #5).

Pure offline Python tests (no SheepShaver binary required) suitable for
`make -C SheepShaver test-tools-ci`.
"""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOLS_DIR = Path(__file__).resolve().parents[1]
for _sub in (TOOLS_DIR, TOOLS_DIR / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

import check_jit_codegen as cjc  # noqa: E402


class TestNormaliseA64(unittest.TestCase):
    def test_mov_wide_masks_imm16_preserves_rd_hw_opc(self):
        # MOVZ X10, #0x1234, LSL #0  -> 0xd282468a
        # MOVZ X10, #0xabcd, LSL #0  -> 0xd29579aa
        w1, rd1 = cjc.normalise_a64_word(0xD282468A)
        w2, rd2 = cjc.normalise_a64_word(0xD29579AA)
        self.assertEqual(w1, w2)
        self.assertEqual(w1, 0xD280000A)
        self.assertIsNone(rd1)
        self.assertIsNone(rd2)
        # MOVK X10, #0x5678, LSL #16 -> 0xf2aacf0a (preserves hw=1 and MOVK opcode)
        wk, _ = cjc.normalise_a64_word(0xF2AACF0A)
        self.assertEqual(wk, 0xF2A0000A)
        self.assertNotEqual(wk, w1)
        # MOVN W3, #0x00ff -> 0x12801fe3
        wn, _ = cjc.normalise_a64_word(0x12801FE3)
        self.assertEqual(wn, 0x12800003)

    def test_b_bl_masks_imm26_preserves_link_bit(self):
        b1, _ = cjc.normalise_a64_word(0x14000123)
        b2, _ = cjc.normalise_a64_word(0x17FFFFAB)
        self.assertEqual(b1, 0x14000000)
        self.assertEqual(b2, 0x14000000)
        bl1, _ = cjc.normalise_a64_word(0x97FFFF91)
        self.assertEqual(bl1, 0x94000000)
        self.assertNotEqual(b1, bl1)

    def test_adrp_and_paired_pageoff_only(self):
        # ADRP X13, #page_a vs ADRP X13, #page_b
        adrp_a = 0xD0F7688D
        adrp_b = 0x9000122D
        # Followed by unshifted ADD X13, X13, #0x128 (0x9104a1ad) vs #0x340 (0x910d01ad)
        seq_a = cjc.normalise_a64_words([adrp_a, 0x9104A1AD])
        seq_b = cjc.normalise_a64_words([adrp_b, 0x910D01AD])
        self.assertEqual(seq_a, seq_b)
        self.assertEqual(seq_a[0], "9000000d")
        self.assertEqual(seq_a[1], "910001ad")

        # Shifted ADD X14, X13, #0x4000 (sh=1, 0x914011ae) vs #0x8000 (0x914021ae) MUST NOT be masked!
        stride_4k = cjc.normalise_a64_words([adrp_a, 0x914011AE])
        stride_8k = cjc.normalise_a64_words([adrp_a, 0x914021AE])
        self.assertNotEqual(stride_4k[1], stride_8k[1])

        # ADRP X16, sym; LDR W16, [X16, #0x18] (0xb9401a10) vs #0x24 (0xb9402610)
        ldr_a = cjc.normalise_a64_words([0x90000110, 0xB9401A10])
        ldr_b = cjc.normalise_a64_words([0xF0123450, 0xB9402610])
        self.assertEqual(ldr_a, ldr_b)
        self.assertEqual(ldr_a[1], "b9400210")

        # Unpaired LDR W0, [X20, #0x420] MUST NOT be masked!
        unpaired = cjc.normalise_a64_words([0xB9442280])
        self.assertEqual(unpaired, ["b9442280"])

        # Conditional branches (CBNZ/TBZ) MUST NOT be masked!
        cbnz = cjc.normalise_a64_words([0x350013C1, 0x37000140])
        self.assertEqual(cbnz, ["350013c1", "37000140"])


class TestParseAndCompare(unittest.TestCase):
    def test_parse_batch_dump_extracts_hot_cold_and_first_match(self):
        sample = "\n".join([
            "=== VECTOR vec_a ===",
            "[JIT-DUMP-ARM64] ppc=10004000..10004008 code=0x110000000 bytes=16 insns=2 hot=3 cold=1 (LE words):",
            "  +0000: d282468a d65f03c0 14000005 97ffff11",
            "[JIT-DUMP-ARM64] ppc=10004000..10004008 code=0x110000100 bytes=4 insns=1 hot=1 cold=0 (LE words):",
            "  +0000: d65f03c0",
            "=== VECTOR vec_b ===",
            "[JIT-DUMP-ARM64] ppc=10005000..10005004 code=0x110000200 bytes=4 insns=1 hot=1 cold=0 (LE words):",
            "  +0000: d503201f",
            "[JIT-DUMP-ARM64] ppc=10004000..10004004 code=0x110000300 bytes=8 insns=1 (LE words):",
            "  +0000: aa0003f4 d65f03c0",
        ])
        parsed = cjc.parse_batch_dump(sample, "10004000")
        self.assertEqual(set(parsed.keys()), {"vec_a", "vec_b"})
        self.assertEqual(parsed["vec_a"]["hot_insns"], 3)
        self.assertEqual(parsed["vec_a"]["cold_insns"], 1)
        self.assertEqual(parsed["vec_a"]["norm_words"], ["d280000a", "d65f03c0", "14000000", "94000000"])
        self.assertEqual(parsed["vec_b"]["hot_insns"], 2)
        self.assertEqual(parsed["vec_b"]["cold_insns"], 0)
        self.assertEqual(parsed["vec_b"]["norm_words"], ["aa0003f4", "d65f03c0"])

    def test_missing_capstone_never_fails(self):
        expected = {
            "name": "sample",
            "category": "alu",
            "mode": "flat",
            "hot_insns": 2,
            "cold_insns": 0,
            "norm_words": ["aa0003f4", "d65f03c0"],
        }
        actual = {
            "hot_insns": 3,
            "cold_insns": 0,
            "norm_words": ["aa0003f4", "d503201f", "d65f03c0"],
        }
        with mock.patch.dict(sys.modules, {"capstone": None}):
            lines = cjc.try_disasm_a64(["aa0003f4", "d65f03c0"], allow_capstone=True)
            self.assertEqual(lines, ["0xaa0003f4", "0xd65f03c0"])
            diffs = cjc.compare_entry(expected, actual, allow_capstone=True)
            self.assertTrue(diffs)
            self.assertIn("hot 2 -> 3 (+1)", diffs[0])

    def test_update_and_check_cli_roundtrip(self):
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fake_bin = td_path / "SheepShaver"
            fake_bin.write_text("#!/bin/sh\n")
            golden = td_path / "jit-codegen.json"
            golden.write_text(json.dumps({
                "schema_version": 1,
                "entries": [
                    {
                        "name": "v_flat",
                        "category": "alu",
                        "mode": "flat",
                        "ppc_hex": "38640010",
                        "ppc_asm": "addi r3,r4,16",
                        "hot_insns": 0,
                        "cold_insns": 0,
                        "norm_words": [],
                    },
                    {
                        "name": "v_xlate",
                        "category": "mem_xlate",
                        "mode": "xlate",
                        "ppc_hex": "80640000",
                        "ppc_asm": "lwz r3,0(r4)",
                        "hot_insns": 0,
                        "cold_insns": 0,
                        "norm_words": [],
                    },
                ],
            }))

            def fake_compile(binary, entries, mode, timeout_s=30.0):
                self.assertEqual(binary, fake_bin)
                out = {}
                for e in entries:
                    if mode == "flat":
                        out[e["name"]] = {"hot_insns": 2, "cold_insns": 0, "norm_words": ["aa0003f4", "d65f03c0"]}
                    else:
                        out[e["name"]] = {"hot_insns": 2, "cold_insns": 1, "norm_words": ["9000000d", "d65f03c0", "14000000"]}
                return out

            with mock.patch.object(cjc, "compile_batch", side_effect=fake_compile):
                # Before update: must fail
                rc_fail = cjc.main(["--binary", str(fake_bin), "--json", str(golden), "--no-capstone"])
                self.assertEqual(rc_fail, 1)
                # Update: must succeed and write golden values
                rc_upd = cjc.main(["--binary", str(fake_bin), "--json", str(golden), "--update"])
                self.assertEqual(rc_upd, 0)
                # After update: must pass
                rc_pass = cjc.main(["--binary", str(fake_bin), "--json", str(golden), "--no-capstone"])
                self.assertEqual(rc_pass, 0)

            updated = json.loads(golden.read_text())
            self.assertEqual(updated["entries"][1]["hot_insns"], 2)
            self.assertEqual(updated["entries"][1]["cold_insns"], 1)
            self.assertEqual(updated["entries"][1]["norm_words"], ["9000000d", "d65f03c0", "14000000"])

    def test_compile_batch_strips_all_caller_ns_env_vars(self):
        captured_envs: list[dict[str, str]] = []
        fake_stderr = "\n".join([
            "=== VECTOR v1 ===",
            "[JIT-DUMP-ARM64] ppc=10004000..10004004 code=0x110000000 bytes=4 insns=1 hot=1 cold=0 (LE words):",
            "  +0000: d65f03c0",
        ])

        def fake_run(cmd, env=None, **kwargs):
            captured_envs.append(dict(env or {}))
            m = mock.Mock()
            m.returncode = 0
            m.stderr = fake_stderr
            m.stdout = ""
            return m

        polluted = {
            "NS_ICOUNT_EXACT": "1",
            "NS_NK_INTEGRITY": "1",
            "NS_ALTIVEC_FAST_FP": "0",
            "NS_XLATE_FAST_HIT": "0",
            "NS_JIT_SCALAR_FP_FAST": "0",
            "NS_USE_JIT": "0",
            "UNRELATED_KEEP": "yes",
        }
        with mock.patch.dict("os.environ", polluted, clear=False), \
             mock.patch.object(cjc.subprocess, "run", side_effect=fake_run):
            res = cjc.compile_batch(Path("/fake/SheepShaver"), [{"name": "v1", "ppc_hex": "60000000"}], "xlate")
        self.assertIn("v1", res)
        self.assertEqual(len(captured_envs), 1)
        sent = captured_envs[0]
        for leaked in ("NS_ICOUNT_EXACT", "NS_NK_INTEGRITY", "NS_ALTIVEC_FAST_FP",
                       "NS_XLATE_FAST_HIT", "NS_JIT_SCALAR_FP_FAST", "NS_USE_JIT"):
            self.assertNotIn(leaked, sent)
        self.assertEqual(sent.get("UNRELATED_KEEP"), "yes")
        self.assertEqual(sent.get("NS_TEST_JIT"), "1")
        self.assertEqual(sent.get("NS_TEST_JIT_CODEGEN_ONLY"), "xlate")
        self.assertEqual(sent.get("NS_JIT_DUMP_ARM64"), "0x10004000")
        self.assertIn("NS_TEST_HEX_FILE", sent)


class TestGoldenJsonContract(unittest.TestCase):
    def test_committed_golden_json_is_complete_and_well_formed(self):
        doc = json.loads(cjc.DEFAULT_GOLDEN.read_text())
        entries = doc["entries"]
        self.assertGreaterEqual(len(entries), 60)
        names = [e["name"] for e in entries]
        self.assertEqual(len(names), len(set(names)), "duplicate golden entry names")
        modes = {e["mode"] for e in entries}
        self.assertEqual(modes, {"flat", "xlate"})
        categories = {e["category"] for e in entries}
        for req in ("alu", "carry_rc", "branch", "scalar_fp", "altivec", "mem_flat", "mem_xlate"):
            self.assertIn(req, categories)
        for e in entries:
            self.assertGreater(e["hot_insns"], 0, e["name"])
            self.assertGreaterEqual(e["cold_insns"], 0, e["name"])
            self.assertEqual(len(e["norm_words"]), e["hot_insns"] + e["cold_insns"], e["name"])
            for w in e["norm_words"]:
                self.assertRegex(w, r"^[0-9a-f]{8}$")


if __name__ == "__main__":
    unittest.main()
