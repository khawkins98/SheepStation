#!/usr/bin/env python3
"""Pin the window-title label chain (#849): --label -> NS_WINDOW_TITLE -> the title bar.

Every SheepShaver window used to open with the same generic title, so several concurrent
boots (two slots, an e2e run, the user's own instance) were indistinguishable on screen —
you could not tell which window was which, or why it had been booted. `ss-slot-boot.sh`
already knew: it recorded a `--label` in the lease and in RUNDIR/launch, and then dropped it.

Two halves are pinned here, because either alone is a silent no-op:
  1. the EMULATOR reads NS_WINDOW_TITLE (all SDL backends, with the same precedence), and the
     periodic JIT-stats refresh goes back through set_window_name() so the title survives it;
  2. the WRAPPER emits NS_WINDOW_TITLE from the label, and — the part worth a test — declines
     to when the caller has already said what the title should be.

Offline: source inspection plus `ss-slot-boot.sh --print-resolved`, which is a pure config
query. Nothing is launched, no emulator binary is required.

Run: python3 -m unittest test_window_title   (from SheepShaver/tools/)
"""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
REPO = TOOLS.parents[1]
SLOT_BOOT = TOOLS / "ss-slot-boot.sh"
BACKENDS = [
    REPO / "shared/SDL/video_sdl3.cpp",   # default backend
    REPO / "shared/SDL/video_sdl2.cpp",
    REPO / "shared/SDL/video_sdl.cpp",
]


def resolved(*args: str, binary: str = "/bin/echo") -> dict[str, str]:
    """Parse `ss-slot-boot.sh --print-resolved` into its key=value fields.

    The binary defaults to one outside any git checkout, so the title carries no branch field
    and these assertions do not depend on which branch the test happens to run from.
    """
    out = subprocess.run(
        [str(SLOT_BOOT), "--print-resolved", "--binary", binary, *args],
        capture_output=True, text=True, check=True, cwd=str(TOOLS), timeout=120,
    ).stdout
    fields = {}
    for line in out.splitlines():
        if "=" in line:
            key, _, value = line.partition("=")
            fields[key] = value
    return fields


class EmulatorReadsTheEnvTitleCase(unittest.TestCase):
    """The consuming half. A wrapper that exports a title nobody reads is a green no-op."""

    def setUp(self):
        self.sources = {p: p.read_text(encoding="utf-8") for p in BACKENDS}

    def test_every_backend_reads_the_env_title(self):
        for path, text in self.sources.items():
            with self.subTest(backend=path.name):
                self.assertIn('getenv("NS_WINDOW_TITLE")', text,
                              f"{path.name} does not read NS_WINDOW_TITLE — a boot launched "
                              "through that backend would show the generic title")

    def test_env_title_outranks_the_prefs_title_in_every_backend(self):
        # Precedence matters in one direction only: the env is set by the LAUNCHER for this
        # one run, the pref by a config file that may be shared across runs. If the pref won,
        # a template with a `title` line would make every run using it look identical again.
        for path, text in self.sources.items():
            with self.subTest(backend=path.name):
                env_at = text.index('getenv("NS_WINDOW_TITLE")')
                pref_at = text.index('PrefsFindString("title")')
                self.assertLess(env_at, pref_at,
                                f"{path.name}: the prefs title is consulted before the env one")

    def test_empty_env_title_falls_through_to_the_pref(self):
        # NS_WINDOW_TITLE= (exported empty) is how a shell "unsets" a var it cannot delete.
        # Treating "" as a title would blank the window name instead of falling back.
        for path, text in self.sources.items():
            with self.subTest(backend=path.name):
                self.assertIn("*title == '\\0'", text,
                              f"{path.name} does not treat an empty NS_WINDOW_TITLE as unset")

    def test_jit_stats_refresh_reenters_set_window_name(self):
        # The SDL3 backend rewrites the title every ~2 s to append live JIT stats. If that
        # path called SDL_SetWindowTitle directly it would rebuild the name from the built-in
        # string, and the caller's label would vanish a couple of seconds into every boot.
        text = self.sources[REPO / "shared/SDL/video_sdl3.cpp"]
        marker = "ppc_jit_aarch64_get_stats(&blocks"
        self.assertIn(marker, text)
        refresh = text[text.index(marker):text.index(marker) + 900]
        self.assertIn("set_window_name(", refresh)
        self.assertNotIn("SDL_SetWindowTitle(", refresh,
                         "the JIT-stats refresh bypasses set_window_name(); the caller's "
                         "title would be overwritten ~2 s into the boot")


