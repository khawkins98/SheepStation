#!/usr/bin/env python3
"""Pin the default-off legacy-vs-indexed invalidation identity audit."""

from pathlib import Path
import unittest


SOURCE = Path(__file__).resolve().parents[1] / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp"


class JitInvalidationShadowCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = SOURCE.read_text()

    def test_shadow_is_default_off_and_mode2_only(self):
        self.assertIn('getenv("NS_JIT_INVALIDATION_SHADOW_AUDIT")', self.source)
        self.assertIn("if (shadow_audit && (!indexed || !block_indexed))", self.source)
        self.assertIn("NS_JIT_INVALIDATION_INDEXED=2", self.source)

    def test_shadow_records_the_production_walk_not_a_second_indexed_copy(self):
        shadow = self.source.index("/* Default-off equivalence audit:")
        revert = self.source.index("auto revert_site =", shadow)
        compare = self.source.index("if (shadow_audit) {", revert + 1)
        pre_mutation = self.source[shadow:revert]
        production_and_compare = self.source[revert:compare + 12000]
        self.assertIn("block_expected", pre_mutation)
        self.assertIn("chain_expected", pre_mutation)
        self.assertNotIn("candidate_words", pre_mutation)
        self.assertIn("chain_actual[index] = shadow_epoch", production_and_compare)
        self.assertIn("block_actual[index] = shadow_epoch", production_and_compare)
        self.assertIn("expected != actual", production_and_compare)

    def test_shadow_failure_does_not_crash_the_diagnosed_run(self):
        shadow = self.source.index("/* Default-off equivalence audit:")
        body = self.source[shadow:self.source.index("if (flush_profile", shadow)]
        self.assertNotIn("abort();", body)
        self.assertIn("summary=FAIL", self.source)
        self.assertIn("duplicate-live-pc", body)

    def test_shadow_has_positive_exit_summary(self):
        self.assertIn("[JIT-INVALIDATION-SHADOW] summary=PASS", self.source)
        self.assertIn("[JIT-INVALIDATION-SHADOW] summary=INCONCLUSIVE calls=0", self.source)
        self.assertIn("atexit(jit_invalidation_shadow_dump);", self.source)


if __name__ == "__main__":
    unittest.main()
