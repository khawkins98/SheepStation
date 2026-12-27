"""Offline contract and mutant-kill tests for the live 9.2.2 Mixed-Mode callback probe.

Verifies:
  1. Clean-room source audit of SheepShaver/tools/guest-mixedmode-probe/ (zero testbench
     headers, zero 0xFExx EmulOp opcodes, zero 0x2860/0x2864 host-signature reads).
  2. Constant parity between mixedmode_live_probe.c and run_mixedmode_live_922.py.
  3. Journal parsing, positive contract checks, and independent r2, argument-order,
     return-value, RoutineDescriptor-header, and caller-r2/r1 restoration mutant kills.
  4. Runner launch contract (pinned 9.2.2 profile, pinned RTC epoch, no host-lock bypass).
"""
from __future__ import annotations

from pathlib import Path
import re
import sys
import unittest

TOOLS = Path(__file__).resolve().parents[1]
SHEEPSHAVER = TOOLS.parent
PROBE_DIR = TOOLS / "guest-mixedmode-probe"
E2E_DIR = SHEEPSHAVER / "e2e"

if str(E2E_DIR) not in sys.path:
    sys.path.insert(0, str(E2E_DIR))

import run_mixedmode_live_922 as mm  # noqa: E402

FORBIDDEN = (
    (re.compile(r"NS_TESTBENCH"), "NS_TESTBENCH"),
    (re.compile(r"emul_?op", re.I), "EmulOp"),
    (re.compile(r"native_?op", re.I), "NativeOp"),
    (re.compile(r"\b0x[fF][eE][0-9a-fA-F]{2}\b"), "16-bit 0xFExx EmulOp opcode"),
    (re.compile(r"testbench_(report|io)"), "SheepStation testbench header"),
    (re.compile(r"gt_host_guard|guest_tools_common|guest-tools-launcher"), "Guest Tools header"),
    (re.compile(r"\b0x286[04]\b|'SHST'|'Baah'|XLM_"), "SheepStation low-memory signature"),
    (re.compile(r"\bsheepshaver\b|\bNS_[A-Z_]+\b"), "emulator-only symbol"),
)