class WrapperEmitsTheLabelCase(unittest.TestCase):
    """The producing half, via --print-resolved (no boot, no binary)."""

    def test_label_becomes_the_window_title(self):
        fields = resolved("--label", "my-experiment")
        self.assertEqual(fields["label"], "my-experiment")
        self.assertIn("NS_WINDOW_TITLE=slot <slot> · #? · my-experiment", fields["env_perslot"])

    def test_title_is_per_slot_so_concurrent_boots_differ(self):
        # The title carries the slot number, which is what makes two boots with the SAME
        # label still tellable apart — and maps a window back to its rundir.
        fields = resolved("--label", "same-name")
        self.assertIn("slot <slot>", fields["env_perslot"],
                      "the title has no slot placeholder; two concurrent boots with the "
                      "default label would show identical titles")

    def test_profile_name_is_the_default_label(self):
        # newworld-product declares no LABEL=, so before #849 it booted as "diag".
        fields = resolved("--profile", "newworld-product")
        self.assertEqual(fields["label"], "newworld-product")
        self.assertIn("NS_WINDOW_TITLE=slot <slot> · #? · newworld-product", fields["env_perslot"])

    def test_explicit_label_beats_the_profile_name(self):
        fields = resolved("--profile", "newworld-product", "--label", "chasing-849")
        self.assertEqual(fields["label"], "chasing-849")
        self.assertIn("· chasing-849", fields["env_perslot"])

    def test_caller_env_suppresses_the_derived_title(self):
        fields = resolved("--label", "ignored", "--env", "NS_WINDOW_TITLE=mine")
        self.assertNotIn("NS_WINDOW_TITLE", fields["env_perslot"])
        self.assertIn("caller", fields["window_title_suppressed"])
        self.assertIn("NS_WINDOW_TITLE=mine", fields["env"])

    def test_unset_drops_the_derived_title(self):
        fields = resolved("--label", "x", "--unset", "NS_WINDOW_TITLE")
        self.assertNotIn("NS_WINDOW_TITLE", fields["env_perslot"])
        self.assertIn("UNSET", fields["window_title_suppressed"])

    def test_a_template_that_sets_title_is_never_overridden(self):
        # Same rule the cdrom merge follows: an explicit choice in a caller-owned template
        # wins over anything the wrapper would otherwise supply.
        with tempfile.TemporaryDirectory() as tmp:
            template = Path(tmp) / "custom.prefs"
            template.write_text("machine newworld\ntitle my own title\n")
            fields = resolved("--label", "x", "--prefs", str(template))
            self.assertNotIn("NS_WINDOW_TITLE", fields["env_perslot"])
            self.assertIn("title", fields["window_title_suppressed"])

    def test_a_template_without_a_title_still_gets_the_label(self):
        # Guards the suppression regex against matching, say, a commented-out `# title ...`
        # or a `titlebar`-ish key and silently disabling the feature for every template user.
        with tempfile.TemporaryDirectory() as tmp:
            template = Path(tmp) / "custom.prefs"
            template.write_text("machine newworld\n# title commented out\nnosound true\n")
            fields = resolved("--label", "kept", "--prefs", str(template))
            self.assertIn("NS_WINDOW_TITLE=slot <slot> · #? · kept", fields["env_perslot"])


