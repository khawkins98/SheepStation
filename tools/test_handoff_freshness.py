#!/usr/bin/env python3
"""test_handoff_freshness.py -- the banner sha copies are checked, not just the marker (#1746).

WHY THIS TEST EXISTS.  `check_handoff_freshness.py` matched only the machine-readable
`<!-- RIGHT-NOW-VERIFIED-AT: ... -->` comment, while `docs/dev/HANDOFF.md` carries the same sha
twice more in the reader-facing banner: the sentence a human reads, and the
`git log <sha>..origin/main` command a human RUNS.  An editor who restamped the comment and
forgot the banner left the gate green while the document handed its reader a stale sha and a
command that UNDER-reports the drift.  Observed on `aeffd2ed1` while restamping for #1745.

WHAT IS PINNED.  The predicate itself (`banner_sha_mismatches`), not the CLI: the CLI needs a
git repository and a real HANDOFF, and a test that needs both stops being run.  Each case
below is one of the ways the predicate can be wrong, and the two NEGATIVE cases matter most --
a checker that fires on ordinary prose or on a legitimate abbreviation gets muted, and a muted
tripwire is the failure this whole family exists to prevent.
"""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_handoff_freshness import (  # noqa: E402
    PROVENANCE,
    banner_sha_mismatches,
    handoff_modified_without_restamp,
)

SHA = "74fa7937505d09c809462a91f5d1ea76bf54e0c3"
MARKER = f"<!-- RIGHT-NOW-VERIFIED-AT: {SHA} -->"


def doc(banner: str, body: str = "## RIGHT NOW\n\nfrontier prose 8935fee53 336d3b445\n") -> str:
    return f"# Handoff\n{MARKER}\n\n{banner}\n\n{body}"


class BannerShaMismatches(unittest.TestCase):
    def check(self, text: str) -> list[str]:
        i = text.index(MARKER) + len(MARKER)
        return banner_sha_mismatches(text, i, SHA)

    def test_agreeing_banner_passes(self):
        text = doc(f"> last verified against `{SHA}`.\n> git log {SHA}..origin/main")
        self.assertEqual(self.check(text), [])

    def test_one_stale_copy_is_caught(self):
        """The exact #1746 failure: marker restamped, one reader-facing copy forgotten."""
        text = doc(f"> last verified against `aeffd2ed1`.\n> git log {SHA}..origin/main")
        self.assertEqual(self.check(text), ["aeffd2ed1"])

    def test_both_copies_stale_reported_once_each(self):
        text = doc("> last verified against `aeffd2ed1`.\n> git log aeffd2ed1..origin/main\n"
                   "> and also 2f579117c")
        self.assertEqual(self.check(text), ["aeffd2ed1", "2f579117c"])

    def test_abbreviation_of_the_same_commit_passes(self):
        """A banner may spell the stamp short while the marker spells it long, and vice versa."""
        text = doc(f"> last verified against `{SHA[:9]}`.\n> git log {SHA[:12]}..origin/main")
        self.assertEqual(self.check(text), [])

    def test_prose_without_a_digit_is_not_a_sha(self):
        """Hex-shaped English is common; requiring a digit is what keeps the check quiet."""
        text = doc("> a `git fetch` does not move your working tree; decade, defaced, cabbage")
        self.assertEqual(self.check(text), [])

    def test_shas_after_the_first_heading_are_out_of_scope(self):
        """HANDOFF quotes many commits in its evidence prose; they are not copies of the stamp."""
        text = doc(f"> last verified against `{SHA}`.",
                   "## RIGHT NOW\n\nlanded in 351771b47 and 336d3b445, see d8a91186e\n")
        self.assertEqual(self.check(text), [])

    def test_no_heading_after_the_banner_still_terminates(self):
        """A renamed or missing heading must not crash; scan to end of file instead."""
        text = f"# Handoff\n{MARKER}\n\n> verified against `aeffd2ed1`.\n"
        i = text.index(MARKER) + len(MARKER)
        self.assertEqual(banner_sha_mismatches(text, i, SHA), ["aeffd2ed1"])

    def test_empty_banner_passes(self):
        text = f"# Handoff\n{MARKER}\n## RIGHT NOW\n"
        i = text.index(MARKER) + len(MARKER)
        self.assertEqual(banner_sha_mismatches(text, i, SHA), [])


