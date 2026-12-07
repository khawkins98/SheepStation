#!/usr/bin/env python3
"""Run-provenance contract for boot-signature.sh (#1357, from #1351).

WHY THIS SUITE EXISTS. #1351 was diagnosable only because ten archived boots happened
to carry enough incidental detail to reconstruct build identity by hand: a ten-commit
walk to prove that four different `binary_md5`s were ONE `SheepShaver/src` tree, and a
read of launch lines to find a `NS_VM_PAGE_CENSUS=1` difference between two campaigns.
The harness must answer both directly. These tests pin the two answers:

  * `src_tree_hash` is equal for two runs of the same source tree even when their
    binaries differ (the normal case -- the build is not bit-reproducible), and
  * the instrument delta between two runs is reported KEY BY KEY, not as "the hashes
    differ", and does not move when only HOME / the run directory move.

The `--self-test` inside boot-signature.sh covers the SIGN side against live git
repositories; this module covers the COMPARE side against synthetic launch records,
which is how an agent actually meets the question (two archived evidence directories,
one of them possibly written before #1357 existed).
"""

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
SCRIPT = TOOLS / "boot-signature.sh"


def compare(dir_a: Path, dir_b: Path) -> str:
    proc = subprocess.run(
        [str(SCRIPT), "--compare", str(dir_a), str(dir_b)],
        capture_output=True, text=True, check=True, timeout=120,
    )
    return proc.stdout


def sign(*args: str, env=None) -> dict:
    """Run sign mode and return the [BOOT-SIG-COMPONENT] fields as a dict."""
    proc = subprocess.run(
        [str(SCRIPT), *args], capture_output=True, text=True, check=True, env=env, timeout=120)
    out = {}
    for line in proc.stdout.splitlines():
        prefix = "[BOOT-SIG-COMPONENT] "
        if line.startswith(prefix):
            key, _, value = line[len(prefix):].partition("=")
            out[key] = value
    return out


def write_launch(root: Path, name: str, **fields: str) -> Path:
    run = root / name
    run.mkdir(parents=True)
    (run / "launch").write_text(
        "".join(f"{k}={v}\n" for k, v in fields.items()), encoding="utf-8")
    return run


