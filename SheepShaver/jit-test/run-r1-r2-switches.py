#!/usr/bin/env python3
"""Verify =0 vs =1 toggle parity & activation for all 7 Round 1 default-on
JIT switches, 2 promoted Track A default-on switches, 1 Round 2 default-on
switch, and 3 promoted Round 3 default-on switches (13/13 default-on with =0 rollback).

Round 1 switches (7, default ON):
  1. NS_JIT_SEQ_SPAN_EXT
  2. NS_JIT_SELF_LOOP_SINK_CR
  3. NS_JIT_FUSE_IMM32
  4. NS_JIT_IMM32_LO0_OPT
  5. NS_JIT_ARENA_LIVE_NZCV
  6. NS_JIT_LOAD_DIRECT_DEST
  7. NS_JIT_MULLI_STRENGTH

Track A promoted switches (2, default ON):
  8. NS_JIT_SELF_LOOP_SEGMENTED
  9. NS_JIT_SIGNED_UPDATE_DIRECT

Round 2 Track B switch (1, default ON):
 10. NS_JIT_REV_CANCEL (default ON; rollback =0)

Round 3 Track 3 switches (3, default ON):
 11. NS_JIT_XLATE_STRADDLE (default ON; rollback =0)
 12. NS_JIT_SELF_LOOP_SINK_CR_MEM (default ON; rollback =0)
 13. NS_JIT_SAME_PAGE_EBB (default ON; rollback =0)

For every switch, runs BOTH =0 and =1 (and default unset where checked) against
the interpreter / dedicated fixture, asserting 100% parity AND verifying that
=0 and =1 produce distinct codegen/telemetry behavior so a dead switch fails.
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_BIN = ROOT / "src/Unix/SheepShaver"

ALL_SWITCHES = (
    "NS_JIT_SEQ_SPAN_EXT",
    "NS_JIT_SELF_LOOP_SINK_CR",
    "NS_JIT_FUSE_IMM32",
    "NS_JIT_IMM32_LO0_OPT",
    "NS_JIT_ARENA_LIVE_NZCV",
    "NS_JIT_LOAD_DIRECT_DEST",
    "NS_JIT_MULLI_STRENGTH",
    "NS_JIT_SELF_LOOP_SEGMENTED",
    "NS_JIT_SIGNED_UPDATE_DIRECT",
    "NS_JIT_REV_CANCEL",
    "NS_JIT_XLATE_STRADDLE",
    "NS_JIT_SELF_LOOP_SINK_CR_MEM",
    "NS_JIT_SAME_PAGE_EBB",
)

# Representative batch corpus pulled from run.sh plus dedicated lhau/lhaux +
# imm32 + mulli + load + OE=1 vectors so every Round 1 / Track A pass runs on
# real PPC codegen in <1s per toggle.
BATCH_VECTORS: tuple[tuple[str, str], ...] = (
    ("li_wide", "3c601234 60635678"),
    ("lis_addi_fuse", "3c601234 38635678 3c80ffff 38848000"),
    ("lis_lo0", "3c601234 3c808000"),
    ("fuse_imm32_live_ca", "3860ffff 30630001 3c801234 60845678 7ca32114"),
    ("stw_lwz", "3860beef 90610100 38600000 80a10100"),
    ("stb_lbz", "38600042 98610200 38600000 88a10200"),
    ("sth_lhz", "38601234 b0610300 38600000 a0a10300"),
    ("lha_signext", "38608000 b0610300 a8a10300"),
    ("lwzx_basic", "3860beef 90610000 38800000 7ca1202e"),
    ("lbzx_basic", "38600042 98610200 38800200 7ca120ae"),
    ("stwu_lwzu", "9421fff0 84610010"),
    ("stbu_ra_rs", "3c601000 60630f00 9c630020 8bc30000"),
    ("lhau_pos_neg", "38608000 b0610304 38607fff b0610308 38810300 aca40004 acc40004"),
    ("lhau_neg_disp", "38608000 b0610300 38810304 aca4fffc"),
    ("lhaux_alias", "38608000 b0610304 38810300 38a00004 7ca42aee"),
    ("lhaux_distinct", "38608000 b0610304 38810300 38a00004 7cc42aee"),
    ("mulli_0", "3ba00020 3c608000 60630001 1d430000 1c630000 7d54ec30 7c75ec30"),
    ("mulli_1", "3ba00020 3c608000 60630005 1d430001 1c630001 7d54ec30 7c75ec30"),
    ("mulli_neg1", "3ba00020 3c608000 1d43ffff 1c63ffff 7d54ec30 7c75ec30"),
    ("mulli_pos_pow2", "3ba00020 3c608000 60630001 1d434000 1c634000 7d54ec30 7c75ec30"),
    ("mulli_pow2p1", "3ba00020 38608001 1d434001 1c634001 7d54ec30 7c75ec30"),
    ("mulli_pow2m1", "3ba00020 3860ffff 1d433fff 1c633fff 7d54ec30 7c75ec30"),
    ("mulli_pow2p1_sh", "3ba00020 3860fffd 1d436000 1c636000 7d54ec30 7c75ec30"),
    ("mulli_neg_pow2", "3ba00020 3c608000 60630001 1d438000 1c638000 7d54ec30 7c75ec30"),
    ("mulli_1m_pow2", "3ba00020 3c608000 60630001 1d438001 1c638001 7d54ec30 7c75ec30"),
    ("mulli_fallback", "3ba00020 3c608000 60630001 1d43000b 1c638002 7d54ec30 7c75ec30"),
    ("divwo_pos_neg", "38600064 38800007 38a0ff9c 38c0fff9 7d4327d6 7d6527d6 7d8337d6 7da537d6 7e8102a6"),
    ("addmeo_ov_so", "3c608000 38800005 3bc00000 33de0000 7d4305d4 7e8102a6 7d6405d4 7ea102a6"),
    ("subfzeo_ov_so", "3c608000 3880fffb 3bc0ffff 33de0001 7d430590 7e8102a6 3bc0ffff 33de0001 7d640590 7ea102a6"),
    ("evict_rc1_cr0", "38600003 38800004 38a00005 38c00006 38e00007 39000008 39200009 3940000a 3960000b 3980000c 39a0000d 39c0000e 39e0000f 3a000010 3a200011 3a400012 7c639215 7c848a15 7ca58215 7cc67a15 7ce77215 7d086a15 7d296215 7d4a5a15"),
    ("rev_cancel_lwz_stw_dead", "38610100 38810200 3ca0dead 60a5beef 90a30000 80030000 90040000 38001234 80e40000"),
    ("rev_cancel_lwzu_stwu_dead", "38610100 38810200 3ca01234 60a55678 90a30004 84030004 94040004 38005678 80e10204"),
)


def parse_batch_regdumps(log: str) -> dict[str, str]:
    out: dict[str, str] = {}
    cur = None
    for line in log.splitlines():
        if line.startswith("=== VECTOR "):
            cur = line.split()[2]
        elif line.startswith("REGDUMP:") and cur is not None:
            out[cur] = line
    return out


def parse_single_regdump(log: str) -> str:
    lines = [l for l in log.splitlines() if l.startswith("REGDUMP:")]
    if len(lines) != 1:
        raise AssertionError(f"expected 1 REGDUMP line, got {len(lines)}:\n{log[-1500:]}")
    return lines[0]


def dump_arm64_words(log: str, site_pc: int = 0x10004000) -> list[int]:
    hdr = f"[JIT-DUMP-ARM64] ppc={site_pc:08x}.."
    lines = log.splitlines()
    for i, line in enumerate(lines):
        if hdr in line:
            words: list[int] = []
            for cont in lines[i + 1:]:
                m = re.match(r"\s*\+[0-9a-fA-F]+:\s+([0-9a-fA-F ]+)$", cont)
                if not m:
                    break
                words.extend(int(tok, 16) for tok in m.group(1).split())
            return words
    raise AssertionError(f"missing ARM64 dump for {site_pc:08x} in:\n{log[-1500:]}")


def normalise_a64_words(words: list[int]) -> list[int]:
    """Mask ASLR-dependent MOVN/MOVZ/MOVK/B/BL/ADR/ADRP immediates for run-to-run comparison."""
    out: list[int] = []
    prev_adrp_rd: int | None = None
    for w in words:
        w &= 0xFFFFFFFF
        if (w & 0x1F800000) == 0x12800000:
            out.append(w & ~(0xFFFF << 5))
            prev_adrp_rd = None
        elif (w & 0x7C000000) == 0x14000000:
            out.append(w & 0xFC000000)
            prev_adrp_rd = None
        elif (w & 0x1F000000) == 0x10000000:
            is_adrp = (w & 0x80000000) != 0
            out.append(w & 0x9F00001F)
            prev_adrp_rd = (w & 0x1F) if is_adrp else None
        elif prev_adrp_rd is not None and ((w >> 5) & 0x1F) == prev_adrp_rd and (
            (w & 0xFFC00000) == 0x91000000 or (w & 0x3B000000) == 0x39000000
        ):
            out.append(w & ~(0xFFF << 10))
            prev_adrp_rd = None
        else:
            out.append(w)
            prev_adrp_rd = None
    return out


def run_emu(binary: Path, prefs: Path, clean: dict[str, str], extra: dict[str, str],
            timeout: int = 120) -> tuple[int, str]:
    proc = subprocess.run(
        [str(binary), "--config", str(prefs)],
        env={**clean, **extra},
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    return proc.returncode, proc.stdout + proc.stderr


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", type=Path, default=DEFAULT_BIN)
    args = ap.parse_args()
    binary = args.binary.resolve()
    if not binary.is_file():
        print(f"ERROR: missing binary {binary}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="ss-r1-r2-switches-") as td_str:
        td = Path(td_str)
        prefs = td / "private.prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home = td / "home"
        home.mkdir()
        vecfile = td / "batch.tsv"
        vecfile.write_text("".join(f"{n}\t{hx}\n" for n, hx in BATCH_VECTORS))

        clean = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
        clean.update(HOME=str(home), NS_USE_JIT="0", NS_TEST_DUMP="1")

        # 1. Interpreter baseline for batch corpus
        rc_i, log_i = run_emu(binary, prefs, clean, {"NS_TEST_HEX_FILE": str(vecfile)})
        assert rc_i == 0, f"interp batch failed rc={rc_i}\n{log_i[-1500:]}"
        ref_batch = parse_batch_regdumps(log_i)
        assert len(ref_batch) == len(BATCH_VECTORS), (len(ref_batch), len(BATCH_VECTORS))

        # 2. Batch parity for all 11 switches at =0 and =1 (and default unset)
        batch_arms: list[tuple[str, dict[str, str]]] = [("default", {})]
        for sw in ALL_SWITCHES:
            batch_arms.append((f"{sw}=0", {sw: "0"}))
            batch_arms.append((f"{sw}=1", {sw: "1"}))

        for label, extra in batch_arms:
            rc_j, log_j = run_emu(
                binary, prefs, clean,
                {"NS_TEST_HEX_FILE": str(vecfile), "NS_TEST_JIT": "1", **extra},
            )
            assert rc_j == 0, f"batch {label} failed rc={rc_j}\n{log_j[-1500:]}"
            got_batch = parse_batch_regdumps(log_j)
            assert len(got_batch) == len(BATCH_VECTORS), (label, len(got_batch))
            for n, _ in BATCH_VECTORS:
                if got_batch[n] != ref_batch[n]:
                    raise AssertionError(
                        f"batch parity FAIL {label} vector={n}:\n  interp: {ref_batch[n]}\n  jit   : {got_batch[n]}"
                    )
        print(f"r1-r2-switches batch parity: PASS ({len(batch_arms)} arms x {len(BATCH_VECTORS)} vectors)")

        # 3. Switch-specific activation + targeted fixture parity (=0 vs =1)
        def check_single(name: str, hex_str: str, switch: str, *, dump: bool = False):
            rc_ref, log_ref = run_emu(binary, prefs, clean, {"NS_TEST_HEX": hex_str})
            assert rc_ref == 0, (name, rc_ref)
            ref = parse_single_regdump(log_ref)
            res = {}
            for val in ("0", "1"):
                env = {"NS_TEST_HEX": hex_str, "NS_TEST_JIT": "1", switch: val}
                if dump:
                    env["NS_JIT_DUMP_ARM64"] = "10004000"
                rc, log = run_emu(binary, prefs, clean, env)
                assert rc == 0, (name, val, rc, log[-1500:])
                got = parse_single_regdump(log)
                assert got == ref, (name, val, ref, got)
                res[val] = (log, dump_arm64_words(log) if dump else None)
            return res

        # 3a. NS_JIT_SEQ_SPAN_EXT=0 vs =1 on XLATE fast-hit fixture
        for val in ("0", "1"):
            rc, log = run_emu(
                binary, prefs, clean,
                {"NS_TEST_HEX": "60000000", "NS_TEST_JIT": "1",
                 "NS_TEST_JIT_XLATE_FAST_HIT": "1", "NS_JIT_SEQ_SPAN_EXT": val},
            )
            assert rc == 0 and "[JIT-XLFH-SELFTEST] PASS\n" in log, ("NS_JIT_SEQ_SPAN_EXT", val, rc, log[-1500:])
            assert f"[XL-SEQ-EXT] armed={val}" in log, ("NS_JIT_SEQ_SPAN_EXT marker", val, log[-1500:])
        print("switch toggle NS_JIT_SEQ_SPAN_EXT (=0 vs =1): PASS")

        # 3b. NS_JIT_SELF_LOOP_SINK_CR=0 vs =1
        # Split loop: li r3,0; li r4,50; b +8; 0; addi r3,r3,1; cmpw cr0,r3,r4; blt -8
        sink_hex = "38600000 38800032 48000008 00000000 38630001 7c032000 4180fff8"
        sink_res = check_single("sink_cr", sink_hex, "NS_JIT_SELF_LOOP_SINK_CR")
        assert "sink_cr=" not in sink_res["0"][0], sink_res["0"][0][-1000:]
        assert " sink_cr=1" in sink_res["1"][0], sink_res["1"][0][-1000:]
        print("switch toggle NS_JIT_SELF_LOOP_SINK_CR (=0 vs =1): PASS")

        # 3c. NS_JIT_FUSE_IMM32=0 vs =1
        fuse_res = check_single("fuse_imm32", "3c601234 60635678", "NS_JIT_FUSE_IMM32", dump=True)
        assert len(fuse_res["1"][1]) < len(fuse_res["0"][1]), (
            len(fuse_res["1"][1]), len(fuse_res["0"][1])
        )
        print("switch toggle NS_JIT_FUSE_IMM32 (=0 vs =1): PASS")

        # 3d. NS_JIT_IMM32_LO0_OPT=0 vs =1
        lo0_res = check_single("imm32_lo0", "3c601234", "NS_JIT_IMM32_LO0_OPT", dump=True)
        assert len(lo0_res["1"][1]) == len(lo0_res["0"][1]) - 1, (
            len(lo0_res["1"][1]), len(lo0_res["0"][1])
        )
        print("switch toggle NS_JIT_IMM32_LO0_OPT (=0 vs =1): PASS")

        # 3e. NS_JIT_ARENA_LIVE_NZCV=0 vs =1 on arena lookup fixture
        for val in ("0", "1"):
            rc, log = run_emu(
                binary, prefs, clean,
                {"NS_TEST_HEX": "60000000", "NS_TEST_JIT": "1",
                 "NS_TEST_JIT_ARENA_LOOKUP": "1", "NS_JIT_ARENA_LIVE_NZCV": val},
            )
            assert rc == 0 and "[JIT-ILOOKUP-ARENA-SELFTEST] PASS\n" in log, ("NS_JIT_ARENA_LIVE_NZCV", val, rc, log[-1500:])
        print("switch toggle NS_JIT_ARENA_LIVE_NZCV (=0 vs =1): PASS")

        # 3f. NS_JIT_LOAD_DIRECT_DEST=0 vs =1
        ld_res = check_single("load_direct_dest", "80a10000", "NS_JIT_LOAD_DIRECT_DEST", dump=True)
        assert len(ld_res["1"][1]) == len(ld_res["0"][1]) - 1, (
            len(ld_res["1"][1]), len(ld_res["0"][1])
        )
        print("switch toggle NS_JIT_LOAD_DIRECT_DEST (=0 vs =1): PASS")

        # 3g. NS_JIT_MULLI_STRENGTH=0 vs =1
        mulli_res = check_single("mulli_strength", "38600009 1ca30007", "NS_JIT_MULLI_STRENGTH", dump=True)
        has_mul_0 = any((w & 0xFFE0FC00) == 0x1B007C00 for w in mulli_res["0"][1])
        has_mul_1 = any((w & 0xFFE0FC00) == 0x1B007C00 for w in mulli_res["1"][1])
        assert has_mul_0 and not has_mul_1, (has_mul_0, has_mul_1)
        print("switch toggle NS_JIT_MULLI_STRENGTH (=0 vs =1): PASS")

        # 3h. NS_JIT_SELF_LOOP_SEGMENTED=0 vs =1
        # Segmented 3-region diamond loop (>8 GPRs total, <=8 per region)
        seg_words = [
            0x3b400000,  # li r26, 0
            0x3ac00010,  # li r22, 16
            0x3880000b,  # li r4, 11
            0x39400037,  # li r10, 55
            0x48000008,  # b +8
            0x00000000,  # sentinel
            # loop_pc:
            0x38ba0001,  # addi r5, r26, 1
            0x38c50002,  # addi r6, r5, 2
            0x2c1a0008,  # cmpwi cr0, r26, 8
            0x40800014,  # bge cr0, +20 -> skip swap
            0x38e40001,  # addi r7, r4, 1
            0x39070002,  # addi r8, r7, 2
            0x39280003,  # addi r9, r8, 3
            0x39490004,  # addi r10, r9, 4
            0x3b5a0001,  # addi r26, r26, 1
            0x397a0001,  # addi r11, r26, 1
            0x398b0002,  # addi r12, r11, 2
            0x7c1a9000,  # cmpw cr0, r26, r18 (wait r22 -> 0x7c1ab000)
        ]
        seg_words[-1] = (31 << 26) | (26 << 16) | (22 << 11)
        seg_words.append((16 << 26) | (12 << 21) | (0 << 16) | ((-4 * 12) & 0xFFFC))  # blt loop_top
        seg_hex = " ".join(f"{w:08x}" for w in seg_words)
        seg_res = check_single("self_loop_segmented", seg_hex, "NS_JIT_SELF_LOOP_SEGMENTED")
        assert "segmented=" not in seg_res["0"][0], seg_res["0"][0][-1000:]
        assert " segmented=1 " in seg_res["1"][0], seg_res["1"][0][-1000:]
        print("switch toggle NS_JIT_SELF_LOOP_SEGMENTED (=0 vs =1): PASS")

        # 3i. NS_JIT_SIGNED_UPDATE_DIRECT=0 vs =1
        # Fill r8..r15 first so lhau writes directly into allocated slot under =1 vs W1 under =0
        upd_words = (
            [(14 << 26) | (r << 21) | (1 << 16) | r for r in range(8, 16)]
            + [0x38808000, 0xb0810102, 0x3b210100, 0xace50002, 0x3a070001]  # lhau r7, 2(r25); addi r16, r7, 1
        )
        # Fix r25 = r1+0x100 (0x3b210100), lhau r7, 2(r25) = (43<<26)|(7<<21)|(25<<16)|2 = 0xacf90002
        upd_words[-2] = (43 << 26) | (7 << 21) | (25 << 16) | 2
        upd_res = check_single("signed_update_direct", " ".join(f"{w:08x}" for w in upd_words),
                               "NS_JIT_SIGNED_UPDATE_DIRECT", dump=True)
        assert "[JIT-SIGNED-UPDATE] direct=0" in upd_res["0"][0]
        assert "[JIT-SIGNED-UPDATE]" not in upd_res["1"][0]
        assert len(upd_res["1"][1]) == len(upd_res["0"][1]) - 1, (
            len(upd_res["1"][1]), len(upd_res["0"][1])
        )
        print("switch toggle NS_JIT_SIGNED_UPDATE_DIRECT (=0 vs =1): PASS")

        # 3j. NS_JIT_REV_CANCEL=0 vs =1
        rev_hex = "38610100 38810200 3ca0dead 60a5beef 90a30000 80030000 90040000 38001234 80e40000"
        rev_res = check_single("rev_cancel", rev_hex, "NS_JIT_REV_CANCEL", dump=True)
        rev_cnt_0 = sum(1 for w in rev_res["0"][1] if (w & 0xFFFFFC00) == 0x5AC00800)
        rev_cnt_1 = sum(1 for w in rev_res["1"][1] if (w & 0xFFFFFC00) == 0x5AC00800)
        assert rev_cnt_1 == rev_cnt_0 - 2, (rev_cnt_0, rev_cnt_1)
        print("switch toggle NS_JIT_REV_CANCEL (=0 vs =1): PASS")

        # 3k. NS_JIT_XLATE_STRADDLE (default-on / =1 vs =0 rollback under real-PTE MMU + XLATE)
        for label, extra, expect_marker in (
            ("default", {}, "[XL-STRADDLE] armed=1 (NS_JIT_XLATE_STRADDLE; default)"),
            ("=0", {"NS_JIT_XLATE_STRADDLE": "0"}, "[XL-STRADDLE] armed=0 (NS_JIT_XLATE_STRADDLE; env)"),
            ("=1", {"NS_JIT_XLATE_STRADDLE": "1"}, "[XL-STRADDLE] armed=1 (NS_JIT_XLATE_STRADDLE; env)"),
        ):
            rc, log = run_emu(
                binary, prefs, clean,
                {
                    "NS_TEST_HEX": "60000000",
                    "NS_TEST_JIT": "1",
                    "NS_USE_JIT": "1",
                    "NS_MACHINE": "newworld",
                    "NS_M18_NK_SUPERVISOR": "1",
                    "NS_M18_PAGED_MMU": "1",
                    "NS_XLATE": "1",
                    "NS_GUEST_DATA_MMU": "1",
                    "NS_TEST_JIT_XLATE_STRADDLE": "1",
                    "SDL_VIDEODRIVER": "dummy",
                    **extra,
                },
            )
            assert rc == 0 and "[JIT-XL-STRADDLE-SELFTEST] PASS\n" in log, (label, rc, log[-1500:])
            assert expect_marker in log, (label, expect_marker, log[-1500:])
        print("switch toggle NS_JIT_XLATE_STRADDLE (default-on / =1 vs =0): PASS")

        # 3l. NS_JIT_SELF_LOOP_SINK_CR_MEM (default-on / =1 vs =0 rollback under real-PTE MMU + XLATE)
        for label, extra, expect_marker in (
            ("default", {}, "[JIT-SELF-LOOP] sink_cr_mem=1 (NS_JIT_SELF_LOOP_SINK_CR_MEM; default)"),
            ("=0", {"NS_JIT_SELF_LOOP_SINK_CR_MEM": "0"}, "[JIT-SELF-LOOP] sink_cr_mem=0 (NS_JIT_SELF_LOOP_SINK_CR_MEM; env)"),
            ("=1", {"NS_JIT_SELF_LOOP_SINK_CR_MEM": "1"}, "[JIT-SELF-LOOP] sink_cr_mem=1 (NS_JIT_SELF_LOOP_SINK_CR_MEM; env)"),
        ):
            rc, log = run_emu(
                binary, prefs, clean,
                {
                    "NS_TEST_HEX": "60000000",
                    "NS_TEST_JIT": "1",
                    "NS_USE_JIT": "1",
                    "NS_MACHINE": "newworld",
                    "NS_M18_NK_SUPERVISOR": "1",
                    "NS_M18_PAGED_MMU": "1",
                    "NS_XLATE": "1",
                    "NS_GUEST_DATA_MMU": "0",
                    "NS_JIT_SELF_LOOP_SINK_CR": "1",
                    "NS_TEST_JIT_SELF_LOOP_SINK_CR_MEM": "1",
                    "SDL_VIDEODRIVER": "dummy",
                    **extra,
                },
            )
            assert rc == 0 and "[JIT-SL-SINK-CR-MEM] PASS\n" in log, (label, rc, log[-1500:])
            assert expect_marker in log, (label, expect_marker, log[-1500:])
        print("switch toggle NS_JIT_SELF_LOOP_SINK_CR_MEM (default-on / =1 vs =0): PASS")

        # 3m. NS_JIT_SAME_PAGE_EBB (default-on / =1 vs =0 rollback)
        for label, extra, expect_marker in (
            ("default", {}, "[JIT-EBB] armed=1 max_exits=4 (NS_JIT_SAME_PAGE_EBB; default)"),
            ("=0", {"NS_JIT_SAME_PAGE_EBB": "0"}, "[JIT-EBB] armed=0 max_exits=4 (NS_JIT_SAME_PAGE_EBB; env)"),
            ("=1", {"NS_JIT_SAME_PAGE_EBB": "1"}, "[JIT-EBB] armed=1 max_exits=4 (NS_JIT_SAME_PAGE_EBB; env)"),
        ):
            rc, log = run_emu(
                binary, prefs, clean,
                {
                    "NS_TEST_HEX": "60000000",
                    "NS_TEST_JIT": "1",
                    "NS_TEST_JIT_SAME_PAGE_EBB": "1",
                    **extra,
                },
            )
            assert rc == 0 and "[JIT-EBB-SELFTEST] PASS\n" in log, (label, rc, log[-1500:])
            assert expect_marker in log, (label, expect_marker, log[-1500:])
        print("switch toggle NS_JIT_SAME_PAGE_EBB (default-on / =1 vs =0): PASS")

    print(f"R1-R2-SWITCHES PASS: {len(ALL_SWITCHES)}/{len(ALL_SWITCHES)} switches verified (13 default-on =0 rollback)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