class ImportProvenance(unittest.TestCase):
    """RIGHT-NOW-IMPORTED-FROM (#3646): foreign shas allowed in prose, never in `git log`."""
    PRIV = "ebd000f3631c17b3e1845539e9f692267a808712"

    def test_declared_provenance_in_prose_passes(self):
        text = doc(f"> reflects private state at `{self.PRIV}`, imported in `{SHA[:9]}`.\n"
                   f"> git log --oneline {SHA}..origin/main")
        self.assertEqual(banner_sha_mismatches(text, text.index("-->") + 3, SHA, (self.PRIV,)), [])

    def test_undeclared_foreign_sha_still_fails(self):
        text = doc(f"> reflects private state at `{self.PRIV}`.")
        self.assertEqual(banner_sha_mismatches(text, text.index("-->") + 3, SHA), [self.PRIV])

    def test_provenance_in_git_log_command_fails(self):
        text = doc(f"> git log --oneline {self.PRIV[:9]}..origin/main")
        self.assertEqual(banner_sha_mismatches(text, text.index("-->") + 3, SHA, (self.PRIV,)),
                         [self.PRIV[:9]])


class ProvenanceCli(unittest.TestCase):
    """The CLI refuses a RIGHT-NOW-IMPORTED-FROM sha that this repository has (#3646)."""

    def run_cli(self, local_as_provenance: bool) -> subprocess.CompletedProcess:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            env = {"GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_NOSYSTEM": "1", "PATH": "/usr/bin:/bin",
                   "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.invalid",
                   "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.invalid"}

            def git(*args: str) -> str:
                return subprocess.check_output(["git", "-C", str(root), *args], text=True,
                                               env=env, timeout=60).strip()

            git("init", "-q", "-b", "main")
            (root / "f").write_text("x\n")
            git("add", "f")
            git("commit", "-q", "-m", "first")
            first = git("rev-parse", "HEAD")
            foreign = "ebd000f3631c17b3e1845539e9f692267a808712"
            prov = first if local_as_provenance else foreign
            h = root / "docs" / "dev" / "HANDOFF.md"
            h.parent.mkdir(parents=True)
            (root / "g").write_text("y\n")
            git("add", "g")
            git("commit", "-q", "-m", "second")
            stamp = git("rev-parse", "HEAD")
            h.write_text(f"# H\n<!-- RIGHT-NOW-VERIFIED-AT: {stamp} -->\n"
                         f"<!-- RIGHT-NOW-IMPORTED-FROM: {prov} -->\n\n"
                         f"> reflects private state at `{prov}`, imported in `{stamp}`.\n\n"
                         "## RIGHT NOW\n\n## Background\n")
            git("add", "docs")
            git("commit", "-q", "-m", "stamp")
            script = Path(__file__).resolve().parent / "check_handoff_freshness.py"
            # setup-python's Linux interpreter needs its shared library path even
            # when the child's Git configuration and repository are isolated.
            if "LD_LIBRARY_PATH" in os.environ:
                env["LD_LIBRARY_PATH"] = os.environ["LD_LIBRARY_PATH"]
            return subprocess.run([sys.executable, str(script)], cwd=root, env=env,
                                  capture_output=True, text=True, timeout=120)

    def test_foreign_provenance_passes(self):
        result = self.run_cli(False)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_local_commit_as_provenance_fails(self):
        result = self.run_cli(True)
        self.assertEqual(result.returncode, 1, result.stderr)


