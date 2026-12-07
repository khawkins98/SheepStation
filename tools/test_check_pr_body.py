import importlib.util
import json
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("check_pr_body", ROOT / "tools/check_pr_body.py")
CHECKER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CHECKER)


VALID_BODY = """## User impact

Contributors get a predictable PR description, so a new reviewer can see the outcome first.

## Technical summary

This adds a structural checker for the documented PR format and its visible template.

## Acceptance criteria

- VERIFIED: the checker accepts a complete body and rejects missing evidence.

## Branch-tip gates

- PASS: `python3 -m unittest tools.test_check_pr_body`

## Status / definition of done

Ready to merge. This does not judge prose quality; review still does that.
"""


class PRBodyContractTests(unittest.TestCase):
    def test_complete_body_passes(self):
        self.assertEqual(CHECKER.check_body(VALID_BODY), [])

    def test_missing_heading_fails(self):
        body = VALID_BODY.replace("## Technical summary\n\nThis adds a structural checker for the documented PR format and its visible template.\n\n", "")
        self.assertIn("missing required heading: ## Technical summary", CHECKER.check_body(body))

    def test_template_comments_do_not_count_as_content(self):
        body = VALID_BODY.replace(
            "Contributors get a predictable PR description, so a new reviewer can see the outcome first.",
            "<!-- explain the user impact here -->",
        )
        self.assertIn("section has no reader-visible content: ## User impact", CHECKER.check_body(body))

    def test_escaped_newline_in_prose_fails(self):
        body = VALID_BODY.replace("Ready to merge.", "Ready to merge.\\n")
        self.assertTrue(any("literal \\n" in error for error in CHECKER.check_body(body)))

    def test_escaped_newline_in_code_fence_is_allowed(self):
        body = VALID_BODY + "\n```text\nexample\\nvalue\n```\n"
        self.assertEqual(CHECKER.check_body(body), [])

    def test_event_input_reads_pull_request_body(self):
        with tempfile.TemporaryDirectory() as temp:
            event = Path(temp) / "event.json"
            event.write_text(json.dumps({"pull_request": {"body": VALID_BODY}}))
            self.assertEqual(CHECKER.main(["--event", str(event)]), 0)

    def test_workflow_runs_the_checker_for_ready_prs(self):
        workflow = (ROOT / ".github/workflows/pr-body-lint.yml").read_text()
        self.assertIn("ready_for_review", workflow)
        self.assertIn("tools.test_check_pr_body", workflow)
        self.assertIn("tools/check_pr_body.py --event", workflow)


# The five real accidental closures (#2006), quoted from their sources (1996 and
# 1845 trimmed to the offending sentence).
INCIDENT_1698_SQUASH = (
    "docs(1691): consolidate 2026-09-18 learning, addresses, corrections (#1698)\n\n"
    "- ledger: close #1621 open question 3 (M1 census HTAB walker is not blind; its\n"
)
INCIDENT_1924_BODY_LINE = (
    "PR #1698's squash message contains \"close #1621 open question 3\", which GitHub "
    "treats as a closing keyword, even though that PR said \"Closes nothing\"."
)
INCIDENT_1987_BODY_LINE = (
    "- arm 2, VM-on: Q against the #1608 SIGSTOP 20/80 from the first sel 7. "
    "\"Fixes #1608\" stays SUSPECTED until then;"
)
INCIDENT_1996_BODY_LINE = (
    "- VERIFIED against the sources: The TB/DEC identical pair is SUSPECTED because it was "
    "exploratory (#1991). \"Fixes #1608\" is SUSPECTED and untested."
)
INCIDENT_1845_BODY_LINE = (
    "VERIFIED: Unit62-on remains forbidden; this PR neither fixes #1650 nor changes defaults."
)