def _clean_journal() -> dict[str, str]:
    caller_r2 = 0x0E123450
    caller_r1 = 0x0EFF8800
    callee_r1 = 0x0EFF8780
    synth_arg0 = 0x0E125010
    mut_arg0 = 0x0E125020
    real_ret = mm.expected_result(mm.ARG0, mm.ARG1, caller_r2)
    synth_ret = mm.expected_result(synth_arg0, mm.ARG1, mm.SYNTHETIC_TOC)
    mut_ret = mm.expected_result(mut_arg0, mm.ARG1, mm.MUTATED_TOC)
    mut_base = mm.expected_result(mut_arg0, mm.ARG1, mm.SYNTHETIC_TOC)
    swap_ret = mm.expected_result(mm.ARG1, mm.ARG0, caller_r2)
    return {
        "schema": mm.PROBE_SCHEMA,
        "probe_id": mm.PROBE_ID,
        "probe_status": "complete",
        "ticks_start": "1000",
        "gestalt_machine": "406",
        "os_version": "0x0922",
        "rom_version": "0x077d",
        "vm_state": "on",
        "caller_r2_before": f"0x{caller_r2:08x}",
        "caller_r1_before": f"0x{caller_r1:08x}",
        "real_rd.alloc_ok": "1",
        "real_rd.expected_toc": f"0x{caller_r2:08x}",
        "real_rd.callee_r2": f"0x{caller_r2:08x}",
        "real_rd.arg0": f"0x{mm.ARG0:08x}",
        "real_rd.arg1": f"0x{mm.ARG1:08x}",
        "real_rd.callee_r1": f"0x{callee_r1:08x}",
        "real_rd.retval": f"0x{real_ret:08x}",
        "real_rd.expected_retval": f"0x{real_ret:08x}",
        "real_rd.caller_r2_after": f"0x{caller_r2:08x}",
        "real_rd.caller_r1_after": f"0x{caller_r1:08x}",
        "real_rd.ok": "1",
        "synth_rd.rd_trap": f"0x{mm.MIXED_MODE_TRAP:04x}",
        "synth_rd.rd_version": str(mm.RD_VERSION),
        "synth_rd.rd_isa": str(mm.POWERPC_ISA),
        "synth_rd.rd_proc_info": f"0x{mm.TWO_ARG_C_PROC_INFO:08x}",
        "synth_rd.rd_proc_desc_matches_tv": "1",
        "synth_rd.alloc_ok": "1",
        "synth_rd.expected_toc": f"0x{mm.SYNTHETIC_TOC:08x}",
        "synth_rd.callee_r2": f"0x{mm.SYNTHETIC_TOC:08x}",
        "synth_rd.arg0": f"0x{synth_arg0:08x}",
        "synth_rd.expected_arg0": f"0x{synth_arg0:08x}",
        "synth_rd.arg1": f"0x{mm.ARG1:08x}",
        "synth_rd.expected_arg1": f"0x{mm.ARG1:08x}",
        "synth_rd.callee_r1": f"0x{callee_r1:08x}",
        "synth_rd.retval": f"0x{synth_ret:08x}",
        "synth_rd.expected_retval": f"0x{synth_ret:08x}",
        "synth_rd.caller_r2_after": f"0x{caller_r2:08x}",
        "synth_rd.caller_r1_after": f"0x{caller_r1:08x}",
        "synth_rd.ok": "1",
        "neg_toc.baseline_retval": f"0x{mut_base:08x}",
        "neg_toc.expected_mut_retval": f"0x{mut_ret:08x}",
        "neg_toc.mutated_toc": f"0x{mm.MUTATED_TOC:08x}",
        "neg_toc.callee_r2": f"0x{mm.MUTATED_TOC:08x}",
        "neg_toc.arg0": f"0x{mut_arg0:08x}",
        "neg_toc.expected_arg0": f"0x{mut_arg0:08x}",
        "neg_toc.arg1": f"0x{mm.ARG1:08x}",
        "neg_toc.retval": f"0x{mut_ret:08x}",
        "neg_toc.caller_r2_after": f"0x{caller_r2:08x}",
        "neg_toc.caller_r1_after": f"0x{caller_r1:08x}",
        "neg_toc.killed": "1",
        "neg_swap.expected_swap_retval": f"0x{swap_ret:08x}",
        "neg_swap.callee_r2": f"0x{caller_r2:08x}",
        "neg_swap.arg0": f"0x{mm.ARG1:08x}",
        "neg_swap.arg1": f"0x{mm.ARG0:08x}",
        "neg_swap.retval": f"0x{swap_ret:08x}",
        "neg_swap.baseline_retval": f"0x{real_ret:08x}",
        "neg_swap.caller_r2_after": f"0x{caller_r2:08x}",
        "neg_swap.caller_r1_after": f"0x{caller_r1:08x}",
        "neg_swap.killed": "1",
        "ticks_end": "1002",
        "mixedmode_contract": "pass",
    }


def _audit_source(text: str) -> list[str]:
    return [label for rx, label in FORBIDDEN if rx.search(text)]


class ProbeCleanRoomAudit(unittest.TestCase):
    def test_probe_sources_have_no_emulator_traps(self):
        files = sorted(p for p in PROBE_DIR.iterdir() if p.suffix in (".c", ".h", ".r", ".txt"))
        self.assertTrue(any(p.name == "mixedmode_live_probe.c" for p in files), files)
        for path in files:
            with self.subTest(path=path.name):
                self.assertEqual(_audit_source(path.read_text()), [], path)

    def test_audit_catches_planted_traps(self):
        for token in (
            '#include "testbench_io.h"',
            "static uint16_t stub = 0xfe67;",
            "uint32_t sig = *(uint32_t *)0x2860;",
            "NS_TESTBENCH",
        ):
            with self.subTest(token=token):
                self.assertNotEqual(_audit_source(token), [])

    def test_probe_constants_match_verifier(self):
        src = (PROBE_DIR / "mixedmode_live_probe.c").read_text()
        self.assertIn(f'#define PROBE_SCHEMA "{mm.PROBE_SCHEMA}"', src)
        self.assertIn(f'#define PROBE_ID "{mm.PROBE_ID}"', src)
        self.assertIn(f"kTwoArgCProcInfo = 0x{mm.TWO_ARG_C_PROC_INFO:08X}u", src)
        self.assertIn(f"kArg0 = 0x{mm.ARG0:08X}u", src)
        self.assertIn(f"kArg1 = 0x{mm.ARG1:08X}u", src)
        self.assertIn(f"kSyntheticToc = 0x{mm.SYNTHETIC_TOC:08X}u", src)
        self.assertIn(f"kMutatedToc = 0x{mm.MUTATED_TOC:08X}u", src)


