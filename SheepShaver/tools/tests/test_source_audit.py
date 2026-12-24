import unittest

from source_audit import SourceAuditCase, SourceText


class SourceAuditContractCase(SourceAuditCase):
    def test_positional_searches_fail_explicitly_after_slicing(self):
        source = SourceText("prefix\nstatic void owner() {}\nsuffix\n")
        body = source[source.index("static void"):]
        with self.assertRaisesRegex(AssertionError, "could not find code under test"):
            body.index("renamed_owner")
        with self.assertRaisesRegex(AssertionError, "could not find code under test"):
            body.rindex("renamed_owner")

    def test_membership_count_and_regex_fail_explicitly(self):
        source = SourceText("static void owner() {}\n")
        for assertion in (
            lambda: self.assertIn("renamed_owner", source),
            lambda: self.assertSourceCount(source, "renamed_owner", 1),
            lambda: self.requireRegex(r"renamed_owner\(\)", source),
        ):
            with self.subTest(assertion=assertion):
                with self.assertRaisesRegex(AssertionError, "could not find code under test"):
                    assertion()

    def test_duplicate_subject_reports_a_count_mismatch_not_an_absence(self):
        source = SourceText("owner(); owner();")
        with self.assertRaisesRegex(AssertionError, "occurrence mismatch"):
            self.assertSourceCount(source, "owner();", 1)


if __name__ == "__main__":
    unittest.main()