class ClosingKeywordTests(unittest.TestCase):
    def errors(self, text, **kwargs):
        return CHECKER.closing_keyword_errors(text, **kwargs)

    def test_incident_1698_squash_message_fails(self):
        errors = self.errors(INCIDENT_1698_SQUASH, commit_message=True)
        self.assertEqual(len(errors), 1)
        self.assertIn("close #1621", errors[0])
        self.assertIn('"Part of #1621"', errors[0])
        self.assertIn('"Refs #1621"', errors[0])

    def test_incident_1924_quoted_body_fails(self):
        body = VALID_BODY + "\n" + INCIDENT_1924_BODY_LINE + "\n"
        self.assertTrue(any("close #1621" in e for e in CHECKER.check_body(body)))

    def test_incident_1987_quoted_fixes_fails(self):
        body = VALID_BODY + "\n" + INCIDENT_1987_BODY_LINE + "\n"
        self.assertTrue(any("Fixes #1608" in e for e in CHECKER.check_body(body)))

    def test_incident_1996_quoted_suspected_fails(self):
        body = VALID_BODY + "\n" + INCIDENT_1996_BODY_LINE + "\n"
        self.assertTrue(any("Fixes #1608" in e for e in CHECKER.check_body(body)))

    def test_incident_1845_negated_fixes_fails(self):
        body = VALID_BODY + "\n" + INCIDENT_1845_BODY_LINE + "\n"
        self.assertTrue(any("fixes #1650" in e for e in CHECKER.check_body(body)))

    def test_line_leading_fixes_passes(self):
        for line in ("Fixes #123", "fixes #123", "CLOSES: #123", "Resolved #123.",
                     "Fixes owner/repo#123",
                     "Closes https://github.com/khawkins98/NewSheep/issues/123"):
            with self.subTest(line=line):
                self.assertEqual(self.errors("Intro.\n\n" + line + "\n"), [])
                self.assertEqual(CHECKER.check_body(VALID_BODY + "\n" + line + "\n"), [])

    def test_every_inflection_is_rejected_inline(self):
        for keyword in ("close", "closes", "closed", "fix", "fixes", "fixed",
                        "resolve", "resolves", "resolved"):
            for sep in (" ", ": ", ":", "  ", "\n"):
                with self.subTest(keyword=keyword, sep=repr(sep)):
                    text = "This does not " + keyword + sep + "#42 yet."
                    self.assertEqual(len(self.errors(text)), 1)

    def test_negated_and_uppercase_inline_fail(self):
        self.assertEqual(len(self.errors("Does not close #1300.")), 1)
        self.assertEqual(len(self.errors("This PR RESOLVES: #7 partly")), 1)

    def test_other_reference_forms_rejected_inline(self):
        for ref in ("owner/repo#12", "https://github.com/khawkins98/NewSheep/issues/12", "GH-12"):
            with self.subTest(ref=ref):
                self.assertEqual(len(self.errors("We fix " + ref + " here.")), 1)

    def test_code_span_and_block_fail(self):
        self.assertEqual(len(self.errors("Example: `Fixes #9` is the form.")), 1)
        self.assertEqual(len(self.errors("`Fixes #9`")), 1)
        self.assertEqual(len(self.errors("```\nFixes #9\n```\n")), 1)

    def test_allowed_form_is_column_zero_only(self):
        # Bullet, indentation, quote marker and a keyword split from its reference
        # are rejected: the deliberate form starts in column 0 on one line.
        for line in ("- Fixes #9", "  Fixes #9", "> Fixes #9", "Fixes\n#9",
                     "Ready for review. Fixes #9."):
            with self.subTest(line=line):
                self.assertEqual(len(self.errors(line)), 1)

    def test_leading_phrase_does_not_cover_later_phrases(self):
        self.assertEqual(self.errors("Fixes #9. Part of #1970 and #1621."), [])
        errors = self.errors("Fixes #9, but does not close #10.")
        self.assertEqual(len(errors), 1)
        self.assertIn("close #10", errors[0])

    def test_references_without_keyword_pass(self):
        for text in ("Part of #1621.", "Refs #1608", "Trackers #1 and #2 remain open.",
                     "prefix #12", "fixture #3", "The fix in #12 was partial.",
                     "Closes nothing."):
            with self.subTest(text=text):
                self.assertEqual(self.errors(text), [])

    def test_commit_comment_lines_are_ignored(self):
        self.assertEqual(self.errors("feat: x\n\n# close #5 would be stripped\n",
                                     commit_message=True), [])

    def test_html_comment_is_not_a_safe_place(self):
        body = VALID_BODY + "\n<!-- close #5 -->\n"
        self.assertTrue(any("close #5" in e for e in CHECKER.check_body(body)))

    def test_title_mode(self):
        self.assertEqual(CHECKER.main(["--title", "fix(tools): lint closing keywords"]), 0)
        self.assertEqual(CHECKER.main(["--title", "docs: close #1621 question 3"]), 1)

    def test_title_workflow_runs_the_checker(self):
        workflow = (ROOT / ".github/workflows/pr-title-lint.yml").read_text()
        self.assertIn("tools/check_pr_body.py --title", workflow)
        self.assertNotIn("TITLE_MAX", workflow)
        self.assertNotIn("grep -qP", workflow)


