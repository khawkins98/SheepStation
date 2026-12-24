#!/usr/bin/env python3
"""Focused truth guards for ss-trajdiff fixed-cell store predicates."""

import importlib.util
import pathlib
import tempfile
import unittest


TOOLS = pathlib.Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("ss_trajdiff", TOOLS / "diagnostics/ss-trajdiff.py")
TD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(TD)


class FakeStore:
    def __init__(self, seq, value, sz=2):
        self.seq = seq
        self.value = value
        self.sz = sz
        self.writer_pc_ss = "0x10123456"


class FakeDB:
    def __init__(self, stores):
        self._stores = stores

    def coverage_verdict(self, _addr):
        return "captured"

    def stores_to(self, _addr):
        return self._stores


def landmark():
    return {
        "name": "bootdrive-wdrefnum",
        "kind": "S",
        "heavy": {"store": 0x210, "watch": "210"},
        "qemu": {"store": 0x210},
        "store_predicate": {"width": 2, "mask": 0xffff, "value": 0x8023},
    }


class StorePredicateTests(unittest.TestCase):
    def test_big_endian_watch_word_and_halfword_store_normalize_identically(self):
        p = (2, 0xffff, 0x8023)
        self.assertTrue(TD._store_value_matches(0x8023ffff, 4, p))
        self.assertTrue(TD._store_value_matches(0x8023, 2, p))
        self.assertFalse(TD._store_value_matches(0x0008ffff, 4, p))
        self.assertFalse(TD._store_value_matches(0x0008, 2, p))

    def test_oracle_chooses_first_qualifying_store_not_first_raw_store(self):
        verdict, detail = TD.oracle_verdict(
            landmark(), FakeDB([FakeStore(7, 0x0008), FakeStore(11, 0x8023)]))
        self.assertEqual(TD.REACHED, verdict)
        self.assertEqual(11, detail["oracle_seq"])

    def test_oracle_no_qualifying_store_is_unmeasured(self):
        verdict, detail = TD.oracle_verdict(landmark(), FakeDB([FakeStore(7, 0x0008)]))
        self.assertEqual(TD.UNMEASURED, verdict)
        self.assertIn("no oracle store matched", detail["reason"])

    def test_oracle_requires_predicate_even_with_width_mask_overlap(self):
        lm = landmark()
        lm["store_predicate"] = {"width": 1, "mask": 0xf0, "value": 0x80}
        verdict, _detail = TD.oracle_verdict(
            lm, FakeDB([FakeStore(7, 0x7f, sz=1), FakeStore(8, 0x180, sz=2)]))
        self.assertEqual(TD.UNMEASURED, verdict)

    def test_heavy_chooses_first_qualifying_watch_event(self):
        with tempfile.TemporaryDirectory() as td:
            path = pathlib.Path(td) / "boot.log"
            path.write_text(
                "[WATCH] pc=50000000 addr=00000210 value=0008ffff (was ffffffff)\n"
                "[WATCH] pc=50000004 addr=00000210 value=8023ffff (was 0008ffff)\n")
            (path.parent / "launch").write_text("env=NS_JIT_WATCH_ADDR=210\n")
            verdict, detail = TD.heavy_store_verdict(landmark(), [TD.HeavyBoot(str(path))])
        self.assertEqual(TD.REACHED, verdict)
        self.assertEqual(1, detail["heavy_seq"])

    def test_heavy_no_qualifying_event_is_true_negative_when_exact_watch_is_live(self):
        with tempfile.TemporaryDirectory() as td:
            path = pathlib.Path(td) / "boot.log"
            path.write_text(
                "[WATCH] pc=50000000 addr=00000210 value=0008ffff (was ffffffff)\n")
            (path.parent / "launch").write_text("env=NS_JIT_WATCH_ADDR=210\n")
            verdict, detail = TD.heavy_store_verdict(landmark(), [TD.HeavyBoot(str(path))])
        self.assertEqual(TD.TRUE_NEG, verdict)
        self.assertEqual(1, detail["writes"])

    def _heavy_verdict(self, log, env=""):
        with tempfile.TemporaryDirectory() as td:
            path = pathlib.Path(td) / "boot.log"
            path.write_text(log)
            (path.parent / "launch").write_text("env=" + env + "\n")
            return TD.heavy_store_verdict(landmark(), [TD.HeavyBoot(str(path))])

    def test_heavy_predicate_miss_without_exact_arm_is_unmeasured(self):
        verdict, _detail = self._heavy_verdict(
            "[WATCH] pc=50000000 addr=00000210 value=0008ffff (was ffffffff)\n")
        self.assertEqual(TD.UNMEASURED, verdict)

    def test_heavy_armed_without_writes_is_unmeasured(self):
        verdict, _detail = self._heavy_verdict("", "NS_JIT_WATCH_ADDR=210")
        self.assertEqual(TD.UNMEASURED, verdict)

    def test_heavy_wrong_address_write_does_not_supply_liveness(self):
        verdict, _detail = self._heavy_verdict(
            "[WATCH] pc=50000000 addr=00000214 value=0008ffff (was ffffffff)\n",
            "NS_JIT_WATCH_ADDR=210,214")
        self.assertEqual(TD.UNMEASURED, verdict)

    def test_heavy_does_not_transfer_store_address_when_watch_is_distinct(self):
        lm = landmark()
        lm["heavy"]["watch"] = 0x214
        with tempfile.TemporaryDirectory() as td:
            path = pathlib.Path(td) / "boot.log"
            path.write_text(
                "[WATCH] pc=50000000 addr=00000210 value=8023ffff (was ffffffff)\n")
            (path.parent / "launch").write_text("env=NS_JIT_WATCH_ADDR=210,214\n")
            verdict, _detail = TD.heavy_store_verdict(lm, [TD.HeavyBoot(str(path))])
        self.assertEqual(TD.UNMEASURED, verdict)

    def test_heavy_arm_and_liveness_must_be_in_same_boot(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            armed = root / "armed" / "boot.log"
            armed.parent.mkdir()
            armed.write_text("")
            (armed.parent / "launch").write_text("env=NS_JIT_WATCH_ADDR=210\n")
            live = root / "live" / "boot.log"
            live.parent.mkdir()
            live.write_text(
                "[WATCH] pc=50000000 addr=00000210 value=0008ffff (was ffffffff)\n")
            (live.parent / "launch").write_text("env=\n")
            verdict, _detail = TD.heavy_store_verdict(
                landmark(), [TD.HeavyBoot(str(armed)), TD.HeavyBoot(str(live))])
        self.assertEqual(TD.UNMEASURED, verdict)

    def test_quoted_store_address_is_the_exact_watch_when_watch_is_omitted(self):
        lm = landmark()
        lm["heavy"] = {"store": "210"}
        with tempfile.TemporaryDirectory() as td:
            path = pathlib.Path(td) / "boot.log"
            path.write_text(
                "[WATCH] pc=50000000 addr=00000210 value=0008ffff (was ffffffff)\n")
            (path.parent / "launch").write_text("env=NS_JIT_WATCH_ADDR=210\n")
            verdict, _detail = TD.heavy_store_verdict(lm, [TD.HeavyBoot(str(path))])
        self.assertEqual(TD.TRUE_NEG, verdict)

    def test_width_mask_and_value_select_only_fixed_big_endian_cell(self):
        p = (1, 0xf0, 0x80)
        self.assertTrue(TD._store_value_matches(0x8fffffff, 4, p))
        self.assertTrue(TD._store_value_matches(0x8a, 1, p))
        self.assertFalse(TD._store_value_matches(0x7fffffff, 4, p))
        self.assertFalse(TD._store_value_matches(0x0180, 2, p))

    def test_lint_requires_complete_bounded_predicate(self):
        lm = landmark()
        del lm["store_predicate"]["mask"]
        self.assertTrue(any("explicit mask" in e for e in TD.lint_manifest({"landmarks": [lm]})))
        lm = landmark()
        lm["store_predicate"]["width"] = 3
        self.assertTrue(any("width must be" in e for e in TD.lint_manifest({"landmarks": [lm]})))

    def test_lint_rejects_store_predicate_on_non_store_landmark(self):
        lm = landmark()
        lm["kind"] = "L"
        self.assertTrue(any("only for kind S" in e
                            for e in TD.lint_manifest({"landmarks": [lm]})))


if __name__ == "__main__":
    unittest.main()
