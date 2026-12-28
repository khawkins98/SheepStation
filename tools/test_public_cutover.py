"""Unit tests for tools/public_cutover.py on small synthetic upstream and source repos.

No network: the "upstreams" are local repositories reached by file:// URL, and the
private source has a local bare repo as its `origin`.  The source deliberately carries
the three traps the 2026-12-03 rehearsal hit (#3646): a force-tracked file that
.gitignore matches, a private tag, and a HANDOFF marker naming a private commit.
"""
import contextlib
import importlib.util
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("public_cutover", HERE / "public_cutover.py")
pc = importlib.util.module_from_spec(spec)
# Python 3.12 dataclasses resolve postponed annotations through sys.modules.
sys.modules[spec.name] = pc
spec.loader.exec_module(pc)

ENV = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
ENV.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
           GIT_AUTHOR_NAME="Fixture", GIT_AUTHOR_EMAIL="fixture@example.invalid",
           GIT_COMMITTER_NAME="Fixture", GIT_COMMITTER_EMAIL="fixture@example.invalid")
AUTHOR = ["--author-name", "Test Maintainer", "--author-email", "maint@example.invalid"]
# Split so this shipped file never contains the banner it tests for.
BANNER = "MOVED TO THE PRIVATE " + "MAINTAINER REPOSITORY"
# Private source commits carry a HANDOFF freshness checker; this repository retired its copy.
# The fixture ships this small one, so the test still proves that the stamped marker names a
# commit in the built history. It does not test the full private checker's banner rules.
FRESHNESS = '''import re, subprocess, sys
text = open("docs/dev/HANDOFF.md", encoding="utf-8").read()
marker = re.search(r"<!-- RIGHT-NOW-VERIFIED-AT: ([0-9a-f]{40}) -->", text)
if not marker:
    sys.exit("no RIGHT-NOW-VERIFIED-AT marker")
sys.exit(subprocess.run(["git", "merge-base", "--is-ancestor", marker.group(1), "HEAD"]).returncode)
'''


def git(repo: Path, *args: str) -> str:
    return subprocess.run(["git", "-c", "init.defaultBranch=main", "-C", str(repo), *args], env=ENV,
                          check=True, capture_output=True, text=True, timeout=120).stdout.strip()


def write(root: Path, rel: str, text: str, mode: int | None = None) -> None:
    p = root / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)
    if mode:
        p.chmod(mode)


def commit_all(repo: Path, msg: str) -> str:
    git(repo, "add", "-A", "-f")
    git(repo, "commit", "-q", "-m", msg)
    return git(repo, "rev-parse", "HEAD")


class Fixture:
    """Upstream lineage (A -> B), a cherry-pick donor (A -> P), a witness (A -> K), and a source."""

    def __init__(self, root: Path, conflict: bool = False):
        self.root = root
        lineage = root / "lineage"
        lineage.mkdir()
        git(lineage, "init", "-q")
        write(lineage, "README", "upstream\n")
        write(lineage, "slirp.c", "int buf[1];\n")
        self.a = commit_all(lineage, "A: root")
        donor = root / "donor"
        git(root, "clone", "-q", str(lineage), str(donor))
        write(lineage, "other.c", "x\n")
        if conflict:
            write(lineage, "slirp.c", "int buf[3];\n")
        self.base = commit_all(lineage, "B: base")
        git(lineage, "tag", "v1.0.0")            # an upstream tag that must NOT follow
        self.base_tree = git(lineage, "rev-parse", "HEAD^{tree}")
        write(donor, "slirp.c", "int buf[2];\n")
        self.pick = commit_all(donor, "Fix potential buffer overflows")
        witness = root / "witness"
        git(root, "clone", "-q", str(lineage), str(witness))
        git(witness, "reset", "-q", "--hard", self.a)
        write(witness, "k.c", "k\n")
        commit_all(witness, "K: witness")

        self.origin = root / "origin.git"
        git(root, "init", "-q", "--bare", str(self.origin))
        src = self.src = root / "src"
        git(root, "clone", "-q", str(self.origin), str(src))
        write(src, ".gitignore", "*.log\n")
        write(src, "fixture.log", "force-tracked\n")
        write(src, "run.sh", "#!/bin/sh\n", 0o755)
        os.symlink("run.sh", src / "link.sh")
        write(src, "docs/archive/old.md", BANNER + "\n")
        write(src, "tools/check_handoff_freshness.py", FRESHNESS)
        write(src, "tools/ok.py", "print('ok')\n")
        self.private_first = commit_all(src, "private first")
        write(src, "docs/dev/HANDOFF.md",
              f"# Handoff\n<!-- RIGHT-NOW-VERIFIED-AT: {self.private_first} -->\n\n"
              f"> verified against `{self.private_first}`.\n> ```\n"
              f"> git log --oneline {self.private_first[:9]}..origin/main\n> ```\n\n"
              f"## RIGHT NOW\n\nEvidence at {self.private_first}.\n\n## Background\n")
        self.write_manifest()
        self.source = commit_all(src, "private second")
        git(src, "tag", "v1.0.0-private")
        git(src, "push", "-q", "origin", "main")

    def manifest(self, **over) -> str:
        url = lambda name: f"file://{self.root / name}"
        cfg = dict(lineage_url=url("lineage"), lineage_base=self.base, lineage_base_tree=self.base_tree,
                   pick_url=url("donor"), pick=self.pick, witness_url=url("witness"))
        cfg.update(over)
        return f"""
[export]
archive_url = "https://example.invalid/private"
forbidden_text = ["{BANNER[:-1]}\\u0059"]

[checks]
commands = [["python3", "tools/ok.py"]]

[[exclude]]
reason = "archive"
paths = ["docs/archive/"]

[cutover]
project = "Fixture"
source_repo = "example/private"
lineage_until = "2026-06"
lineage_url = "{cfg['lineage_url']}"
lineage_base = "{cfg['lineage_base']}"
lineage_base_tree = "{cfg['lineage_base_tree']}"

[[cutover.cherry_pick]]
url = "{cfg['pick_url']}"
commit = "{cfg['pick']}"

[[cutover.merge_base]]
name = "witness"
url = "{cfg['witness_url']}"
ref = "HEAD"
"""

    def write_manifest(self, **over) -> Path:
        write(self.src, "tools/public-export.toml", self.manifest(**over))
        return self.src / "tools/public-export.toml"