class PRTitleTests(unittest.TestCase):
    def test_valid_ascii_and_empty_titles_pass(self):
        for title in ("", "chore(tools): unify PR-title lint", " \t~"):
            with self.subTest(title=repr(title)):
                self.assertEqual(CHECKER.check_title(title), [])
                self.assertEqual(CHECKER.main(["--title=" + title]), 0)

    def test_hyphen_leading_title_with_equals_syntax(self):
        self.assertEqual(CHECKER.main(["--title=-fix(tools): allow leading dash"]), 0)

    def test_non_ascii_and_control_characters_fail(self):
        for bad_title in (
            "fix(jit): em\u2014dash",
            "fix(jit): smart\u2019quote",
            "fix(jit): arrow \u2192 here",
            "fix(jit): caf\u00e9",
            "fix(jit): newline\nhere",
            "fix(jit): carriage\rreturn",
            "fix(jit): bell\x07char",
            "fix(jit): del\x7fchar",
        ):
            with self.subTest(title=repr(bad_title)):
                errors = CHECKER.check_title(bad_title)
                self.assertEqual(len(errors), 1)
                self.assertIn("non-ASCII", errors[0])
                self.assertEqual(CHECKER.main(["--title=" + bad_title]), 1)

    def test_72_73_character_boundary(self):
        title_72 = "a" * 72
        title_73 = "a" * 73
        self.assertEqual(CHECKER.check_title(title_72), [])
        self.assertEqual(CHECKER.main(["--title=" + title_72]), 0)
        errors = CHECKER.check_title(title_73)
        self.assertEqual(len(errors), 1)
        self.assertIn("73 chars (limit 72", errors[0])
        self.assertEqual(CHECKER.main(["--title=" + title_73]), 1)

    def test_title_preserves_closing_keyword_checks(self):
        self.assertEqual(CHECKER.check_title("Fixes #123"), [])
        errors = CHECKER.check_title("docs: close #1621 question 3")
        self.assertEqual(len(errors), 1)
        self.assertIn("close #1621", errors[0])
        self.assertEqual(CHECKER.main(["--title=docs: close #1621 question 3"]), 1)

    def test_multiple_title_violations_reported_together(self):
        bad = "fix: close #123 " + ("a" * 60) + "\u2014"
        self.assertGreater(len(bad), 72)
        errors = CHECKER.check_title(bad)
        self.assertEqual(len(errors), 3)

    def test_commit_msg_file_mode_preserves_closing_keyword_only_behavior(self):
        with tempfile.TemporaryDirectory() as temp:
            msg = Path(temp) / "COMMIT_EDITMSG"
            msg.write_text("docs: subject with em\u2014dash and " + ("x" * 70) + "\n\nBody.\n")
            self.assertEqual(CHECKER.main(["--commit-msg-file", str(msg)]), 0)
            msg.write_text("docs: close #1621\n")
            self.assertEqual(CHECKER.main(["--commit-msg-file", str(msg)]), 1)


@unittest.skipUnless(shutil.which("perl") and shutil.which("git"), "hook needs perl and git")
class CommitMsgHookTests(unittest.TestCase):
    def run_hook(self, message):
        with tempfile.TemporaryDirectory() as temp:
            msg = Path(temp) / "COMMIT_EDITMSG"
            msg.write_text(message)
            return subprocess.run(
                ["sh", str(ROOT / ".githooks/commit-msg"), str(msg)],
                cwd=ROOT, capture_output=True, text=True, timeout=120,
            )

    def test_hook_rejects_incident_1698(self):
        # GitHub appended " (#1698)" past the 72-char cap, so keep the incident's body
        # line under a short subject; the length check would otherwise fire first.
        result = self.run_hook("docs(1691): consolidate learning\n\n"
                               + INCIDENT_1698_SQUASH.split("\n\n", 1)[1])
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("close #1621", result.stderr)
        self.assertIn("Part of #1621", result.stderr)

    def test_hook_accepts_line_leading_fixes(self):
        result = self.run_hook("fix(tools): lint closing keywords\n\nFixes #2006\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("UNMEASURED", result.stderr)


if __name__ == "__main__":
    unittest.main()