class TrackedHandoffIsConsistent(unittest.TestCase):
    """The tracked document must itself satisfy the rule, or the rule is aspirational."""

    def test_real_handoff_banner_agrees_with_its_marker(self):
        import re
        handoff = Path(__file__).resolve().parents[1] / "docs/dev/HANDOFF.md"
        if not handoff.exists():                       # a checkout without docs/ is not a failure
            self.skipTest("docs/dev/HANDOFF.md not present")
        text = handoff.read_text(encoding="utf8")
        m = re.search(r"<!--\s*RIGHT-NOW-VERIFIED-AT:\s*([0-9a-f]{7,40})\s*-->", text)
        self.assertIsNotNone(m, "docs/dev/HANDOFF.md carries no RIGHT-NOW-VERIFIED-AT marker")
        # Honour RIGHT-NOW-IMPORTED-FROM provenance markers just like check_handoff_freshness.py
        # so stamped public-cutover repos pass this test (#3646), while still rejecting any
        # provenance SHA that exists as a local commit in this repository.
        pm = PROVENANCE.search(text)
        provenance = tuple(pm.group(1).split()) if pm else ()
        root = Path(__file__).resolve().parents[1]
        if provenance and (root / ".git").exists():
            for p in provenance:
                proc = subprocess.run(
                    ["git", "-C", str(root), "cat-file", "-t", p],
                    capture_output=True, text=True, timeout=30,
                )
                self.assertNotEqual(
                    proc.stdout.strip(), "commit",
                    f"RIGHT-NOW-IMPORTED-FROM lists local commit {p}; restamp instead",
                )
        self.assertEqual(banner_sha_mismatches(text, m.end(), m.group(1), provenance), [])


class RenamedHandoffRestampTests(unittest.TestCase):
    """Rename from docs/HANDOFF.md -> docs/dev/HANDOFF.md must still enforce restamping."""

    def _init_repo_with_legacy_handoff(self, root: Path, content: str) -> str:
        def git(*args: str) -> str:
            return subprocess.check_output(["git", "-C", str(root), *args], text=True, timeout=60).strip()

        git("init", "-b", "main")
        git("config", "user.name", "Handoff Test")
        git("config", "user.email", "handoff@example.invalid")
        legacy = root / "docs" / "HANDOFF.md"
        legacy.parent.mkdir(parents=True, exist_ok=True)
        legacy.write_text(content, encoding="utf8")
        git("add", "docs/HANDOFF.md")
        git("commit", "-m", "initial")
        return git("rev-parse", "HEAD")

    def test_pure_rename_without_content_edit_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            content = doc(f"> verified against `{SHA}`.")
            self._init_repo_with_legacy_handoff(root, content)
            (root / "docs" / "dev").mkdir(parents=True, exist_ok=True)
            subprocess.check_call(["git", "-C", str(root), "mv", "docs/HANDOFF.md", "docs/dev/HANDOFF.md"], timeout=60)
            self.assertFalse(handoff_modified_without_restamp(content, SHA, cwd=root))

    def test_rename_plus_edit_without_restamp_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            content = doc(f"> verified against `{SHA}`.")
            self._init_repo_with_legacy_handoff(root, content)
            (root / "docs" / "dev").mkdir(parents=True, exist_ok=True)
            subprocess.check_call(["git", "-C", str(root), "mv", "docs/HANDOFF.md", "docs/dev/HANDOFF.md"], timeout=60)
            edited = content + "\nupdated frontier\n"
            (root / "docs" / "dev" / "HANDOFF.md").write_text(edited, encoding="utf8")
            self.assertTrue(handoff_modified_without_restamp(edited, SHA, cwd=root))

    def test_rename_plus_edit_with_restamp_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            content = doc(f"> verified against `{SHA}`.")
            head_sha = self._init_repo_with_legacy_handoff(root, content)
            (root / "docs" / "dev").mkdir(parents=True, exist_ok=True)
            subprocess.check_call(["git", "-C", str(root), "mv", "docs/HANDOFF.md", "docs/dev/HANDOFF.md"], timeout=60)
            edited = content.replace(SHA, head_sha) + "\nupdated frontier\n"
            (root / "docs" / "dev" / "HANDOFF.md").write_text(edited, encoding="utf8")
            self.assertFalse(handoff_modified_without_restamp(edited, head_sha, cwd=root))


if __name__ == "__main__":
    unittest.main()
