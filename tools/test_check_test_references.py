"""Unit tests for tools/check_test_references.py on small synthetic repositories."""
import contextlib
import importlib.util
import io
import json
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("check_test_references",
                                              HERE / "check_test_references.py")
ctr = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ctr)

MAKEFILE = """\
TEST_TOOLS_CI_MODULES = $(shell awk '{sub(/\\043.*/,"")} NF{print}' mk/test-tools-ci.txt)
test-tools-ci:
\t@cd tools && python3 -m unittest -v $(TEST_TOOLS_CI_MODULES)
check-one:
\t@cd .. && python3 -m unittest discover -s tools -p test_root.py -v
# a comment naming test_commented_gone.py is ignored
glob:
\tpython3 -m unittest discover -s tools -p 'test_*.py'
"""
MANIFEST = """\
# comment naming test_commented_gone should be ignored
test_a
test_b fixture-dir.test_c # inline comment with test_commented_inline
"""
MICROTESTS_MK = """\
test-micro:
\t@python3 tools/tests/test_a.py
"""
WORKFLOW = """\
jobs:
  t:
    steps:
      - run: python3 -m unittest -v tools.test_root
      - run: python3 tools/test_root.py
      - working-directory: SheepShaver/tools
        run: python3 -m unittest test_a
"""
BACKLOG = {"_comment": "x", "no_runner": ["test_a"], "no_ci_runner": ["test_b"]}


class CheckTestReferencesTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="check-test-refs-"))
        self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
        files = {
            "SheepShaver/Makefile": MAKEFILE,
            "SheepShaver/mk/microtests.mk": MICROTESTS_MK,
            "SheepShaver/mk/test-tools-ci.txt": MANIFEST,
            "SheepShaver/tools/tests/test_a.py": "",
            "SheepShaver/tools/tests/test_b.py": "",
            "SheepShaver/tools/fixture-dir/test_c.py": "",
            "SheepShaver/tools/tool-test-runner-backlog.json": json.dumps(BACKLOG),
            "tools/test_root.py": "",
            "tools/gates.sh": 'for i in test_root.py; do [[ -f "$X/tools/$i" ]]; done\n',
            ".github/workflows/t.yml": WORKFLOW,
        }
        for rel, text in files.items():
            p = self.root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text)
        self.git("init", "-q")

    def git(self, *args):
        subprocess.run(["git", "-C", str(self.root), *args], check=True,
                       capture_output=True, timeout=60)

    def run_check(self):
        self.git("add", "-A")
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = ctr.main([str(self.root)])
        return rc, buf.getvalue()

    def remove(self, rel):
        (self.root / rel).unlink()

    def test_complete_tree_passes(self):
        rc, out = self.run_check()
        self.assertEqual(rc, 0, out)
        self.assertIn("PASS missing=0", out)

    def test_removed_module_named_by_manifest_fails(self):
        self.remove("SheepShaver/tools/fixture-dir/test_c.py")
        rc, out = self.run_check()
        self.assertEqual(rc, 1, out)
        self.assertIn("SheepShaver/mk/test-tools-ci.txt:3: fixture-dir.test_c", out)

    def test_mk_include_resolves_parent_dir_and_catches_deletion(self):
        self.remove("SheepShaver/tools/tests/test_a.py")
        rc, out = self.run_check()
        self.assertEqual(rc, 1, out)
        self.assertIn("SheepShaver/mk/microtests.mk:2: tools/tests/test_a.py", out)

    def test_manifest_module_and_backlog_entry_fail(self):
        self.remove("SheepShaver/tools/tests/test_b.py")
        rc, out = self.run_check()
        self.assertEqual(rc, 1, out)
        self.assertIn("SheepShaver/mk/test-tools-ci.txt:3: test_b", out)
        self.assertIn("tool-test-runner-backlog.json: no_ci_runner: test_b", out)

    def test_discover_pattern_dotted_module_and_workflow_path_fail(self):
        self.remove("tools/test_root.py")
        rc, out = self.run_check()
        self.assertEqual(rc, 1, out)
        for miss in ("SheepShaver/Makefile:5: tools/test_root.py",
                     ".github/workflows/t.yml:4: tools.test_root",
                     ".github/workflows/t.yml:5: tools/test_root.py",
                     "tools/gates.sh:1: test_root.py"):
            self.assertIn(miss, out)

    def test_comments_and_globs_are_not_judged(self):
        rc, out = self.run_check()
        self.assertNotIn("test_commented_gone", out)
        self.assertNotIn("test_commented_inline", out)
        self.assertNotIn("test_*", out)

    def test_unittest_argument_parsing(self):
        self.assertEqual(ctr.unittest_names(" -v test_a pkg.test_b && echo x"),
                         ["test_a", "pkg.test_b"])
        self.assertEqual(ctr.unittest_names(" discover -s tools -p test_x.py -v"),
                         ["tools/", "tools/test_x.py"])
        self.assertEqual(ctr.unittest_names(" discover -s tools -p 'test_*.py'"), ["tools/"])

    def test_repository_tree_passes(self):
        rc = ctr.main([str(HERE.parent)]) if (HERE.parent / ".git").exists() else 0
        self.assertEqual(rc, 0)


if __name__ == "__main__":
    unittest.main()
