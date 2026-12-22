"""Unit tests for tools/check_upstream_credits.py."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_upstream_credits as credits  # noqa: E402

CREDITS = """# Credits
From [cebix/macemu](https://github.com/cebix/macemu)
## Code we adapted
- **e-z-g**, [e-z-g/macemu](https://github.com/e-z-g/macemu): the ARM64 lock.
## Ideas, tests and research
- [someone](https://github.com/someone/macemu)
"""


class UpstreamCreditsCase(unittest.TestCase):
    def check(self, text: str, known: set[str] = frozenset()) -> list[str]:
        return credits.problems({"a.cpp": text}, set(known), credits.credited_projects(CREDITS))

    def test_listed_port_passes(self):
        self.assertEqual(self.check("// Port of e-z-g/macemu sysdeps.h at 2abc99f02e"), [])

    def test_unlisted_port_fails_with_its_line(self):
        found = self.check("int a;\n// Tier 3 port of newauthor/macemu 1234567")
        self.assertEqual(found, ["a.cpp:2: records a port from newauthor/macemu, which CREDITS.md does not list"])

    def test_project_wrapped_across_comment_lines(self):
        self.assertEqual(len(self.check(" * Tier 3 port from upstream\n *  newauthor/macemu-x, file y")), 1)
        self.assertEqual(len(self.check("// (provenance: newauthor/macemu 0ee81,\n// Tier 3 GPL)")), 1)

    def test_every_project_beside_a_port_is_checked(self):
        self.assertEqual(len(self.check("// Port of newauthor/macemu (also e-z-g/macemu)")), 1)

    def test_mention_outside_the_adapted_section_is_not_a_credit(self):
        self.assertEqual(len(self.check("// ported from someone/macemu")), 1)
        self.assertEqual(len(self.check("// ported from cebix/macemu")), 1)

    def test_url_and_ledger_projects_count_as_upstream(self):
        self.assertEqual(len(self.check("// Adapted from https://github.com/a/tool/tree/x")), 1)
        self.assertEqual(len(self.check("// Adapted from A/Tool", {"a/tool"})), 1)

    def test_paths_and_own_repositories_are_ignored(self):
        self.assertEqual(self.check("// Ported from shared/extfs.cpp and BasiliskII/src"), [])
        self.assertEqual(self.check("// ported from https://github.com/khawkins98/NewSheep"), [])

    def test_ideas_are_not_ports(self):
        self.assertEqual(self.check("// Inspired by newauthor/macemu"), [])
        self.assertEqual(self.check("// Tier 3 technique from newauthor/macemu"), [])

    def test_exception_covers_only_its_own_file(self):
        text, known = "// adapted from `Cronocide/macemu`", {"cronocide/macemu"}
        credited = credits.credited_projects(CREDITS)
        self.assertEqual(credits.problems({"SheepShaver/src/Unix/sysdeps.h": text}, known, credited), [])
        self.assertEqual(len(credits.problems({"shared/other.cpp": text}, known, credited)), 1)

    def test_other_hosts_and_wrapped_phrases_are_ports(self):
        gitlab = "// Ported from https://gitlab.example.org/group/lib/-/commit/abc"
        self.assertEqual(credits.ports_in(gitlab, set()), [(1, "gitlab.example.org/group/lib")])
        self.assertEqual(credits.known_projects([gitlab]), {"gitlab.example.org/group/lib"})
        wrapped = " * This was ported\n * from https://github.com/foo/bar"
        self.assertEqual([slug for _, slug in credits.ports_in(wrapped, set())], ["foo/bar"])

    def test_denied_copying_is_not_a_port(self):
        self.assertEqual(credits.ports_in("// No code was copied from https://github.com/foo/bar", set()), [])

    def test_missing_section_is_an_error(self):
        with self.assertRaises(ValueError):
            credits.credited_projects("no headings")

    def test_repository_passes(self):
        self.assertEqual(credits.main([]), 0)


if __name__ == "__main__":
    unittest.main()
