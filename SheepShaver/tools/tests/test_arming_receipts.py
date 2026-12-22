#!/usr/bin/env python3
"""Offline owner-emission contracts: compile a real Arming owner, never a guest."""
import importlib.util
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

import test_slot_verdict_retention as slot_fixture

TOOLS = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("arming_receipts", TOOLS / "diagnostics/ss-arming-receipts.py")
receipts = importlib.util.module_from_spec(spec)
spec.loader.exec_module(receipts)


class ReceiptParsing(unittest.TestCase):
    def test_required_owner_not_other_owner(self):
        self.assertTrue(receipts.validate("[ARM] OTHER ARMED (precondition: yes)", ["NEEDED"]))

    def test_states_and_truncation_cannot_satisfy_armed(self):
        for state in ("NOT-REQUESTED", "UNARMABLE: reason", "NO RECEIPT", "ARMED", "ARMED (precondition: yes"):
            with self.subTest(state=state):
                self.assertTrue(receipts.validate(f"[ARM] NEEDED {state}", ["NEEDED"]))

    def test_conflicting_snapshots_reject_in_both_orders(self):
        armed = "[ARM] NEEDED ARMED (precondition: mapped)"
        refused = "[ARM] NEEDED UNARMABLE: revoked"
        for lines in ((armed, refused), (refused, armed)):
            self.assertTrue(receipts.validate("\n".join(lines), ["NEEDED"]))
        self.assertFalse(receipts.validate("\n".join((armed, armed)), ["NEEDED"]))

    def test_empty_and_invalid_requirements_reject(self):
        for names in ([], [""], ["two names"], ["bad\nname"]):
            self.assertTrue(receipts.validate("", names))


class OwnerIntegration(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.build.cleanup)
        root = Path(cls.build.name)
        source = root / "owner.cpp"
        source.write_text(r'''
#include "ns_instrument_guard.h"
#include <cstdlib>
#include <cstdio>
#include <cstring>
// Process lifetime and callback registration independent of the unused lane.
static ns_instrument::Arming &owner() {
    static ns_instrument::Arming a("NS_RECEIPT_FIXTURE", "fixture initialized");
    return a;
}
static void receipt() { owner().emit(stdout); }
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[argc-1] : "unused";
    puts("PowerPC CPU emulator by native-owner-fixture");
    puts("[READY] fixture main reached");
    if (!strcmp(mode, "lazy")) return 0; // owner never constructed
    owner().request(true);
    if (!strcmp(mode, "refused")) owner().refuse("precondition missing");
    else if (!strcmp(mode, "not-requested")) owner().request(false);
    else if (strcmp(mode, "unresolved")) owner().arm();
    if (strcmp(mode, "no-callback")) std::atexit(receipt);
    // Explicit abnormal shutdown bypasses the owner's callback.
    if (!strcmp(mode, "bypass")) { fflush(stdout); std::_Exit(0); }
    // No measured-lane call occurs in ANY mode; arming is not a hit witness.
    return !strcmp(mode, "child-failure") ? 9 : 0;
}
''')
        cls.binary = root / "owner"
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        if not shutil.which(cxx[0]):
            raise RuntimeError("C++ compiler required for receipt integration control")
        subprocess.run([*cxx, "-std=c++11", "-I", str(TOOLS.parent / "src/include"),
                        str(source), "-o", str(cls.binary)], check=True,
                       capture_output=True, text=True, timeout=120)

    def _emulator(self, root, body):
        return self.binary

    def run_owner(self, mode, required=True, markers=True):
        with tempfile.TemporaryDirectory() as tmp:
            args = ["--expect", "[READY] fixture main reached"] if markers else []
            if required:
                args += ["--require-arming", "NS_RECEIPT_FIXTURE"]
            args += ["--", mode]
            result, run = slot_fixture.VerdictRetentionCase._run(self, Path(tmp), args=args)
            return result, (run / "boot.log").read_text(), (run / "verdict").read_text()

    def test_armed_but_unused_owner_visibly_reported(self):
        result, log, verdict = self.run_owner("unused")
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertIn("[ARM] NS_RECEIPT_FIXTURE ARMED (precondition: fixture initialized)", log)
        self.assertIn("ARMING-RECEIPTS: PASS", verdict)
        self.assertIn("require_arming=NS_RECEIPT_FIXTURE", verdict)

    def test_missing_or_unusable_owner_blocks_otherwise_passing_run(self):
        for mode in ("lazy", "no-callback", "bypass", "refused", "not-requested", "unresolved"):
            with self.subTest(mode=mode):
                result, log, verdict = self.run_owner(mode)
                self.assertIn("[READY] fixture main reached", log)
                self.assertEqual(result.returncode, 3, result.stderr + result.stdout)
                self.assertIn("verdict=FAIL", verdict)
                self.assertIn("ARMING-RECEIPT-FAIL", verdict)

    def test_receipts_alone_preserve_failed_child_status(self):
        result, log, verdict = self.run_owner("child-failure", markers=False)
        self.assertEqual(result.returncode, 9)
        self.assertIn("ARMING-RECEIPTS: PASS", verdict)
        self.assertIn("verdict=NONE", verdict)

    def test_profile_requirement_blocks_marker_success(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            profile = root / "receipt.profile"
            profile.write_text("REQUIRE_ARMING=NS_RECEIPT_FIXTURE\nEXPECT=[READY] fixture main reached\n")
            result, run = slot_fixture.VerdictRetentionCase._run(
                self, root, args=["--profile", str(profile), "--", "lazy"])
            self.assertEqual(result.returncode, 3, result.stdout + result.stderr)
            self.assertIn("require_arming=NS_RECEIPT_FIXTURE", (run / "verdict").read_text())

    def test_empty_cli_requirement_rejected_before_launch(self):
        result = subprocess.run([str(TOOLS / "core/ss-slot-boot.sh"), "--require-arming", ""],
                                capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 2)
        self.assertIn("needs instrument names", result.stderr)
        self.assertNotIn("SLOT=", result.stdout)

    def test_gate_is_opt_in_not_global_coverage(self):
        result, log, verdict = self.run_owner("lazy", required=False)
        self.assertEqual(result.returncode, 0)
        self.assertNotIn("[ARM]", log)
        self.assertIn("verdict=PASS", verdict)


if __name__ == "__main__":
    unittest.main()