class SameCodeVerdict(unittest.TestCase):
    """The question binary_md5 answers WRONGLY."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        self.addCleanup(self._tmp.cleanup)
        # The real values from #1351: one tree, two of its four binaries.
        self.tree_old = "7320dff4109b76024341cf4d83b1382eb200b383"
        self.tree_new = "c492885f92875457778ab2f500e563202df19cd5"

    def test_different_binaries_same_tree_read_as_same_code(self):
        a = write_launch(self.root, "b3", boot_sig="aaaaaaaaaaaa",
                         binary_md5="69f5a75f" + "0" * 24, env="NS_A=1",
                         src_tree_hash=self.tree_old, src_tree_dirty="no")
        b = write_launch(self.root, "b6", boot_sig="bbbbbbbbbbbb",
                         binary_md5="e685748a" + "0" * 24, env="NS_A=1",
                         src_tree_hash=self.tree_old, src_tree_dirty="no")
        out = compare(a, b)
        self.assertIn(f"SAME CODE: src_tree_hash={self.tree_old}", out)
        self.assertIn("not bit-reproducible", out)
        self.assertIn("LIMITED: legacy comparison covers SheepShaver/src only", out)
        # ...and the aggregate verdict still reports the launches as different, because
        # they ARE different launches. The two verdicts must not be conflated.
        self.assertIn("MISMATCH", out)

    def test_different_trees_read_as_different_code(self):
        a = write_launch(self.root, "old", boot_sig="aaaaaaaaaaaa",
                         binary_md5="e685748a" + "0" * 24,
                         src_tree_hash=self.tree_old, src_tree_dirty="no")
        b = write_launch(self.root, "new", boot_sig="bbbbbbbbbbbb",
                         binary_md5="012d5b92" + "0" * 24,
                         src_tree_hash=self.tree_new, src_tree_dirty="no")
        out = compare(a, b)
        self.assertIn("DIFFERENT CODE", out)
        self.assertIn(self.tree_old, out)
        self.assertIn(self.tree_new, out)

    def test_pre_1357_record_says_unrecorded_not_same(self):
        """An archived boot has no src_tree_hash. That is a third state, and the tool
        must say so rather than fall back to the field that answers wrongly."""
        a = write_launch(self.root, "archived", boot_sig="aaaaaaaaaaaa",
                         binary_md5="69f5a75f" + "0" * 24)
        b = write_launch(self.root, "today", boot_sig="aaaaaaaaaaaa",
                         binary_md5="69f5a75f" + "0" * 24,
                         src_tree_hash=self.tree_new, src_tree_dirty="no")
        out = compare(a, b)
        self.assertIn("SAME CODE: UNRECORDED", out)
        self.assertNotIn("DIFFERENT CODE", out)

    def test_dirty_tree_is_flagged(self):
        """#1340's b3/b4 ran a patch that was never committed. A hash alone would look
        authoritative; the warning is what stops a reader trusting `git show` on it."""
        a = write_launch(self.root, "dirty", boot_sig="aaaaaaaaaaaa",
                         src_tree_hash=self.tree_old, src_tree_dirty="yes")
        b = write_launch(self.root, "clean", boot_sig="aaaaaaaaaaaa",
                         src_tree_hash=self.tree_old, src_tree_dirty="no")
        out = compare(a, b)
        self.assertIn("DIRTY", out)
        self.assertIn("A ran a DIRTY", out)
        self.assertNotIn("B ran a DIRTY", out)


class ExpandedSourceScope(unittest.TestCase):
    """Exercise actual signed fields, including the omitted symlink target (#1382)."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.repo = self.root / "repo"
        src = self.repo / "SheepShaver/src"
        src.mkdir(parents=True)
        (self.repo / "shared").mkdir()
        self.shared = self.repo / "shared/driver.cpp"
        self.shared.write_text("int driver() { return 1; }\n")
        (src / "driver.cpp").symlink_to("../../shared/driver.cpp")
        self.binary = self.repo / "SheepShaver/src/SheepShaver"
        self.binary.write_text("synthetic binary, unchanged during source mutations\n")
        (self.repo / ".gitignore").write_text("SheepShaver/src/SheepShaver\n")
        self.git("init", "-q")
        self.git("add", "-A")
        self.git("-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                 "-c", "commit.gpgsign=false", "commit", "-qm", "fixture")

    def git(self, *args):
        return subprocess.check_output(["git", "-C", str(self.repo), *args], text=True, timeout=60).strip()

    def record(self, env=None):
        return sign("--binary", str(self.binary), "--rom", os.devnull, env=env)

    def test_shared_only_mutation_changes_signed_hash_and_comparison(self):
        before = self.record()
        narrow_before = self.git("rev-parse", "HEAD:SheepShaver/src")
        link_before = (self.repo / "SheepShaver/src/driver.cpp").readlink()
        self.shared.write_text("int driver() { return 2; }\n")
        after = self.record()
        self.assertEqual(before["src_tree_scope"], "ss-src-shared-v2")
        self.assertEqual(before["src_tree_from"], "binary-repo")
        self.assertEqual(before["src_tree_dirty"], "no")
        self.assertEqual(after["src_tree_dirty"], "yes")
        self.assertEqual(before["binary_md5"], after["binary_md5"])
        self.assertEqual(narrow_before, self.git("rev-parse", "HEAD:SheepShaver/src"))
        self.assertEqual(link_before, (self.repo / "SheepShaver/src/driver.cpp").readlink())
        self.assertEqual(self.git("diff", "--name-only", "--", "SheepShaver/src"), "")
        self.assertNotEqual(before["src_tree_hash"], after["src_tree_hash"])
        self.assertEqual(self.git("diff", "--cached", "--name-only"), "")
        out = compare(write_launch(self.root, "before", **before),
                      write_launch(self.root, "after", **after))
        self.assertIn("DIFFERENT CODE", out)

    def test_document_and_ignored_binary_do_not_change_source_hash(self):
        before = self.record()
        (self.repo / "README.md").write_text("unrelated documentation\n")
        self.binary.write_text("different binary bytes\n")
        after = self.record()
        self.assertEqual(before["src_tree_hash"], after["src_tree_hash"])
        self.assertEqual(after["src_tree_dirty"], "no")
        self.assertNotEqual(before["binary_md5"], after["binary_md5"])
        out = compare(write_launch(self.root, "before", **before),
                      write_launch(self.root, "after", **after))
        self.assertIn("SAME CODE: src_tree_hash=", out)

    def test_untracked_and_deleted_shared_inputs_are_hashed(self):
        before = self.record()
        extra = self.repo / "shared/extra.h"
        extra.write_text("#define EXTRA 1\n")
        added = self.record()
        self.assertNotEqual(before["src_tree_hash"], added["src_tree_hash"])
        extra.unlink()
        self.shared.unlink()
        deleted = self.record()
        self.assertNotEqual(before["src_tree_hash"], deleted["src_tree_hash"])
        self.assertEqual(deleted["src_tree_dirty"], "yes")

    def test_old_new_and_unknown_future_scopes_are_incomparable(self):
        current = self.record()
        a = write_launch(self.root, "current", **current)
        for name, scope in [("legacy", None), ("future", "ss-src-v99")]:
            with self.subTest(scope=scope):
                other = dict(current)
                if scope is None:
                    other.pop("src_tree_scope")
                else:
                    other["src_tree_scope"] = scope
                b = write_launch(self.root, name, **other)
                out = compare(a, b)
                self.assertIn("SAME CODE: UNKNOWN -- incomparable source scopes", out)
                self.assertNotIn("SAME CODE: src_tree_hash=", out)
                self.assertNotIn("DIFFERENT CODE", out)
        future = dict(current, src_tree_scope="ss-src-v99")
        out = compare(write_launch(self.root, "future1", **future),
                      write_launch(self.root, "future2", **future))
        self.assertIn("UNKNOWN -- incomparable source scopes", out)

    def test_failed_worktree_read_does_not_certify_committed_head(self):
        before = self.record()
        self.shared.write_text("int driver() { return 99; }\n")
        shimdir = self.root / "shim"
        shimdir.mkdir()
        witness = self.root / "blocked-add"
        real_git = shutil.which("git")
        self.assertIsNotNone(real_git)
        shim = shimdir / "git"
        shim.write_text(
            "#!/bin/sh\n"
            "for arg in \"$@\"; do\n"
            "  if [ \"$arg\" = add ]; then\n"
            f"    printf 'blocked\\n' >> {shlex.quote(str(witness))}\n"
            "    exit 73\n"
            "  fi\n"
            "done\n"
            f"exec {shlex.quote(real_git)} \"$@\"\n")
        shim.chmod(0o755)
        env = dict(os.environ, PATH=str(shimdir) + os.pathsep + os.environ["PATH"])
        failed1 = self.record(env=env)
        failed2 = self.record(env=env)
        self.assertEqual(witness.read_text().splitlines(), ["blocked", "blocked"])
        self.assertEqual(failed1["src_tree_scope"], before["src_tree_scope"])
        self.assertEqual(failed1["src_tree_hash"], "unknown")
        self.assertEqual(failed1["src_tree_dirty"], "unknown")
        out = compare(write_launch(self.root, "failed1", **failed1),
                      write_launch(self.root, "failed2", **failed2))
        self.assertIn("UNKNOWN -- source hash unavailable", out)
        self.assertNotIn("SAME CODE: src_tree_hash=", out)
        self.assertNotIn("DIFFERENT CODE", out)
        # The mutation is real: without the failing git-add shim it is measurable.
        self.assertNotEqual(before["src_tree_hash"], self.record()["src_tree_hash"])

    def test_versioned_record_without_origin_is_unknown(self):
        record = self.record()
        record.pop("src_tree_from")
        out = compare(write_launch(self.root, "missing-origin1", **record),
                      write_launch(self.root, "missing-origin2", **record))
        self.assertIn("SAME CODE: UNKNOWN -- src_tree_from=absent/absent", out)
        self.assertNotIn("SAME CODE: src_tree_hash=", out)

    def test_unavailable_hash_is_not_same_code(self):
        missing = dict(self.record(), src_tree_hash="unknown")
        out = compare(write_launch(self.root, "missing1", **missing),
                      write_launch(self.root, "missing2", **missing))
        self.assertIn("UNKNOWN -- source hash unavailable", out)


class SameBuildVerdict(unittest.TestCase):
    """#1957: binary_build_id answers "same build?" where binary_md5 differs only by path."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        self.addCleanup(self._tmp.cleanup)
        self.bid = "macho-loaded-v1:" + "ab" * 32

    def test_same_build_id_different_md5_is_same_build(self):
        out = compare(
            write_launch(self.root, "a", boot_sig="aaaaaaaaaaaa", binary_md5="1" * 32,
                         binary_build_id=self.bid),
            write_launch(self.root, "b", boot_sig="bbbbbbbbbbbb", binary_md5="2" * 32,
                         binary_build_id=self.bid))
        self.assertIn(f"SAME BUILD: binary_build_id={self.bid} on both", out)
        self.assertIn("binary_md5 differs: debug-map paths", out)

    def test_different_build_id_is_different_build(self):
        other = "macho-loaded-v1:" + "cd" * 32
        out = compare(
            write_launch(self.root, "a", binary_build_id=self.bid),
            write_launch(self.root, "b", binary_build_id=other))
        self.assertIn(f"DIFFERENT BUILD: binary_build_id {self.bid} vs {other}", out)

    def test_absent_or_unmeasured_is_unrecorded_never_same(self):
        for b_fields in ({}, {"binary_build_id": "unmeasured"}):
            with self.subTest(b_fields):
                root = Path(tempfile.mkdtemp(dir=self.root))
                out = compare(write_launch(root, "a", binary_build_id="unmeasured"),
                              write_launch(root, "b", **b_fields))
                self.assertIn("SAME BUILD: UNRECORDED", out)
                self.assertNotIn("SAME BUILD: binary_build_id", out)


class InstrumentDelta(unittest.TestCase):
    """#1351's env difference, reported as a delta instead of reconstructed by hand."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        self.addCleanup(self._tmp.cleanup)

    def test_names_the_knob_that_differs(self):
        a = write_launch(
            self.root, "campaign1340", boot_sig="aaaaaaaaaaaa",
            env=("NS_TERM_DUMP=1 NS_VM_SELECTOR_CENSUS=1 NS_VM_PAGE_CENSUS=1 "
                 "HOME=/tmp/ss-slots/slot1/runs/a NS_JIT_DIAG_LOG=/tmp/a/jit_diag.log"))
        b = write_launch(
            self.root, "campaign1352", boot_sig="bbbbbbbbbbbb",
            env=("NS_TERM_DUMP=1 NS_VM_SELECTOR_CENSUS=1 "
                 "HOME=/tmp/ss-slots/slot2/runs/b NS_JIT_DIAG_LOG=/tmp/b/jit_diag.log"))
        out = compare(a, b)
        self.assertIn("INSTRUMENT DELTA", out)
        self.assertIn("only in A: NS_VM_PAGE_CENSUS=1", out)
        # The two isolation coordinates differ in every pair of runs ever launched; if
        # they showed up here the delta would be noise and nobody would read it.
        self.assertNotIn("NS_JIT_DIAG_LOG", out.split("INSTRUMENT DELTA")[1])
        self.assertNotIn("HOME=", out.split("INSTRUMENT DELTA")[1])

    def test_same_instruments_different_slots_is_not_a_delta(self):
        a = write_launch(
            self.root, "slot1", boot_sig="aaaaaaaaaaaa",
            env=("NS_VM_SELECTOR_CENSUS=1 HOME=/tmp/ss-slots/slot1/runs/a "
                 "NS_JIT_DIAG_LOG=/tmp/ss-slots/slot1/runs/a/jit_diag.log "
                 "NS_WINDOW_TITLE=slot 1"))
        b = write_launch(
            self.root, "slot2", boot_sig="bbbbbbbbbbbb",
            env=("NS_VM_SELECTOR_CENSUS=1 HOME=/tmp/ss-slots/slot2/runs/b "
                 "NS_JIT_DIAG_LOG=/tmp/ss-slots/slot2/runs/b/jit_diag.log "
                 "NS_WINDOW_TITLE=slot 2"))
        out = compare(a, b)
        self.assertIn("SAME INSTRUMENTS", out)


class SignSide(unittest.TestCase):
    """The two properties the sign side must hold in THIS checkout."""

    def test_binary_at_the_repo_path_does_not_enter_the_tree_hash(self):
        """The emulator binary lives INSIDE SheepShaver/src (src/Unix/SheepShaver) and is
        gitignored there. If that ignore ever went away, every rebuild would move
        src_tree_hash and the field would answer "same code?" with the same wrong answer
        binary_md5 gives today."""
        ignored = subprocess.run(
            ["git", "check-ignore", "-q", "SheepShaver/src/Unix/SheepShaver"],
            cwd=TOOLS.parents[1], timeout=60)
        self.assertEqual(ignored.returncode, 0,
                         "SheepShaver/src/Unix/SheepShaver is no longer gitignored: "
                         "the built binary would now be inside src_tree_hash")

    def test_tracked_source_symlinks_stay_within_declared_scope(self):
        """A new compiled symlink target outside v2 requires a scope review/version."""
        repo = TOOLS.parents[1]
        entries = subprocess.check_output(
            ["git", "ls-files", "--stage", "-z", "SheepShaver/src"], cwd=repo, timeout=60)
        roots = [(repo / "SheepShaver/src").resolve(), (repo / "shared").resolve()]
        links = []
        for entry in entries.split(b"\0"):
            if not entry.startswith(b"120000 "):
                continue
            path = os.fsdecode(entry.split(b"\t", 1)[1])
            target = (repo / path).resolve()
            links.append(path)
            self.assertTrue(any(target.is_relative_to(root) for root in roots),
                            f"{path} resolves outside ss-src-shared-v2: {target}")
        self.assertTrue(links, "scope audit must exercise real source symlinks")

    def test_script_self_test_passes(self):
        """boot-signature.sh --self-test asserts the SIGN side against live git repos
        (same tree + two binaries, a different tree, a dirty tree). It was reachable from
        no runner before #1357, which is how a provenance tool ends up with a provenance
        gap; this is the wire."""
        proc = subprocess.run([str(SCRIPT), "--self-test"],
                              capture_output=True, text=True, timeout=120)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("same tree + different binaries", proc.stdout)

    def test_instrument_hash_ignores_home_and_run_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            a = sign("--binary", os.devnull, "--rom", os.devnull,
                     "--run-dir", f"{tmp}/a",
                     "--env-item", f"HOME={tmp}/a",
                     "--env-item", "NS_VM_SELECTOR_CENSUS=1",
                     "--env-item", f"NS_M18_DUMP_DIR={tmp}/a/dump")
            b = sign("--binary", os.devnull, "--rom", os.devnull,
                     "--run-dir", f"{tmp}/b",
                     "--env-item", f"HOME={tmp}/b",
                     "--env-item", "NS_VM_SELECTOR_CENSUS=1",
                     "--env-item", f"NS_M18_DUMP_DIR={tmp}/b/dump")
        self.assertEqual(a["instr_env_hash"], b["instr_env_hash"])
        self.assertNotEqual(a["instr_env_hash"], "")


if __name__ == "__main__":
    unittest.main()