class JournalAndMutantKillContracts(unittest.TestCase):
    def test_clean_journal_round_trips_and_passes(self):
        fields = _clean_journal()
        text = "probe_status=started\n" + "\n".join(f"{k}={v}" for k, v in fields.items()) + "\n"
        parsed = mm.parse_journal(text)
        summary = mm.verify_journal(parsed)
        self.assertEqual(summary["os_version"], "0x0922")
        self.assertEqual(summary["synth_callee_r2"], "0xcafebabe")
        self.assertTrue(summary["neg_toc_killed"])
        self.assertTrue(summary["neg_swap_killed"])

    def test_independent_host_mutant_kills(self):
        killed = mm.run_host_mutant_kills(_clean_journal())
        self.assertEqual(
            killed,
            [
                "r2_mutated_to_caller_toc",
                "r2_mutated_to_zero",
                "arg_order_swapped_real",
                "arg_order_swapped_synth",
                "caller_r2_clobbered",
                "caller_r1_clobbered",
            ],
        )

    def test_verifier_rejects_independent_contract_mutations(self):
        base = _clean_journal()
        bad_cases = (
            ("r2_expected_override", {}, {"expected_synth_toc": mm.SYNTHETIC_TOC ^ 1}),
            ("arg_order_expected_override", {}, {"expected_real_args": (mm.ARG1, mm.ARG0)}),
            ("synth_retval_wrong", {"synth_rd.retval": "0xdeadbeef"}, {}),
            ("real_retval_wrong", {"real_rd.retval": "0xdeadbeef"}, {}),
            ("rd_trap_wrong", {"synth_rd.rd_trap": "0x4e71"}, {}),
            ("rd_proc_desc_mismatch", {"synth_rd.rd_proc_desc_matches_tv": "0"}, {}),
            ("callee_r1_above_caller", {"synth_rd.callee_r1": f"0x{(int(base['caller_r1_before'], 16) + 16):08x}"}, {}),
            ("callee_r1_misaligned", {"synth_rd.callee_r1": f"0x{(int(base['caller_r1_before'], 16) - 4):08x}"}, {}),
            ("neg_toc_not_killed", {"neg_toc.killed": "0"}, {}),
            ("neg_toc_same_as_baseline", {"neg_toc.callee_r2": f"0x{mm.SYNTHETIC_TOC:08x}"}, {}),
            ("neg_swap_not_killed", {"neg_swap.killed": "0"}, {}),
            ("neg_swap_unswapped_args", {"neg_swap.arg0": f"0x{mm.ARG0:08x}", "neg_swap.arg1": f"0x{mm.ARG1:08x}"}, {}),
            ("wrong_os_version", {"os_version": "0x0901"}, {}),
            ("incomplete_status", {"probe_status": "started"}, {}),
        )
        for name, patch, kwargs in bad_cases:
            with self.subTest(mutant=name):
                mutated = dict(base)
                mutated.update(patch)
                with self.assertRaises(AssertionError):
                    mm.verify_journal(mutated, **kwargs)


class LiveRunnerContracts(unittest.TestCase):
    def test_runner_pins_profile_rtc_and_never_skips_host_lock(self):
        self.assertEqual(mm.PROFILE, "newworld-native-product-v0228")
        self.assertEqual(mm.RTC_EPOCH, "3879103029")
        env = mm.launch_env()
        self.assertEqual(env["NS_RTC_EPOCH"], "3879103029")
        self.assertEqual(env["NS_M18_GUEST_VM_OFF"], "0")
        self.assertEqual(env["NS_UI_AUTH"], "1")
        self.assertNotIn("NS_GATES_SKIP_HOST_LOCK", env)

    def test_probe_title_regex_matches_done_and_fail_only(self):
        line = "[APP] frontApp='MixedModeLiveProbe' modal=0 win=0x1234 title='{}' ticks=42"
        self.assertEqual(mm.PROBE_TITLE_RE.search(line.format("MixedMode Done")).group(1), "MixedMode Done")
        self.assertEqual(mm.PROBE_TITLE_RE.search(line.format("MixedMode Fail")).group(1), "MixedMode Fail")
        self.assertIsNone(mm.PROBE_TITLE_RE.search(line.format("Untitled")))


if __name__ == "__main__":
    unittest.main()