class TitleTracesTheRunToItsWorkCase(unittest.TestCase):
    """The label is free text, so `slot 0 · diag` could not be traced to an agent or an issue.
    The wrapper now adds the binary's branch and an issue ref, without the caller's help."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.repo = Path(self._tmp.name) / "wt"
        self.repo.mkdir()
        git = ["git", "-C", str(self.repo), "-c", "user.name=t", "-c", "user.email=t@t"]
        subprocess.run([*git, "init", "-q", "-b", "diag/2104-pointer-chase"], check=True, timeout=60)
        subprocess.run([*git, "commit", "-q", "--allow-empty", "-m", "x"], check=True, timeout=60)
        self.binary = self.repo / "SheepShaver"
        self.binary.write_text("#!/bin/sh\n")
        self.binary.chmod(0o755)
        self.git = git

    def title(self, *args: str) -> str:
        env = resolved(*args, binary=str(self.binary))["env_perslot"]
        return env.split("NS_WINDOW_TITLE=", 1)[1]

    def test_branch_of_the_binarys_checkout_is_appended(self):
        self.assertEqual(self.title("--label", "diag"),
                         "slot <slot> · #2104 · diag/2104-pointer-chase · diag")

    def test_label_ref_beats_the_branch_ref(self):
        # The label is what the agent chose to say about THIS boot; a worktree often hosts
        # probes for a neighbouring issue, so the label's number is the more specific one.
        self.assertEqual(self.title("--label", "i2043-wdef-return-T"),
                         "slot <slot> · #2043 · diag/2104-pointer-chase · i2043-wdef-return-T")

    def test_ref_spellings(self):
        for label, ref in (("see-#1164", "#1164"), ("pr2200-bench", "#2200"),
                           ("i1937-x", "#1937")):
            with self.subTest(label=label):
                self.assertTrue(self.title("--label", label).startswith(f"slot <slot> · {ref} · "))

    def test_bare_numbers_in_a_label_are_not_issues(self):
        # Checked-in profile names set LABEL= to themselves and are full of numbers that are
        # Mac OS versions, dates or timeouts. Showing `#921` for Mac OS 9.2.1 would send an
        # agent to the wrong issue, so a label counts only with an explicit #/i/pr marker.
        subprocess.run([*self.git, "checkout", "-q", "-b", "bench/base-fixture-20260925"],
                       check=True, timeout=60)
        for label in ("newworld-native-atapi-921", "copland-753-boot", "x-2026-09-29",
                      "cap-540", "run-20260924", "heavy-finder-v0227-vmon"):
            with self.subTest(label=label):
                self.assertTrue(self.title("--label", label).startswith("slot <slot> · #? · "))

    def test_bare_number_counts_in_a_branch_only_at_a_segment_start(self):
        subprocess.run([*self.git, "checkout", "-q", "-b", "qemu-922-visual"], check=True, timeout=60)
        self.assertTrue(self.title("--label", "x").startswith("slot <slot> · #? · "))
        subprocess.run([*self.git, "checkout", "-q", "-b", "fix/904-input"], check=True, timeout=60)
        self.assertTrue(self.title("--label", "x").startswith("slot <slot> · #904 · "))

    def test_caller_git_dir_does_not_leak_into_the_branch(self):
        # A launch from inside a git hook exports GIT_DIR, which overrides `git -C`.
        env = dict(os.environ, GIT_DIR=str(self.repo / ".git"))
        out = subprocess.run([str(SLOT_BOOT), "--print-resolved", "--binary", "/bin/echo",
                              "--label", "x"], capture_output=True, text=True, check=True,
                             env=env, timeout=120).stdout
        self.assertIn("NS_WINDOW_TITLE=slot <slot> · #? · x", out)

    def test_detached_head_names_the_commit(self):
        subprocess.run([*self.git, "checkout", "-q", "--detach"], check=True, timeout=60)
        self.assertRegex(self.title("--label", "x"), r" · @[0-9a-f]{7,} · x$")

    def test_binary_outside_a_checkout_has_no_branch_field(self):
        self.assertEqual(resolved("--label", "x")["env_perslot"].split("NS_WINDOW_TITLE=")[1],
                         "slot <slot> · #? · x")


if __name__ == "__main__":
    unittest.main()