def run(argv) -> tuple[int, str, str]:
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            rc = pc.main(argv)
        except SystemExit as e:
            rc = e.code
    return rc, out.getvalue(), err.getvalue()


class CutoverTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="test-cutover-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def fixture(self, **kw) -> Fixture:
        return Fixture(self.tmp, **kw)

    def cutover(self, f: Fixture, *extra: str, out: str = "public", local: bool = True):
        flag = ["--allow-local-upstream"] if local else []
        return run(["--repo", str(f.src), "--out", str(self.tmp / out), *AUTHOR, *flag, *extra])

    def test_full_build(self):
        f = self.fixture()
        rc, out, err = self.cutover(f)          # no --date: defaults to the source commit's
        self.assertEqual(rc, 0, err + out)
        repo = self.tmp / "public"
        files = git(repo, "ls-files").split("\n")
        # Trap 1: the ignored-but-tracked file survived; modes and symlinks too.
        self.assertIn("fixture.log", files)
        self.assertNotIn("docs/archive/old.md", files)
        stage = git(repo, "ls-files", "-s", "run.sh", "link.sh")
        self.assertIn("100755", stage)
        self.assertIn("120000", stage)
        # Trap 2: no tags (neither upstream's nor the private one), no remotes, only main.
        self.assertEqual(git(repo, "tag"), "")
        self.assertEqual(git(repo, "remote"), "")
        self.assertEqual(git(repo, "for-each-ref", "--format=%(refname)"), "refs/heads/main")
        self.assertNotEqual(subprocess.run(["git", "-C", str(repo), "cat-file", "-e", f.source],
                                           env=ENV, timeout=120).returncode, 0)
        # Shape: base -> pick -> import -> stamp; identity only from the arguments.
        self.assertEqual(git(repo, "rev-list", "--count", f"{f.base}..main"), "3")
        who = "Test Maintainer <maint@example.invalid>"
        for rev in ("HEAD", "HEAD^"):
            self.assertEqual(git(repo, "log", "-1", "--format=%an <%ae>|%cn <%ce>", rev), f"{who}|{who}")
        src_date = git(f.src, "log", "-1", "--format=%ct", f.source)
        for rev in ("HEAD", "HEAD^", "HEAD~2"):           # cherry-pick committer included
            self.assertEqual(git(repo, "log", "-1", "--format=%ct", rev), src_date)
        imp = git(repo, "rev-parse", "HEAD^")
        msg = git(repo, "log", "-1", "--format=%B", imp)
        self.assertIn(f.source, msg)
        self.assertIn("example/private", msg)
        self.assertIn("before 2026-06", msg)
        self.assertNotRegex(msg, r"(?i)co-authored-by|claude")
        # The import is the export verbatim: its HANDOFF still names the private stamp.
        self.assertIn(f"RIGHT-NOW-VERIFIED-AT: {f.private_first}",
                      git(repo, "show", f"{imp}:docs/dev/HANDOFF.md"))
        self.assertEqual(git(repo, "diff", "--name-only", "HEAD^", "HEAD"), "docs/dev/HANDOFF.md")
        # Trap 3: the stamp commit names the import, and the banner says so truthfully.
        handoff = (repo / "docs/dev/HANDOFF.md").read_text()
        self.assertIn(f"RIGHT-NOW-VERIFIED-AT: {imp}", handoff)
        self.assertIn(f"RIGHT-NOW-IMPORTED-FROM: {f.source} {f.private_first}", handoff)
        self.assertIn(f"private development state at\n> `{f.source}`, imported in `{imp}`", handoff)
        self.assertIn(f"git log --oneline {imp}..origin/main", handoff)
        self.assertIn(f"verified against `{f.private_first}`", handoff)   # prose stays true
        self.assertIn(f"Evidence at {f.private_first}", handoff)          # body untouched
        fresh = subprocess.run(["python3", "tools/check_handoff_freshness.py"], cwd=repo, env=ENV,
                               capture_output=True, text=True, timeout=120)
        self.assertEqual(fresh.returncode, 0, fresh.stderr)
        summary = json.loads((self.tmp / "public.cutover-summary.json").read_text())
        self.assertEqual(summary["files"]["export"], summary["files"]["committed"])
        self.assertIn("witness", summary["merge_bases"])
        self.assertIn("push origin main", out)

    def test_same_inputs_give_identical_shas(self):
        f = self.fixture()
        shas = []
        for n, extra in enumerate([(), (), ("--date", "2027-01-01T00:00:00Z")]):
            rc, _, err = self.cutover(f, *extra, out=f"run{n}")
            self.assertEqual(rc, 0, err)
            shas.append(git(self.tmp / f"run{n}", "rev-list", "main", "-3"))
        self.assertEqual(shas[0], shas[1])         # default date is the source's, not "now"
        self.assertNotEqual(shas[0], shas[2])      # --date really feeds every new commit
        self.assertNotIn(shas[0].split()[2], shas[2])

    def test_local_upstream_needs_flag(self):
        f = self.fixture()
        rc, _, err = self.cutover(f, "--dry-run", local=False)
        self.assertEqual(rc, 2)
        self.assertIn("--allow-local-upstream", err)
        m = f.write_manifest(lineage_url=str(self.tmp / "lineage"))   # a bare path: never
        rc, _, err = self.cutover(f, "--manifest", str(m), "--dry-run")
        self.assertEqual(rc, 2)

    def test_author_required_no_default(self):
        f = self.fixture()
        rc, _, _ = run(["--repo", str(f.src), "--out", str(self.tmp / "x")])
        self.assertEqual(rc, 2)
        rc, _, err = run(["--repo", str(f.src), "--out", str(self.tmp / "x"),
                          "--author-name", "Claude", "--author-email", "a@b.c"])
        self.assertEqual(rc, 2)
        self.assertIn("assistant", err)

    def test_dry_run_writes_nothing(self):
        f = self.fixture()
        rc, out, err = self.cutover(f, "--dry-run")
        self.assertEqual(rc, 0, err)
        self.assertIn("DRY RUN", out)
        self.assertFalse((self.tmp / "public").exists())

    def test_unpushed_source_refused(self):
        f = self.fixture()
        write(f.src, "late.txt", "x\n")
        commit_all(f.src, "unpushed")
        rc, _, err = self.cutover(f, "--rev", "HEAD")
        self.assertEqual(rc, 2)
        self.assertIn("not on any origin/ branch", err)

    def test_private_url_refused(self):
        f = self.fixture()
        m = f.write_manifest(lineage_url=f"file://{f.origin}")
        rc, _, err = self.cutover(f, "--manifest", str(m))
        self.assertEqual(rc, 2)
        self.assertIn("private source repository", err)

    def test_wrong_base_tree_fails(self):
        f = self.fixture()
        m = f.write_manifest(lineage_base_tree="0" * 40)
        rc, _, err = self.cutover(f, "--manifest", str(m))
        self.assertEqual(rc, 1)
        self.assertIn("lineage base tree", err)

    def test_conflicting_cherry_pick_fails(self):
        f = self.fixture(conflict=True)
        rc, _, err = self.cutover(f)
        self.assertEqual(rc, 1)
        self.assertIn("did not apply cleanly", err)

    def test_checker_importing_local_module_leaves_no_pyc(self):
        # Regression (#3646): Python checkers that import local modules must not
        # write __pycache__/*.pyc into the export or built repo.
        f = self.fixture()
        write(f.src, ".gitignore", "*.log\n__pycache__/\n*.pyc\n")
        write(f.src, "tools/helper.py", "VALUE = 'ok'\n")
        write(f.src, "tools/ok.py", "import helper\nprint(helper.VALUE)\n")
        commit_all(f.src, "checker imports local module")
        git(f.src, "push", "-q", "origin", "main")
        rc, _, err = self.cutover(f)
        self.assertEqual(rc, 0, err)
        pub = self.tmp / "public"
        self.assertEqual(list(pub.rglob("*.pyc")), [])
        self.assertEqual(list(pub.rglob("__pycache__")), [])
        self.assertEqual(git(pub, "status", "--porcelain", "--ignored"), "")

    def test_missing_handoff_marker_fails_closed(self):
        f = self.fixture()
        write(f.src, "docs/dev/HANDOFF.md", "# Fresh public handoff without marker\n")
        commit_all(f.src, "drop handoff marker")
        git(f.src, "push", "-q", "origin", "main")
        rc, _, err = self.cutover(f)
        self.assertEqual(rc, 1)
        self.assertIn("RIGHT-NOW-VERIFIED-AT", err)

    def test_source_without_handoff_makes_no_stamp_commit(self):
        f = self.fixture()
        for rel in ("docs/dev/HANDOFF.md", "tools/check_handoff_freshness.py"):
            (f.src / rel).unlink()
        commit_all(f.src, "retire handoff")
        git(f.src, "push", "-q", "origin", "main")
        rc, _, err = self.cutover(f)
        self.assertEqual(rc, 0, err)
        self.assertEqual(git(self.tmp / "public", "rev-list", "--count", f"{f.base}..main"), "2")


