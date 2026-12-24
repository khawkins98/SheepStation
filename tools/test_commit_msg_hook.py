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


def run_hook(message: str) -> subprocess.CompletedProcess:
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "COMMIT_EDITMSG"
        path.write_bytes(message.encode("utf-8"))
        return subprocess.run(
            ["sh", str(HOOK), str(path)], capture_output=True, text=True, cwd=HOOK.parent.parent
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

    def test_human_co_author_passes(self):
        self.assert_accepts("fix: x\n\nCo-authored-by: Jane Doe <jane@example.org>\n")

    def test_prose_mentioning_an_assistant_passes(self):
        # Allowed before the tightening, so still allowed: every pattern is line-anchored.
        self.assert_accepts(
            "docs: explain the attribution rule\n\n"
            "Mention Claude and Anthropic in a sentence; the hook rejects a\n"
            "trailer such as Co-Authored-By: Claude only at the start of a line.\n"
            "This fixture was generated with Claude Code and then hand-edited.\n"
        )

    def test_ai_co_author_trailers_are_rejected(self):
        for trailer in (
            "Co-Authored-By: Claude <noreply@anthropic.com>",
            "co-authored-by: claude opus <x@example.org>",
            "CO-AUTHORED-BY: CLAUDE <x@example.org>",
            "Co-authored-by: Fable <noreply@anthropic.com>",
            "Co-Authored-By: Anthropic Claude <x@example.org>",
            "Co-authored-by: Some Model <bot@mail.anthropic.com>",
            "  Co-authored-by: GitHub Copilot <c@example.org>",
            "Co-authored-by: ChatGPT <c@example.org>",
            "Co-authored-by: OpenAI Codex <c@example.org>",
            "Co-authored-by: GPT-5 <c@example.org>",
            "Signed-off-by: Helper <noreply@anthropic.com>",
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
            "Generated with Anthropic tooling",
        ):
            with self.subTest(line=line):
                self.assert_rejects(f"fix: x\n\nBody.\n\n{line}\n", "session link/footer")

    def test_verbose_diff_below_scissors_is_ignored(self):
        # git commit -v appends the diff below the scissors line and cuts it itself.
        self.assert_accepts(
            "docs: touch the agent contract\n\nBody.\n"
            f"{SCISSORS}\n"
            "# Do not modify or remove the line above.\n"
            "diff --git a/AGENTS.md b/AGENTS.md\n"
            " Co-Authored-By: Claude is rejected\n"
            "+Generated with [Claude Code]\n"
            "+em dash \u2014 and a very long diff line " + "x" * 200 + "\n"
            "+Fixes #123 somewhere in the diff\n"
        )

    def test_checks_still_apply_above_scissors(self):
        self.assert_rejects(
            f"fix: x\n\nCo-Authored-By: Claude <c@example.org>\n{SCISSORS}\ndiff --git a/x b/x\n",
            "AI co-author trailer",
        )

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
