#!/usr/bin/env python3
"""Unit tests for tools/makefile_list_edit.py (#2227): what counts as a test-list addition."""
import importlib.util
import unittest
from pathlib import Path

_SPEC = importlib.util.spec_from_file_location(
    "makefile_list_edit", Path(__file__).with_name("makefile_list_edit.py"))
mle = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(mle)

BASE = """\
VAR := 1
test-tools-ci: test-addresses-tsv
\t@cd tools && python3 -m unittest \\
\t    test_a test_b \\
\t    test_c
test-sheep: test-mac-trap-name
\t@cd tools && python3 -m unittest \\
\t    test_s1 test_s2
test-source-shape:
\t@cd tools && python3 -m unittest \\
\t    test_shape
"""


def diff(old, new):
    """A -U0 unified diff of two Makefile texts, shaped like git's."""
    import difflib
    body = list(difflib.unified_diff(old.splitlines(True), new.splitlines(True),
                                     "a/SheepShaver/Makefile", "b/SheepShaver/Makefile", n=0))
    return "diff --git a/SheepShaver/Makefile b/SheepShaver/Makefile\n" + "".join(body)


class Classify(unittest.TestCase):
    def check(self, new):
        return mle.classify(diff(BASE, new), new)

    def test_adding_a_module_to_test_tools_ci_is_list_only(self):
        ok, added = self.check(BASE.replace("test_a test_b \\", "test_a test_new test_b \\"))
        self.assertTrue(ok, added)
        self.assertEqual(added, ["test_new"])

    def test_adding_to_both_runner_lists_is_list_only(self):
        new = (BASE.replace("test_a test_b \\", "test_a test_b test_new \\")
                   .replace("test_s1 test_s2", "test_s1 test_new test_s2"))
        ok, added = self.check(new)
        self.assertTrue(ok, added)

    def test_module_added_only_to_test_sheep_is_not_run_by_the_tools_tier(self):
        ok, why = self.check(BASE.replace("test_s1 test_s2", "test_s1 test_s2 test_new"))
        self.assertFalse(ok)
        self.assertIn("not run by test-tools-ci", why)

    def test_other_list_targets_escalate(self):
        ok, why = self.check(BASE.replace("\t    test_shape", "\t    test_shape test_new"))
        self.assertFalse(ok)
        self.assertIn("test-source-shape", why)

    def test_removal_and_reorder_escalate(self):
        for new in (BASE.replace("test_a test_b \\", "test_a \\"),
                    BASE.replace("test_a test_b \\", "test_b test_a test_new \\")):
            with self.subTest(new=new.splitlines()[3]):
                ok, why = self.check(new)
                self.assertFalse(ok)
                self.assertIn("removed or reordered", why)

    def test_recipe_variable_and_prefix_edits_escalate(self):
        for new in (BASE.replace("VAR := 1", "VAR := 2"),
                    BASE.replace("python3 -m unittest \\\n\t    test_a", "python3 -W error -m unittest \\\n\t    test_a"),
                    BASE.replace("test-tools-ci: test-addresses-tsv", "test-tools-ci: test-addresses-tsv other"),
                    BASE.replace("test_a test_b \\", "test_a test_b rm_rf \\")):
            with self.subTest(new=new):
                ok, _ = self.check(new)
                self.assertFalse(ok)

    def test_appending_wrapped_continuation_lines_is_list_only(self):
        new = BASE.replace("\t    test_c\n", "\t    test_c \\\n\t    test_new\n")
        ok, added = self.check(new)
        self.assertTrue(ok, added)
        self.assertEqual(added, ["test_new"])

        multi = BASE.replace(
            "\t    test_c\n",
            "\t    test_c \\\n\t    test_new1 test_new2 \\\n\t    test_new3\n",
        )
        ok, added = self.check(multi)
        self.assertTrue(ok, added)
        self.assertEqual(added, ["test_new1", "test_new2", "test_new3"])

    def test_inserting_wrapped_continuation_lines_inside_list_is_list_only(self):
        new = BASE.replace(
            "\t    test_a test_b \\\n\t    test_c\n",
            "\t    test_a test_b \\\n\t    test_mid1 \\\n\t    test_mid2 test_mid3 \\\n\t    test_c\n",
        )
        ok, added = self.check(new)
        self.assertTrue(ok, added)
        self.assertEqual(added, ["test_mid1", "test_mid2", "test_mid3"])

    def test_wrapped_continuation_additions_in_both_runner_lists_is_list_only(self):
        new = (
            BASE.replace("\t    test_c\n", "\t    test_c \\\n\t    test_new\n")
                .replace("test_s1 test_s2\n", "test_s1 test_s2 \\\n\t    test_new\n")
        )
        ok, added = self.check(new)
        self.assertTrue(ok, added)
        self.assertEqual(added, ["test_new", "test_new"])

    def test_wrapped_continuation_and_removal_regressions_escalate(self):
        bad_cases = (
            # Dropping trailing `\` from an existing continuation line breaks Make.
            BASE.replace("test_a test_b \\", "test_a test_b test_new"),
            # Adding trailing `\` to the last line without a continuation after it.
            BASE.replace("\t    test_c\n", "\t    test_c test_new \\\n"),
            # Multi-line addition missing `\` on an earlier line.
            BASE.replace("\t    test_c\n", "\t    test_c\n\t    test_new\n"),
            # Middle insertion without trailing `\`.
            BASE.replace("\t    test_c\n", "\t    test_mid\n\t    test_c\n"),
            # Trailing whitespace after `\` silently breaks continuation.
            BASE.replace("\t    test_c\n", "\t    test_c \\ \n\t    test_new\n"),
            # Wrapped addition in a non-LIST_TARGETS target.
            BASE.replace("\t    test_shape\n", "\t    test_shape \\\n\t    test_new\n"),
            # Changed indentation on the new continuation line.
            BASE.replace("\t    test_c\n", "\t    test_c \\\n\t\ttest_new\n"),
            BASE.replace("\t    test_c\n", "\t    test_c \\\n\t  test_new\n"),
            # Non-test_* tokens or shell/Make syntax on wrapped line.
            BASE.replace("\t    test_c\n", "\t    test_c \\\n\t    --verbose\n"),
            BASE.replace("\t    test_c\n", "\t    test_c \\\n\t    $(EXTRA_TESTS)\n"),
            BASE.replace("\t    test_c\n", "\t    test_c \\\n\t    test_new; rm -rf /\n"),
            BASE.replace("\t    test_c\n", "\t    test_c \\\n\t    # comment\n"),
            # Deleting a whole line escalates.
            BASE.replace("\t    test_a test_b \\\n", ""),
            # Renaming or reordering existing tokens across continuation lines escalates.
            BASE.replace("\t    test_a test_b \\\n\t    test_c\n",
                         "\t    test_c \\\n\t    test_a test_b test_new\n"),
            BASE.replace("\t    test_c\n", "\t    test_renamed \\\n\t    test_new\n"),
            # Pure insertion after a non-unittest recipe line escalates.
            BASE.replace("VAR := 1\n", "VAR := 1\ntest-tools-ci: test-addresses-tsv\n\techo hi \\\n\t    test_fake\n"),
        )
        for new in bad_cases:
            with self.subTest(new=new):
                ok, _ = self.check(new)
                self.assertFalse(ok)

    def test_non_hunk_diff_lines_escalate(self):
        ok, why = mle.classify("diff --git a/x b/x\ndeleted file mode 100644\n", "")
        self.assertFalse(ok)
        self.assertIn("unsupported diff line", why)

    def test_real_history_cases(self):
        # #2216 added test_ns_boot_lock to a test-tools-ci line; #2221 changed recipes.
        self.assertTrue(self.check(BASE.replace("\t    test_c\n", "\t    test_c test_ns_boot_lock\n"))[0])
        ok, _ = self.check(BASE.replace("@cd tools && python3", "@cd tools && $(NS_E2E_ADMIT) python3", 1))
        self.assertFalse(ok)


if __name__ == "__main__":
    unittest.main()
