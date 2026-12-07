"""tools/pr_checks_green.py: empty or partial check output is never GREEN."""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pr_checks_green as checks  # noqa: E402


def c(bucket, name="units", workflow="CI"):
    return {"bucket": bucket, "name": name, "state": bucket.upper(), "workflow": workflow}


class Classify(unittest.TestCase):
    def test_empty_and_malformed_are_unmeasured(self):
        for value in ([], {}, "x", [1]):
            self.assertEqual(checks.classify(value)[0], checks.UNMEASURED, value)

    def test_green_needs_a_pass_and_nothing_else_open(self):
        self.assertEqual(checks.classify([c("pass"), c("skipping", "b")])[0], checks.GREEN)
        self.assertEqual(checks.classify([c("skipping")])[0], checks.UNMEASURED)
        self.assertEqual(checks.classify([c("pass"), c("pending", "b")])[0], checks.PENDING)
        self.assertEqual(checks.classify([c("pass"), c("fail", "b")])[0], checks.FAILING)
        self.assertEqual(checks.classify([c("pass"), c("cancel", "b")])[0], checks.FAILING)
        self.assertEqual(checks.classify([c("pass"), c("weird", "b")])[0], checks.UNMEASURED)


class Cli(unittest.TestCase):
    def run_file(self, text):
        with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as handle:
            handle.write(text)
        with mock.patch("builtins.print"):
            return checks.main(["--from-file", handle.name])

    def test_empty_file_is_unmeasured_not_green(self):
        # The 2026-10-19 incident: an empty `gh pr checks` read as all-pass.
        self.assertEqual(self.run_file(""), checks.UNMEASURED)
        self.assertEqual(self.run_file("[]"), checks.UNMEASURED)
        self.assertEqual(self.run_file("502 Bad Gateway"), checks.UNMEASURED)
        self.assertEqual(self.run_file(json.dumps([c("pass")])), checks.GREEN)

    def gh(self, responses):
        calls = []

        def fake(args):
            calls.append(args)
            return responses.pop(0)
        return mock.patch.object(checks, "_gh", side_effect=fake), calls

    def test_live_read_parses_json_regardless_of_gh_exit(self):
        patch, _calls = self.gh([(8, json.dumps([c("pending")]), "")])
        with patch:
            self.assertEqual(checks.read_live("1", None, None)[0], checks.PENDING)
        patch, _calls = self.gh([(1, "", "HTTP 502")])
        with patch:
            verdict, detail = checks.read_live("1", None, None)
        self.assertEqual(verdict, checks.UNMEASURED)
        self.assertIn("502", detail)

    def test_expect_head_refuses_a_moved_or_unread_head(self):
        head = json.dumps({"headRefOid": "abc123def"})
        patch, _ = self.gh([(0, head, ""), (0, json.dumps([c("pass")]), ""), (0, head, "")])
        with patch:
            self.assertEqual(checks.read_live("1", None, "abc123")[0], checks.GREEN)
        patch, _ = self.gh([(0, json.dumps({"headRefOid": "fff"}), "")])
        with patch:
            self.assertEqual(checks.read_live("1", None, "abc123")[0], checks.UNMEASURED)
        moved = json.dumps({"headRefOid": "999"})
        patch, _ = self.gh([(0, head, ""), (0, json.dumps([c("pass")]), ""), (0, moved, "")])
        with patch:
            verdict, detail = checks.read_live("1", None, "abc123")
        self.assertEqual(verdict, checks.UNMEASURED)
        self.assertIn("moved during the read", detail)
        patch, _ = self.gh([(1, "", "not found")])
        with patch:
            self.assertEqual(checks.read_live("1", None, "abc123")[0], checks.UNMEASURED)


if __name__ == "__main__":
    unittest.main()
