#!/usr/bin/env python3
"""Truth guards for relocation-neutral ss-trajdiff semantic events."""

import importlib.util
import pathlib
import tempfile
import unittest

TOOLS = pathlib.Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("ss_trajdiff", TOOLS / "diagnostics/ss-trajdiff.py")
TD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(TD)

ARM = ("[SEM-LANDMARK-ARM] event_id={event} identity=ptch420:7c20:d5e69250 "
       "base=authenticated postpublish=1 anchor=ptch420-post-selector13 "
       "liveness=1 read_fail=0 close_chain=defer0-acquire-defer1-release-resume783a "
       "closed=1 overflow=0 pc_convention=r24-pc-plus-2\n")


class SemanticTests(unittest.TestCase):
    def _boot(self, text):
        root = tempfile.TemporaryDirectory()
        path = pathlib.Path(root.name) / "boot.log"
        path.write_text(text)
        boot = TD.HeavyBoot(str(path))
        boot._temporary_root = root
        return boot

    def test_reached_and_closed_negative(self):
        hit = self._boot(ARM.format(event="worker-rts-fetch") +
                         "[SEM-LANDMARK] seq=17 event_id=worker-rts-fetch hits=1 first\n")
        verdict, detail = TD.heavy_semantic_verdict(
            {"event_id": "worker-rts-fetch"}, [hit])
        self.assertEqual(TD.REACHED, verdict)
        self.assertEqual(17, detail["heavy_seq"])
        miss = self._boot(ARM.format(event="wrapper-rts-ready"))
        self.assertEqual(TD.TRUE_NEG, TD.heavy_semantic_verdict(
            {"event_id": "wrapper-rts-ready"}, [miss])[0])

    def test_missing_guard_and_unarmed_hit_are_unmeasured(self):
        bad = self._boot(ARM.format(event="wrapper-rts-ready").replace(" overflow=0", " overflow=1"))
        self.assertEqual(TD.UNMEASURED, TD.heavy_semantic_verdict(
            {"event_id": "wrapper-rts-ready"}, [bad])[0])
        unarmed = self._boot("[SEM-LANDMARK] seq=2 event_id=wrapper-rts-ready hits=1 first\n")
        self.assertEqual(TD.UNMEASURED, TD.heavy_semantic_verdict(
            {"event_id": "wrapper-rts-ready"}, [unarmed])[0])
        shutdown_arm = self._boot(
            "[SEM-LANDMARK] seq=2 event_id=wrapper-rts-ready hits=1 first\n" +
            ARM.format(event="wrapper-rts-ready"))
        self.assertEqual(TD.REACHED, TD.heavy_semantic_verdict(
            {"event_id": "wrapper-rts-ready"}, [shutdown_arm])[0])

    def test_positive_survives_overflow_but_negative_does_not(self):
        overflow_arm = ARM.format(event="wrapper-rts-ready").replace(
            "closed=1 overflow=0", "closed=0 overflow=1")
        hit = self._boot(
            "[SEM-LANDMARK] seq=2 event_id=wrapper-rts-ready hits=1 first\n" + overflow_arm)
        self.assertEqual(TD.REACHED, TD.heavy_semantic_verdict(
            {"event_id": "wrapper-rts-ready"}, [hit])[0])
        miss = self._boot(overflow_arm)
        self.assertEqual(TD.UNMEASURED, TD.heavy_semantic_verdict(
            {"event_id": "wrapper-rts-ready"}, [miss])[0])
        malformed = self._boot(ARM.format(event="wrapper-rts-ready").replace(
            "closed=1", "closed=yes"))
        self.assertEqual(TD.UNMEASURED, TD.heavy_semantic_verdict(
            {"event_id": "wrapper-rts-ready"}, [malformed])[0])

    def test_wrong_pc_convention_and_run_local_pc_are_rejected(self):
        bad = self._boot(ARM.format(event="resume-783a").replace(
            "r24-pc-plus-2", "pc-exact"))
        self.assertEqual(TD.UNMEASURED, TD.heavy_semantic_verdict(
            {"event_id": "resume-783a"}, [bad])[0])
        lm = {"name": "outside", "kind": "E", "event_id": "outside",
              "heavy": {"pc": 0x07e13530}, "qemu": {}}
        self.assertTrue(any("fake PC" in e for e in TD.lint_manifest({"landmarks": [lm]})))

    def test_arm_cannot_forge_ata856_admission(self):
        forged = self._boot(ARM.format(event="resume-783a").replace(
            "anchor=ptch420-post-selector13",
            "anchor=post-ata856-ptch420-post-selector13"))
        verdict, detail = TD.heavy_semantic_verdict(
            {"event_id": "resume-783a"}, [forged])
        self.assertEqual(TD.UNMEASURED, verdict)
        self.assertIn("anchor", detail["reason"])

    def test_any_read_failure_invalidates_semantic_admission(self):
        failed = self._boot(ARM.format(event="resume-783a").replace(
            "read_fail=0", "read_fail=1") +
            "[SEM-LANDMARK] seq=4 event_id=resume-783a hits=1 first\n")
        verdict, detail = TD.heavy_semantic_verdict(
            {"event_id": "resume-783a"}, [failed])
        self.assertEqual(TD.UNMEASURED, verdict)
        self.assertIn("read_fail", detail["reason"])

    def test_lint_rejects_empty_or_duplicate_event_ladder(self):
        self.assertTrue(any("no landmarks" in e for e in TD.lint_manifest({"landmarks": []})))
        lm = {"name": "one", "kind": "E", "event_id": "same"}
        lm2 = {"name": "two", "kind": "E", "event_id": "same"}
        self.assertTrue(any("duplicate semantic event_id" in e
                            for e in TD.lint_manifest({"landmarks": [lm, lm2]})))

    def test_fold_round_trip_and_ordered_divergence(self):
        with tempfile.TemporaryDirectory() as root:
            root = pathlib.Path(root)
            qemu = root / "qemu.log"
            qemu.write_text(
                ARM.format(event="selector12-helper-result") +
                ARM.format(event="wrapper-rts-ready") +
                "[SEM-LANDMARK] seq=10 event_id=selector12-helper-result hits=1 first\n"
                "[SEM-LANDMARK] seq=11 event_id=wrapper-rts-ready hits=1 first\n")
            folded = root / "oracle.jsonl"
            TD.fold_oracle_landmarks([str(qemu)], str(folded))
            oracle = TD.OracleTraj(str(folded))
            heavy = self._boot(ARM.format(event="selector12-helper-result") +
                               ARM.format(event="wrapper-rts-ready") +
                               "[SEM-LANDMARK] seq=20 event_id=selector12-helper-result hits=1 first\n")
            mani = {"manifest": "test", "landmarks": [
                {"name": "helper", "kind": "E", "event_id": "selector12-helper-result",
                 "expect_order_after": None},
                {"name": "wrapper", "kind": "E", "event_id": "wrapper-rts-ready",
                 "expect_order_after": "helper"},
            ]}
            result = TD.analyze(mani, [heavy], None, oracle)
            self.assertEqual("DIVERGED", result["verdict"])
            self.assertEqual("wrapper", result["first_divergence"]["name"])

    def test_oracle_jsonl_reached_cannot_self_arm(self):
        with tempfile.TemporaryDirectory() as root:
            path = pathlib.Path(root) / "forged.jsonl"
            path.write_text('{"event_id":"wrapper-rts-ready","first_seq":7,"hits":1}\n')
            oracle = TD.OracleTraj(str(path))
            verdict, detail = oracle.semantic_verdict("wrapper-rts-ready")
            self.assertEqual(TD.UNMEASURED, verdict)
            self.assertIn("lacks independently valid", detail["reason"])

    def test_fold_does_not_cross_authenticate_two_logs(self):
        with tempfile.TemporaryDirectory() as root:
            root = pathlib.Path(root)
            armed = root / "armed.log"
            hit = root / "hit.log"
            armed.write_text(ARM.format(event="wrapper-rts-ready"))
            hit.write_text(
                "[SEM-LANDMARK] seq=9 event_id=wrapper-rts-ready hits=1 first\n")
            folded = root / "oracle.jsonl"
            TD.fold_oracle_landmarks([str(armed), str(hit)], str(folded))
            verdict, detail = TD.OracleTraj(str(folded)).semantic_verdict(
                "wrapper-rts-ready")
            self.assertEqual(TD.UNMEASURED, verdict)
            self.assertIn("same input log", detail["reason"])


if __name__ == "__main__":
    unittest.main()
