#!/usr/bin/env python3
"""Accept/reject table for .githooks/commit-msg.

The hook is the only enforcement of AGENTS.md section 0 (no assistant
attribution in history; #491 records what a miss costs), so its patterns are
pinned here: a harness that changes how it spells a trailer should fail this
table rather than reach history. The hook is run as a subprocess on message
files in a temp dir; it never touches a repository.
"""
import subprocess
import tempfile
import unittest
from pathlib import Path

HOOK = Path(__file__).resolve().parent.parent / ".githooks" / "commit-msg"
SCISSORS = "# ------------------------ >8 ------------------------"
VERBOSE_NOTE = "# Do not modify or remove the line above."


def run_hook(message: str) -> subprocess.CompletedProcess:
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "COMMIT_EDITMSG"
        path.write_bytes(message.encode("utf-8"))
        return subprocess.run(
            ["sh", str(HOOK), str(path)],
            capture_output=True,
            text=True,
            cwd=HOOK.parent.parent,
            timeout=60,  # a hung hook must fail the test, not stall the tool tier
        )


class CommitMsgHookCase(unittest.TestCase):
    def assert_accepts(self, message: str) -> None:
        result = run_hook(message)
        self.assertEqual(result.returncode, 0, f"{message!r} rejected: {result.stderr}")

    def assert_rejects(self, message: str, needle: str) -> None:
        result = run_hook(message)
        self.assertEqual(result.returncode, 1, f"{message!r} accepted")
        self.assertIn(needle, result.stderr)

    def test_plain_message_passes(self):
        self.assert_accepts("fix(hook): ignore the verbose diff\n\nBody line.\n")

    def test_human_co_authors_pass(self):
        # Vendor words are matched as whole words in the NAME only, never in the address.
        for trailer in (
            "Co-authored-by: Jane Doe <jane@example.org>",
            "Co-authored-by: Jean-Claude Dupont <jc@example.org>",
            "Co-authored-by: Marie Curie <marie.claude@example.org>",
            "Co-authored-by: G. P. Thomas <gpt@example.org>",
            "Co-authored-by: Ann Lee <ann@gemini.edu>",
            "Assisted-by: Jean-Claude Dupont <jc@example.org>",
        ):
            with self.subTest(trailer=trailer):
                self.assert_accepts(f"fix: x\n\nBody.\n\n{trailer}\n")

    def test_prose_mentioning_an_assistant_passes(self):
        # Accepted on main, so still accepted: only trailer-shaped lines and a
        # standalone footer line are attribution.
        for message in (
            "docs: explain the attribution rule\n\n"
            "Mention Claude and Anthropic in a sentence; the hook rejects a\n"
            "trailer such as Co-Authored-By: Claude only at the start of a line.\n"
            "This fixture was generated with Claude Code and then hand-edited.\n",
            "fix: reject noreply@anthropic.com trailers in the hook\n",
            "fix: x\n\nNote: reported upstream to security@anthropic.com on Monday.\n",
            "fix: x\n\nThe table below was\ngenerated with Claude Desktop 1.2 and trimmed by hand.\n",
            "fix: x\n\nFixture generated with Claude Code, then hand-edited.\n",
            "fix: x\n\nGenerated with the codegen script.\n",
            "docs: update CLAUDE.md symlink\n",
            "fix(mcp): correct stdio framing for Claude Desktop\n",
        ):
            with self.subTest(message=message):
                self.assert_accepts(message)

    def test_ai_co_author_trailers_are_rejected(self):
        for trailer in (
            "Co-Authored-By: Claude <noreply@anthropic.com>",
            "co-authored-by: claude opus <x@example.org>",
            "CO-AUTHORED-BY: CLAUDE <x@example.org>",
            "Co-authored-by: Fable <noreply@anthropic.com>",
            "Co-Authored-By: Anthropic Claude <x@example.org>",
            "Co-authored-by: Some Model <bot@mail.anthropic.com>",
            "  Co-authored-by: GitHub Copilot <c@example.org>",
            "Co-authored-by: Copilot <198982749+Copilot@users.noreply.github.com>",
            "Co-authored-by: ChatGPT <c@example.org>",
            "Co-authored-by: OpenAI Codex <c@example.org>",
            "Co-authored-by: GPT-5 <c@example.org>",
            "Signed-off-by: Helper <noreply@anthropic.com>",
            "Co-authored-by : Claude <noreply@anthropic.com>",
            "Assisted-by: Claude Code",
            "Generated-by: Claude Code",
        ):
            with self.subTest(trailer=trailer):
                self.assert_rejects(f"fix: x\n\nBody.\n\n{trailer}\n", "AI co-author trailer")

    def test_session_links_and_footers_are_rejected(self):
        for line in (
            "Claude-Session: https://example.org/s/1",
            "claude-session: abc",
            "See https://claude.ai/code/session_123",
            "Generated with [Claude Code](https://example.org)",
            "Generated with Claude Code",
            "generated with claude code",
            "* Generated with [Claude Code]",
        ):
            with self.subTest(line=line):
                self.assert_rejects(f"fix: x\n\nBody.\n\n{line}\n", "session link/footer")

    def test_verbose_diff_below_scissors_is_ignored(self):
        # git commit -v appends its marker and the diff, and cuts both itself.
        self.assert_accepts(
            "docs: touch the agent contract\n\nBody.\n"
            f"{SCISSORS}\n{VERBOSE_NOTE}\n"
            "# Everything below it will be ignored.\n"
            "diff --git a/AGENTS.md b/AGENTS.md\n"
            " Co-Authored-By: Claude is rejected\n"
            "+Generated with [Claude Code]\n"
            "+em dash \u2014 and a very long diff line " + "x" * 200 + "\n"
            "+Fixes #123 somewhere in the diff\n"
        )

    def test_checks_still_apply_above_scissors(self):
        self.assert_rejects(
            f"fix: x\n\nCo-Authored-By: Claude <c@example.org>\n{SCISSORS}\n{VERBOSE_NOTE}\n"
            "diff --git a/x b/x\n",
            "AI co-author trailer",
        )

    def test_bare_scissors_line_hides_nothing(self):
        # With -m/-F git records text below a scissors line, so it must be checked.
        # Only git's own verbose block (marker comment, then a diff) is cut.
        for tail, needle in (
            ("Co-Authored-By: Claude <noreply@anthropic.com>\n", "AI co-author trailer"),
            ("this will close #12 by accident\n", "closing keyword"),
            ("em dash \u2014\n", "non-ASCII"),
        ):
            for marker in (f"{SCISSORS}\n", f"{SCISSORS}\n{VERBOSE_NOTE}\n"):
                with self.subTest(tail=tail, marker=marker):
                    self.assert_rejects(f"fix: x\n\nBody\n{marker}{tail}", needle)

    def test_comment_lines_are_ignored(self):
        self.assert_accepts("fix: x\n\n# Co-Authored-By: Claude <c@example.org>\n# \u2014\n")

    def test_non_ascii_is_rejected(self):
        self.assert_rejects("fix: x \u2014 y\n", "non-ASCII")

    def test_subject_length_cap(self):
        self.assert_accepts("fix: " + "a" * 67 + "\n")
        self.assert_rejects("fix: " + "a" * 68 + "\n", "subject is 73 chars")

    def test_misplaced_closing_keyword_is_rejected(self):
        self.assert_rejects("fix: x\n\nThis does not close #12 yet.\n", "closing keyword")
        self.assert_accepts("fix: x\n\nFixes #12\n")


if __name__ == "__main__":
    unittest.main()
