#!/usr/bin/env python3
"""Behavioural gate for the #1256 instrument-liveness verdicts.

Run: python3 SheepShaver/tools/test_instrument_liveness_verdicts.py
     (or `make test-instrument-liveness` from SheepShaver/)

WHAT THIS PINS
--------------
#1256 made three block-entry instruments -- NS_M18_REACH, NS_M18_TRACE_68K and
NS_PROBE_PC -- say out loud when their own host lane never ran, instead of
emitting total silence that a reader scores as a healthy zero.  That fix was
proved ONCE, BY HAND.  A fix for "instruments that go silent" with no test that
they still speak decays into exactly the defect it was built to remove: the
repo's most expensive recurring failure is a check that exists but never runs.

WHY IT IS A REAL BEHAVIOURAL TEST, NOT A SOURCE-SHAPE ASSERTION
---------------------------------------------------------------
This file runs the real emulator binary and reads its real stderr.  It does NOT
`.read_text()` ppc-cpu.cpp and grep for a format string -- that family of test
passes regardless of what the code does, survives deleting the branch that
prints the line, and fails on a harmless reformat.  Every assertion below is
keyed on output that only a working code path can produce.

THE VEHICLE
-----------
`NS_TEST_HEX` + `NS_TEST_JIT=0`: the interpreter opcode harness.  It enters
powerpc_cpu::execute() (so the depth-1 eager-arm bank runs and the instruments
arm) but never dispatches a JIT block (so the block-entry observer bank that
HOSTS all three instruments provably never executes).  That is precisely the
dead-lane condition, it needs no ROM, no disk, no GUI, and it costs ~30ms per
run.  Exit status is 0 and the whole file runs in well under a second.

THE SECOND VEHICLE (#1317)
--------------------------
`NS_TEST_HEX` + `NS_TEST_JIT=1`: the same harness driving the aarch64 JIT.  It
does NOT enter powerpc_cpu::execute() at all on its success path -- it compiles
each block itself and calls the entry thunk -- so the depth-1 eager-arm bank was
also unreachable and all three instruments went totally silent there, armed or
not.  That is the pre-#1256 defect surviving in the *differential* lane.  The
fix arms them from the harness instead; the verdict they then print is still
read from their own in-lane counters, so it is VOID here because the observer
bank genuinely is not on this path.  Cases 4 and 5 pin both halves.

MUTATION-PROVEN (2026-09-11).  Deleting the `[T68K] VOID` branch body in
t68k_dump() made test_dead_lane_prints_void_for_all_three FAIL with
"[T68K] VOID ... missing"; restoring it made it pass.  A test that has never
failed is not known to test anything.
"""

import os
import re
import subprocess
import sys
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
SHEEPSHAVER_DIR = TOOLS_DIR.parent
BIN = SHEEPSHAVER_DIR / "src" / "Unix" / "SheepShaver"

# One instruction (li r3,2) is enough: the harness only has to enter execute().
VECTOR = "38600002"

# Every tag the three instruments can print.  The gate-OFF case asserts that NONE
# of these appears, which is the inertness guarantee: an unset variable must cost
# the log exactly nothing.  Anchored at line start so a mention inside another
# instrument's prose cannot green or red this by accident.
# [HARNESS] is the #1317 stated-reason banner, printed by the NS_TEST_JIT=1 lane
# only when one of the three is armed; it belongs to the same silence contract.
INSTRUMENT_LINE_RE = re.compile(r"^\[(REACH|T68K[^\]]*|PROBE|PROBE-SUM|HARNESS)\]")

# All NS_* knobs are stripped from the child environment.  Without this, an agent
# or CI job that happens to export NS_M18_REACH would silently change what the
# "gate-OFF" case measures -- the harness manufacturing the wall it reports.
def run_emulator(jit="0", **extra_env):
    if not BIN.exists():
        raise AssertionError(
            "%s is missing. This is a BEHAVIOURAL test: it must run the real "
            "binary, so a missing binary is a FAILURE, not a skip -- a skip here "
            "would reproduce the exact defect #1256 fixed (a check that is silent "
            "and reads as green). Run `make build-ss` from SheepShaver/." % BIN)
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env["NS_TEST_HEX"] = VECTOR
    env["NS_TEST_JIT"] = jit
    env.update(extra_env)
    proc = subprocess.run([str(BIN)], env=env, capture_output=True,
                          text=True, timeout=180, cwd=str(SHEEPSHAVER_DIR))
    return proc.stdout + proc.stderr