class HelperTest(unittest.TestCase):
    def test_stamp_keeps_prose_and_repoints_git_log(self):
        old, imp, src = "a1b2c3d4" * 5, "f" * 39 + "0", "c" * 39 + "9"
        text = (f"# H\n<!-- RIGHT-NOW-VERIFIED-AT: {old} -->\n\n> verified against `{old[:9]}`.\n"
                f"> git log --oneline {old}..origin/main\n\n## RIGHT NOW\n{old}\n")
        got, was = pc.stamp_handoff(text, imp, src)
        self.assertEqual(was, old)
        self.assertIn(f"RIGHT-NOW-VERIFIED-AT: {imp} -->", got)
        self.assertIn(f"RIGHT-NOW-IMPORTED-FROM: {src} {old} -->", got)
        self.assertIn(f"`{src}`, imported in `{imp}`", got)
        self.assertIn(f"verified against `{old[:9]}`", got)
        self.assertIn(f"git log --oneline {imp}..origin/main", got)
        self.assertTrue(got.endswith(f"## RIGHT NOW\n{old}\n"))
        self.assertEqual(pc.stamp_handoff("no marker", imp, src), ("no marker", None))

    def test_compare_trees_reports_dropped_file(self):
        want = {"a": ("100644", "1"), "b.log": ("100644", "2"), "x": ("100755", "3")}
        have = {"a": ("100644", "1"), "x": ("100644", "3")}
        problems = pc.compare_trees(want, have)
        self.assertTrue(any("b.log" in p and "missing" in p for p in problems))
        self.assertTrue(any("mode" in p for p in problems))

    def test_forbidden_trailers(self):
        for msg in ("x\n\nCo-Authored-By: Claude <noreply@anthropic.com>\n",
                    "x\n\nClaude-Session: https://claude.ai/code/abc\n",
                    "x\n\nGenerated with [Claude Code](https://claude.com)\n"):
            with self.assertRaises(pc.VerifyError):
                pc.check_message(msg)
        pc.check_message("Fix potential buffer overflows\n\n(cherry picked from commit abc)\n")
        with self.assertRaises(pc.VerifyError):
            pc.check_message("café\n", ascii_only=True)

    def test_norm_url(self):
        same = {pc.norm_url(u) for u in ("git@github.com:Owner/Repo.git",
                                         "https://github.com/owner/repo",
                                         "ssh://git@github.com/owner/repo.git/")}
        self.assertEqual(same, {"github.com/owner/repo"})


if __name__ == "__main__":
    unittest.main()