class InstrumentLivenessVerdicts(unittest.TestCase):

    def assert_contains(self, haystack, needle, what):
        if needle not in haystack:
            self.fail(
                "%s missing.\nExpected the substring:\n  %s\nin the output of the "
                "dead-lane run. Its absence means a run whose observer lane never "
                "executed is once again indistinguishable from a healthy zero -- "
                "the #1256 defect. Full output:\n%s" % (what, needle, haystack))

    # ---- CASE 1: dead lane + armed -> an explicit VOID verdict per instrument ----
    def test_dead_lane_prints_void_for_all_three(self):
        out = run_emulator(NS_PROBE_PC="0x50001188",
                           NS_M18_TRACE_68K="1",
                           NS_M18_REACH="0x50001188")

        self.assert_contains(
            out,
            '[PROBE-SUM] VOID: positive control "any NS_PROBE_PC block-entry hook '
            'execution" never fired (lane observations=0)',
            "[PROBE-SUM] VOID verdict")
        self.assert_contains(
            out,
            '[T68K] VOID: positive control "any t68k_trace() call" never fired '
            '(calls=0)',
            "[T68K] VOID verdict")
        self.assert_contains(
            out,
            '[REACH] VOID: positive control "any reach_latch_record() call" never '
            'fired (observations=0)',
            "[REACH] VOID verdict")
        # The per-target row must also refuse to render as a MISS.  The VOID banner
        # alone is not enough: a reader scanning for their own target address reads
        # the row, not the banner, and "MISS" for an unmeasured target is the exact
        # false negative that put 12 rows in the #1307 ledger.
        self.assert_contains(
            out,
            "[REACH] 0x50001188 UNMEASURED (control never fired)",
            "[REACH] per-target UNMEASURED row")

        # Non-vacuity within the case: the instruments must have ARMED. If they had
        # not, "no MISS line" would be trivially true and the assertions above would
        # be testing nothing.
        self.assertIn("[REACH] armed:", out)
        self.assertIn("[T68K] armed:", out)
        self.assertIn("[PROBE] Parsed 1 probe(s) from NS_PROBE_PC", out)
        # ...and must NOT claim a live lane, which is the opposite verdict.
        self.assertNotIn("[PROBE-SUM] LIVENESS:", out)
        self.assertNotIn("[T68K] LIVENESS:", out)
        self.assertNotIn("[REACH] 0x50001188 MISS", out)

    # ---- CASE 2: gate-OFF -> byte-identical silence ----
    def test_gate_off_is_silent(self):
        """With nothing armed, the three instruments must cost the log zero lines.

        This is the inertness guarantee and it is the half most likely to regress:
        the #1256 fix moved three getenv() parses to execute() depth 1, so a future
        edit that prints a receipt unconditionally would pollute every boot log in
        the project. Asserting EMPTY (not 'few') is what makes that impossible to
        merge quietly.
        """
        out = run_emulator()
        offenders = [ln for ln in out.splitlines() if INSTRUMENT_LINE_RE.match(ln)]
        self.assertEqual(
            offenders, [],
            "Gate-OFF is no longer silent. With NS_M18_REACH, NS_M18_TRACE_68K and "
            "NS_PROBE_PC all unset, these instruments must emit nothing at all; "
            "found:\n  " + "\n  ".join(offenders))

    # ---- CASE 3: NS_M18_REACH=0 -> REFUSED, not a silently armed observer bank ----
    def test_reach_zero_is_refused_not_armed(self):
        """`NS_M18_REACH=0` used to parse as "arm target 0x00000000".

        Someone disabling the instrument was in fact arming it -- and with it the
        whole block-observer bank -- then getting a MISS report for an address
        nobody asked about. The refusal has to be LOUD (a stated reason) and it has
        to actually not arm; both halves are asserted.
        """
        out = run_emulator(NS_M18_REACH="0")
        self.assert_contains(
            out,
            "[REACH] REFUSED: NS_M18_REACH=0 is not an off-switch and is not a "
            "target",
            "[REACH] REFUSED line")
        self.assertNotIn("[REACH] armed:", out,
                         "NS_M18_REACH=0 printed REFUSED but armed anyway.")
        self.assertNotIn("[REACH] 0x00000000", out,
                         "NS_M18_REACH=0 still reported on target 0x00000000.")

    # ---- CASE 3b: the documented escape hatch still works ----
    def test_reach_explicit_zero_x_still_arms(self):
        """`0x0` must remain a usable target, or the refusal above is a regression.

        The REFUSED line promises "pass 0x0 to arm 68k PC 0". A promise in an error
        message is a contract; this is the only thing that keeps it true.
        """
        out = run_emulator(NS_M18_REACH="0x0")
        self.assertIn("[REACH] armed: 1 target(s) 0x00000000", out)
        self.assertIn("[REACH] 0x00000000 UNMEASURED (control never fired)", out)
        self.assertNotIn("[REACH] REFUSED", out)

    # ---- CASE 4: the NS_TEST_JIT=1 lane (#1317) -> verdicts, not silence ----
    def test_test_jit_lane_prints_void_for_all_three(self):
        """`NS_TEST_JIT=1` bypasses execute(), so #1256's arm bank never ran there.

        ns_test_run_vector() compiles each block itself and calls the entry thunk
        directly; powerpc_cpu::execute() is never entered on that path, so the
        `execute_depth == 1` bank that #1256 arms these three from never ran. All
        three printed NOTHING -- not even their armed receipts -- which is exactly
        the pre-#1256 defect, surviving in the lane used for interpreter-vs-JIT
        differentials, where a false negative is hardest to notice. #1317.
        """
        out = run_emulator(jit="1",
                           NS_PROBE_PC="0x50001188",
                           NS_M18_TRACE_68K="1",
                           NS_M18_REACH="0x50001188")

        # NON-VACUITY FIRST: prove this run really took the direct-drive JIT path.
        # Without this the case would silently pass on the compile-failure fallback,
        # which DOES reach execute() -- i.e. it would be measuring the lane that was
        # never broken and reporting it as the lane that was.
        self.assert_contains(out, "NS_TEST_JIT: native execution complete",
                             "NS_TEST_JIT direct-drive path receipt")
        self.assertNotIn("NS_TEST_JIT: fallback to interpreter", out)

        self.assert_contains(
            out,
            "[HARNESS] NS_TEST_JIT=1 drives compiled blocks directly and bypasses "
            "powerpc_cpu::execute()",
            "[HARNESS] stated-reason banner")
        self.assert_contains(
            out,
            '[PROBE-SUM] VOID: positive control "any NS_PROBE_PC block-entry hook '
            'execution" never fired (lane observations=0)',
            "[PROBE-SUM] VOID verdict (NS_TEST_JIT=1)")
        self.assert_contains(
            out,
            '[T68K] VOID: positive control "any t68k_trace() call" never fired '
            '(calls=0)',
            "[T68K] VOID verdict (NS_TEST_JIT=1)")
        self.assert_contains(
            out,
            '[REACH] VOID: positive control "any reach_latch_record() call" never '
            'fired (observations=0)',
            "[REACH] VOID verdict (NS_TEST_JIT=1)")
        self.assert_contains(
            out,
            "[REACH] 0x50001188 UNMEASURED (control never fired)",
            "[REACH] per-target UNMEASURED row (NS_TEST_JIT=1)")

        # The armed receipts are the other half: "armed and void" must be legible
        # as different from "never armed".
        self.assertIn("[REACH] armed:", out)
        self.assertIn("[T68K] armed:", out)
        self.assertIn("[PROBE] Parsed 1 probe(s) from NS_PROBE_PC", out)
        # The verdict is read from in-lane counters, so it must not claim liveness
        # for a lane that provably did not run.
        self.assertNotIn("[PROBE-SUM] LIVENESS:", out)
        self.assertNotIn("[T68K] LIVENESS:", out)
        self.assertNotIn("[REACH] 0x50001188 MISS", out)

    # ---- CASE 5: NS_TEST_JIT=1 gate-OFF -> still byte-identical silence ----
    def test_test_jit_lane_gate_off_is_silent(self):
        """The 422-vector `make test-jit` gate runs this lane on every vector.

        If the #1317 arm or its banner printed unconditionally it would pollute
        every one of those logs, so the inertness guarantee is asserted on this
        lane too, not only on the interpreter one.
        """
        out = run_emulator(jit="1")
        offenders = [ln for ln in out.splitlines() if INSTRUMENT_LINE_RE.match(ln)]
        self.assertEqual(
            offenders, [],
            "Gate-OFF is no longer silent under NS_TEST_JIT=1; found:\n  "
            + "\n  ".join(offenders))


if __name__ == "__main__":
    unittest.main(verbosity=2)
