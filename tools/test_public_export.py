"""Unit tests for tools/public_export.py on a small synthetic git repository.

The fixture never reads the real tree's docs: it builds its own repo with a
manifest, an archive, a private planning doc, a claim registry and copies of
the two real checkers, so the --check path is exercised end to end.
"""
import contextlib
import importlib.util
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("public_export", HERE / "public_export.py")
pe = importlib.util.module_from_spec(spec)
# Python 3.12 dataclasses resolve postponed annotations through sys.modules.
sys.modules[spec.name] = pe
spec.loader.exec_module(pe)

TAG = "CLAIM" + "-REF:"
URL = "https://example.invalid/private"
# Split so this file, which the real export ships, never holds the banner.
BANNER = "MOVED TO THE PRIVATE " + "MAINTAINER REPOSITORY"
MANIFEST = f"""
[export]
archive_url = "{URL}"
forbidden_text = ["{BANNER[:-1]}\\u0059"]

[checks]
commands = [
  ["python3", "tools/check_doc_links.py"],
  ["python3", "tools/check_claim_references.py"],
  ["python3", "tools/gen.py"],
]

[claim_registry]
path = "tools/claim-reference-registry.json"

[issue_refs]
enabled = true
repo = "arch/ive"
max_issue = 900

[[issue_refs.generated]]
reason = "tools/gen.py renders it"
output = "docs/gen.md"
source = "docs/gen.yaml"

[[exclude]]
reason = "archive"
paths = ["docs/archive/"]

[[exclude]]
reason = "dated notes"
paths = ["docs/planning/20[0-9][0-9]-*"]

[[exclude]]
reason = "private doc"
paths = ["docs/planning/PRIV.md"]

[[keep]]
reason = "a tool reads it"
paths = ["docs/planning/2026-01-01-KEEP.md"]

[curated]
dirs = ["docs/planning/"]
reviewed_public = ["docs/planning/PUB.md"]
"""

README = """# Fixture
See [old](docs/archive/old.md#history) and [the archive](docs/archive/).
Private: [priv](docs/planning/PRIV.md), public: [pub](docs/planning/PUB.md#top).
Kept: [keep](docs/planning/2026-01-01-KEEP.md). Web: [w](https://example.com/x).
Code: `[x](docs/planning/PRIV.md)` stays.

```
[fenced](docs/planning/PRIV.md)
```

[ref]: docs/planning/2026-02-02-NOTE.md
"""

# Every link form the rewriter must handle, from a public file under docs/.
FORMS = """# Forms
Titled: [t](planning/PRIV.md "Title here")
Angle: [a](<planning/2026-05-05 space.md>)
Parens: [p](planning/2026-03-03-a(b).md)
Query: [q](planning/PRIV.md?plain=1#L2)
Image: ![img](planning/2026-04-04-pic.png)
Up: [up](../docs/planning/PRIV.md)
Pct: [pct](planning/2026-05-05%20space.md)
Html: <a href="planning/PRIV.md">h</a> <img src='planning/2026-04-04-pic.png'>
Public: [pub](planning/PUB.md)
Footnote[^1].

[^1]: planning/PRIV.md is prose here, and [fn](planning/PRIV.md) is a link.

````
```
[inside](planning/PRIV.md)
```
````
After: [after](planning/PRIV.md)
"""

# Issue references: every skip rule and positive case, in a public Markdown file.
REFS = """# Heading #112 is rewritten, anchor kept
#107 at line start.
Paren (#108), list and table:
- see #109
| a | #110 |
Skip: `code #111`, [#113](https://example.com/issues/113), [see #114][r], [#115], [a](#heading-112-is-rewritten-anchor-kept)
<a href="#116" id="#117">x</a> <!-- #118 --> https://example.com/x#119 <https://e.x/#120>
Skip: #0x1F #fff #a1b2c3 #000000 #123456789 owner/repo#121 abc#122 &#8212; \\#123 ##124 #125abc
Mixed: #126, #127; #128/#129-#131.
Ordinals: POKE-LEDGER #32/#33, Fix #34, audit #6, checks #1/#3/#4. Big: #950.
Qualified: PR #35/#36, issue #37, pull request #38, Issues #39, #40 and #41.
<!-- a comment
#138 inside it
-->
After the comment #139.

```
#140 in a fence
```

[r]: https://example.com/#141
"""
REFS_REWRITTEN = (112, 107, 108, 109, 110, 126, 127, 128, 129, 131, 35, 36, 37, 38, 39, 40, 41,
                  139)
REFS_SKIPPED = (111, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 124, 125, 32, 33,
                34, 6, 1, 3, 4, 138, 140, 141, 950)
REFS_SMALL_UNQUALIFIED = 7  # 32 33 34 6 1 3 4 in docs/refs.md

# A generated view and its records: tools/gen.py (a stand-in for env_inventory.py
# check-generated) renders docs/gen.md from docs/gen.yaml and fails on any difference.
GEN_PY = """import json, pathlib, sys
rows = [json.loads(l.split(": ", 1)[1]) for l in pathlib.Path("docs/gen.yaml").read_text().splitlines()
        if l.startswith("  - text: ")]
view = "# Gen\\n\\n| text |\\n|---|\\n" + "".join(f"| {r} |\\n" for r in rows)
sys.exit(0 if pathlib.Path("docs/gen.md").read_text() == view else 1)
"""
GEN_ROWS = ["see #105 and [priv](planning/PRIV.md)", "row #6 stays", "plain"]
GEN_YAML = "records:\n" + "".join(f"  - text: {json.dumps(r)}\n" for r in GEN_ROWS)
GEN_MD = "# Gen\n\n| text |\n|---|\n" + "".join(f"| {r} |\n" for r in GEN_ROWS)


def ref(n, repo="arch/ive"):
    return f"[#{n}](https://github.com/{repo}/issues/{n})"


LEDGER = (
    "### `KEEP-ONE` — ⛔ WITHDRAWN 2026-01-01\n"
    "### `ALL-PRIVATE` — ⛔ PARTLY WITHDRAWN 2026-01-01\n"
    "### `SUPPORTED-PRIVATE` — SUPPORTED 2026-01-01\n"
)
REGISTRY = {
    "scope": "tagged_references_only", "untagged_prose": "UNMEASURED",
    "ledger": "docs/LEDGER.md",
    "claims": {
        "KEEP-ONE": {"status": "WITHDRAWN",
                     "required_references": ["docs/pub-owner.md", "docs/archive/owner.md"]},
        "ALL-PRIVATE": {"status": "PARTLY_WITHDRAWN",
                        "required_references": ["docs/archive/owner.md"]},
        "SUPPORTED-PRIVATE": {"status": "SUPPORTED",
                              "required_references": ["docs/planning/PRIV.md"]},
    },
}


def git(root, *args):
    return subprocess.run(["git", "-C", str(root), *args], check=True, capture_output=True,
                          text=True, timeout=120).stdout


class PublicExportTests(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="public-export-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        self.repo = self.tmp / "repo"
        files = {
            "README.md": README,
            "docs/LEDGER.md": LEDGER,
            "docs/pub-owner.md": f"<!-- {TAG} KEEP-ONE status=WITHDRAWN -->\n",
            "docs/archive/old.md": f"# History\n{BANNER}\n",
            "docs/archive/owner.md": (f"<!-- {TAG} KEEP-ONE status=WITHDRAWN -->\n"
                                      f"<!-- {TAG} ALL-PRIVATE status=PARTLY_WITHDRAWN -->\n"),
            "docs/planning/PRIV.md": f"<!-- {TAG} SUPPORTED-PRIVATE status=SUPPORTED -->\n",
            "docs/planning/PUB.md": "# Top\n[back](../../README.md)\n",
            "docs/planning/2026-01-01-KEEP.md": "kept\n",
            "docs/planning/2026-02-02-NOTE.md": "note\n",
            "tools/public-export.toml": MANIFEST,
            "tools/claim-reference-registry.json": json.dumps(REGISTRY, indent=2),
            "tools/run.sh": "#!/bin/sh\necho hi\n",
            "docs/forms.md": FORMS,
            "docs/refs.md": REFS,
            "docs/gen.md": GEN_MD,
            "docs/gen.yaml": GEN_YAML,
            "tools/gen.py": GEN_PY,
            "tools/data.json": '{"note": "#31"}\n',
            "docs/planning/2026-03-03-a(b).md": "parens\n",
            "docs/planning/2026-04-04-pic.png": "png\n",
            "docs/planning/2026-05-05 space.md": "space\n",
        }
        for rel, text in files.items():
            p = self.repo / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text)
        (self.repo / "tools/run.sh").chmod(0o755)
        os.symlink("README.md", self.repo / "LINK.md")
        for checker in ("check_doc_links.py", "check_claim_references.py"):
            shutil.copy(HERE / checker, self.repo / "tools" / checker)
        git(self.repo, "init", "-q")
        # A bare "origin": the tool refuses a commit that is not on a remote branch.
        origin = self.tmp / "origin.git"
        subprocess.run(["git", "init", "-q", "--bare", str(origin)], check=True, timeout=60)
        git(self.repo, "remote", "add", "origin", str(origin))
        self.sha = self.commit("fixture")

    def commit(self, msg, push=True):
        git(self.repo, "add", "-A")
        git(self.repo, "-c", "user.name=t", "-c", "user.email=t@example.invalid",
            "commit", "-q", "--no-verify", "-m", msg)
        if push:
            git(self.repo, "push", "-q", "origin", "HEAD:refs/heads/main")
            git(self.repo, "fetch", "-q", "origin")
        return git(self.repo, "rev-parse", "HEAD").strip()

    def report(self, name="out"):
        return json.loads((self.tmp / f"{name}.report.json").read_text())

    def run_main(self, *extra, out=None):
        out = out or self.tmp / "out"
        argv = ["--repo", str(self.repo), "--out", str(out), *extra]
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            rc = pe.main(argv)
        return rc, out, buf.getvalue()

    def test_glob_semantics(self):
        rx = pe.glob_to_regex
        self.assertTrue(rx("docs/archive/").match("docs/archive/a/b.md"))
        self.assertFalse(rx("docs/archive/").match("docs/archive.md"))
        self.assertTrue(rx("docs/planning/20[0-9][0-9]-*").match("docs/planning/2026-x.md"))
        # `*` must not cross a directory boundary, unlike fnmatch.
        self.assertFalse(rx("docs/planning/20*").match("docs/planning/2026/x.md"))
        self.assertTrue(rx("a/**/z.md").match("a/b/c/z.md"))
        # `**/` also matches zero directories, so `**/*.md` covers a root README.md.
        self.assertTrue(rx("**/*.md").match("README.md"))
        self.assertTrue(rx("a/**/z.md").match("a/z.md"))
        self.assertFalse(rx("a/?.md").match("a/bc.md"))

    def test_export_excludes_keeps_and_preserves_modes(self):
        rc, out, log = self.run_main()
        self.assertEqual(rc, 0, log)
        self.assertFalse((out / "docs/archive").exists())
        self.assertFalse((out / "docs/planning/PRIV.md").exists())
        self.assertFalse((out / "docs/planning/2026-02-02-NOTE.md").exists())
        self.assertTrue((out / "docs/planning/2026-01-01-KEEP.md").exists())
        self.assertTrue(os.access(out / "tools/run.sh", os.X_OK))
        self.assertEqual(os.readlink(out / "LINK.md"), "README.md")
        self.assertFalse((out / ".git").exists())
        # The source repository is untouched.
        self.assertEqual(git(self.repo, "status", "--porcelain"), "")
        report = self.report()
        self.assertEqual(report["source_sha"], self.sha)
        self.assertEqual(report["excluded_files"], 7)
        self.assertEqual(report["exported_files"], report["source_files"] - 7)
        self.assertEqual(len(report["manifest_sha256"]), 64)
        self.assertEqual(report["tool_version"], pe.TOOL_VERSION)
        self.assertIn("origin/main", report["remote_refs"])
        self.assertIn("a tool reads it", report["kept_overrides"])

    def test_links_are_rewritten_to_pinned_archive_urls(self):
        rc, out, log = self.run_main()
        self.assertEqual(rc, 0, log)
        text = (out / "README.md").read_text()
        base = f"{URL}/blob/{self.sha}"
        self.assertIn(f"[old]({base}/docs/archive/old.md#history)", text)
        self.assertIn(f"[the archive]({URL}/tree/{self.sha}/docs/archive)", text)
        self.assertIn(f"[priv]({base}/docs/planning/PRIV.md)", text)
        self.assertIn(f"[ref]: {base}/docs/planning/2026-02-02-NOTE.md", text)
        # Public, kept, external, code-span and fenced links are left alone.
        self.assertIn("[pub](docs/planning/PUB.md#top)", text)
        self.assertIn("[keep](docs/planning/2026-01-01-KEEP.md)", text)
        self.assertIn("[w](https://example.com/x)", text)
        self.assertIn("`[x](docs/planning/PRIV.md)`", text)
        self.assertIn("[fenced](docs/planning/PRIV.md)", text)
        self.assertEqual(self.report()["links_by_source"]["README.md"], 4)

    def test_every_link_form_is_rewritten(self):
        rc, out, log = self.run_main("--check")
        self.assertEqual(rc, 0, log)
        text = (out / "docs/forms.md").read_text()
        base = f"{URL}/blob/{self.sha}/docs/planning"
        for expected in (
                f'[t]({base}/PRIV.md "Title here")',
                f"[a](<{base}/2026-05-05%20space.md>)",
                f"[p]({base}/2026-03-03-a%28b%29.md)",
                f"[q]({base}/PRIV.md?plain=1#L2)",
                f"![img]({base}/2026-04-04-pic.png)",
                f"[up]({base}/PRIV.md)",
                f"[pct]({base}/2026-05-05%20space.md)",
                f'<a href="{base}/PRIV.md">',
                f"<img src='{base}/2026-04-04-pic.png'>",
                f"[fn]({base}/PRIV.md)",
                f"[after]({base}/PRIV.md)",
                "[pub](planning/PUB.md)",
                "[^1]: planning/PRIV.md is prose here",
                "[inside](planning/PRIV.md)"):
            self.assertIn(expected, text)
        self.assertEqual(self.report()["links_by_source"]["docs/forms.md"], 11)
        self.assertEqual(self.report()["residual_private_links"], [])

    def test_unrewritable_private_link_fails_closed(self):
        (self.repo / "docs/bad.md").write_text("[x](planning/2026-05-05 space.md)\n")
        self.commit("bad")
        rc, _, log = self.run_main()
        self.assertEqual(rc, 1, log)
        self.assertEqual(self.report()["residual_private_links"],
                         ["docs/bad.md:1: planning/2026-05-05 space.md"])

    def test_long_fence_containing_short_fence_does_not_desync(self):
        fences = pe.FenceTracker()
        lines = ["````\n", "```\n", "[x](a.md)\n", "```\n", "````\n", "[y](b.md)\n"]
        self.assertEqual([fences.in_code(l) for l in lines], [True] * 5 + [False])

    def test_unknown_and_unpushed_revisions_are_refused(self):
        rc, _, log = self.run_main("--rev", "no-such-rev")
        self.assertEqual(rc, 2, log)
        (self.repo / "docs/local.md").write_text("local\n")
        self.commit("local only", push=False)
        rc, _, log = self.run_main(out=self.tmp / "out2")
        self.assertEqual(rc, 2, log)
        self.assertIn("not on any origin/ branch", log)

    def test_two_runs_are_identical(self):
        def snapshot(root):
            snap = {}
            for p in sorted(root.rglob("*")):
                rel = str(p.relative_to(root))
                if p.is_symlink():
                    snap[rel] = ("link", os.readlink(p))
                elif p.is_file():
                    snap[rel] = ("file", p.stat().st_mode, p.read_bytes())
            return snap
        _, a, _ = self.run_main("--check", out=self.tmp / "a")
        _, b, _ = self.run_main("--check", out=self.tmp / "b")
        self.assertEqual(snapshot(a), snapshot(b))
        ra, rb = self.report("a"), self.report("b")
        ra.pop("out"), rb.pop("out")
        self.assertEqual(ra, rb)

    def test_claim_registry_is_filtered_generically(self):
        rc, out, log = self.run_main()
        self.assertEqual(rc, 0, log)
        cfg = json.loads((out / "tools/claim-reference-registry.json").read_text())
        self.assertEqual(cfg["claims"]["KEEP-ONE"]["required_references"], ["docs/pub-owner.md"])
        self.assertNotIn("ALL-PRIVATE", cfg["claims"])
        self.assertIn(self.sha, cfg["exempt_withdrawn"]["ALL-PRIVATE"])
        # A non-withdrawn claim with no public reference is dropped, not exempted.
        self.assertNotIn("SUPPORTED-PRIVATE", cfg["claims"])
        self.assertNotIn("SUPPORTED-PRIVATE", cfg.get("exempt_withdrawn", {}))

    def test_checkers_pass_inside_the_export(self):
        rc, out, log = self.run_main("--check")
        self.assertEqual(rc, 0, log)
        report = self.report()
        self.assertEqual([c["returncode"] for c in report["checks"]], [0, 0, 0])
        self.assertEqual(report["forbidden_hits"], [])
        self.assertFalse((out / ".git").exists())

    def test_failing_required_check_fails_and_strict_makes_advisory_fatal(self):
        manifest = self.tmp / "m.toml"
        manifest.write_text(MANIFEST.replace(
            "[claim_registry]",
            'advisory = [["python3", "-c", "raise SystemExit(3)"]]\n\n[claim_registry]'))
        rc, _, log = self.run_main("--check", "--manifest", str(manifest))
        self.assertEqual(rc, 0, log)
        rc, _, log = self.run_main("--check", "--strict", "--manifest", str(manifest),
                                   out=self.tmp / "out3")
        self.assertEqual(rc, 1, log)
        manifest.write_text(MANIFEST.replace(
            '["python3", "tools/check_doc_links.py"],', '["python3", "-c", "raise SystemExit(3)"],'))
        rc, _, log = self.run_main("--check", "--manifest", str(manifest), out=self.tmp / "out2")
        self.assertEqual(rc, 1, log)

    def test_forbidden_text_in_a_public_file_fails(self):
        (self.repo / "docs/pub-owner.md").write_text(
            f"<!-- {TAG} KEEP-ONE status=WITHDRAWN -->\n{BANNER}\n")
        self.commit("stub")
        rc, _, log = self.run_main()
        self.assertEqual(rc, 1, log)

    def test_unreviewed_curated_file_is_excluded_and_strict_fails(self):
        (self.repo / "docs/planning/NEW.md").write_text("new\n")
        self.commit("new")
        rc, out, log = self.run_main()
        self.assertEqual(rc, 0, log)
        self.assertEqual(self.report()["unreviewed"], ["docs/planning/NEW.md"])
        self.assertFalse((out / "docs/planning/NEW.md").exists())
        rc, _, log = self.run_main("--check", "--strict", out=self.tmp / "out2")
        self.assertEqual(rc, 1, log)

    def test_strict_requires_check(self):
        self.assertEqual(self.run_main("--strict")[0], 2)

    def test_non_empty_output_and_excluded_ledger_are_errors(self):
        out = self.tmp / "busy"
        out.mkdir()
        (out / "x").write_text("x")
        self.assertEqual(self.run_main(out=out)[0], 2)
        manifest = self.tmp / "m.toml"
        manifest.write_text(MANIFEST + '\n[[exclude]]\nreason = "ledger"\npaths = ["docs/LEDGER.md"]\n')
        rc, _, log = self.run_main("--manifest", str(manifest), out=self.tmp / "out3")
        self.assertEqual(rc, 2, log)
        self.assertIn("ledger", log)

    def test_issue_refs_become_archive_links_in_markdown_only(self):
        rc, out, log = self.run_main("--check", "--strict")
        self.assertEqual(rc, 0, log)
        text = (out / "docs/refs.md").read_text()
        # Headings are rewritten; check_doc_links (run above) proves the anchor still resolves.
        self.assertTrue(text.startswith(f"# Heading {ref(112)} is rewritten, anchor kept\n"))
        self.assertIn(f"{ref(107)} at line start.", text)
        self.assertIn(f"Paren ({ref(108)})", text)
        self.assertIn(f"- see {ref(109)}", text)
        self.assertIn(f"| a | {ref(110)} |", text)
        self.assertIn(f"Mixed: {ref(126)}, {ref(127)}; {ref(128)}/{ref(129)}-{ref(131)}.", text)
        self.assertIn(f"Qualified: PR {ref(35)}/{ref(36)}, issue {ref(37)}, pull request {ref(38)}, "
                      f"Issues {ref(39)}, {ref(40)} and {ref(41)}.", text)
        self.assertIn("Ordinals: POKE-LEDGER #32/#33, Fix #34, audit #6, checks #1/#3/#4. Big: #950.",
                      text)
        self.assertIn(f"After the comment {ref(139)}.", text)
        for n in REFS_SKIPPED:
            self.assertNotIn(ref(n), text)
        self.assertEqual(text.count("https://github.com/arch/ive/issues/"), len(REFS_REWRITTEN))
        self.assertIn("[#115],", text)
        self.assertIn("#138 inside it\n", text)
        # Non-Markdown files are left alone, deliberately.
        self.assertEqual((out / "tools/data.json").read_text(), '{"note": "#31"}\n')
        refs = self.report()["issue_refs"]
        self.assertEqual((refs["repo"], refs["globs"], refs["max_issue"], refs["min_unqualified"]),
                         ("arch/ive", ["**/*.md"], 900, 100))
        self.assertEqual(refs["by_source"]["docs/refs.md"], len(REFS_REWRITTEN))
        # docs/refs.md's seven ordinals plus "row #6" in docs/gen.md.
        self.assertEqual(refs["left_bare"]["below 100 without issue/PR word"],
                         REFS_SMALL_UNQUALIFIED + 1)
        self.assertEqual(refs["left_bare"]["above max_issue"], 1)
        md = (self.tmp / "out.report.md").read_text()
        self.assertIn(f"## Issue references rewritten: {refs['rewritten']} in {refs['files']} files", md)

    def test_generated_view_and_its_source_get_the_same_rewrite(self):
        rc, out, log = self.run_main("--check", "--strict")
        self.assertEqual(rc, 0, log)  # includes tools/gen.py: rendered(source) == view
        view = (out / "docs/gen.md").read_text()
        source = (out / "docs/gen.yaml").read_text()
        priv = f"{URL}/blob/{self.sha}/docs/planning/PRIV.md"
        self.assertIn(f"| see {ref(105)} and [priv]({priv}) |", view)
        self.assertIn(json.dumps(f"see {ref(105)} and [priv]({priv})"), source)
        self.assertIn('"row #6 stays"', source)
        self.assertIn('  - text: "plain"\n', source)
        gen = self.report()["issue_refs"]["generated_sources"]
        self.assertEqual(gen, [{"source": "docs/gen.yaml", "output": "docs/gen.md",
                                "links_rewritten": 1, "issue_refs_rewritten": 1}])
        # Without the [[issue_refs.generated]] entry the view and source diverge, and
        # the generator's check fails the export: the pairing is what makes it pass.
        manifest = self.tmp / "nogen.toml"
        manifest.write_text(re.sub(r"\[\[issue_refs\.generated\]\][^\[]*", "", MANIFEST))
        rc, _, log = self.run_main("--check", "--manifest", str(manifest), out=self.tmp / "o2")
        self.assertEqual(rc, 1, log)
        self.assertIn("gen.py=FAIL", log)

    def test_generated_blocks_are_left_bare_and_counted(self):
        refs = pe.IssueRefs("o/r")
        skipped = pe.Counter()
        gen = "#101\n<!-- BEGIN GENERATED X -->\n| #102 |\n<!-- END GENERATED X -->\n#103\n"
        self.assertEqual(pe.rewrite_issue_refs_text(gen, refs, skipped),
                         (f"{ref(101, 'o/r')}\n<!-- BEGIN GENERATED X -->\n| #102 |\n"
                          f"<!-- END GENERATED X -->\n{ref(103, 'o/r')}\n", 2))
        self.assertEqual(skipped["generated block"], 1)

    def test_issue_ref_line_rules(self):
        refs = pe.IssueRefs("o/r", max_issue=900)
        L = lambda n: ref(n, "o/r")
        line = lambda s: pe.rewrite_issue_refs_line(s, refs)
        cases = {
            "#101 x\n": (f"{L(101)} x\n", 1),
            "(#102)": (f"({L(102)})", 1),
            "* #103": (f"* {L(103)}", 1),
            "|#104|": (f"|{L(104)}|", 1),
            "**#105**": (f"**{L(105)}**", 1),
            "# 6 heading #107": (f"# 6 heading {L(107)}", 1),
            "### `ID` — #108": (f"### `ID` — {L(108)}", 1),
            "`#109`": ("`#109`", 0),
            "[#110](u)": ("[#110](u)", 0),
            "![#111][r]": ("![#111][r]", 0),
            "[#112] shortcut": ("[#112] shortcut", 0),
            "[x](#112)": ("[x](#112)", 0),
            "[x](a.md#113 \"t\")": ("[x](a.md#113 \"t\")", 0),
            '<td id="#114">': ('<td id="#114">', 0),
            "http://h/p#115": ("http://h/p#115", 0),
            "#0x16 #fff #a1b2c3 #000 #000000 #123456": ("#0x16 #fff #a1b2c3 #000 #000000 #123456", 0),
            "x/y#117 a#118 _#119 &#120; \\#121 ##122 #123a": (
                "x/y#117 a#118 _#119 &#120; \\#121 ##122 #123a", 0),
            "[^1]: see #124": (f"[^1]: see {L(124)}", 1),
            "#125-#126": (f"{L(125)}-{L(126)}", 2),
            "#127/#128": (f"{L(127)}/{L(128)}", 2),
            "emaculation #901": ("emaculation #901", 0),
            # At N >= 100 no word suppresses a reference (the old keyword list did).
            "fix #206, PR #200, runs the #345, step 3 / #378": (
                f"fix {L(206)}, PR {L(200)}, runs the {L(345)}, step 3 / {L(378)}", 4),
            # Below 100 only an issue/PR word directly before it (or its list) qualifies.
            "POKE #7, POKE-LEDGER #4/#5/#6, audit #6, checks #1/#3/#4, #99": (
                "POKE #7, POKE-LEDGER #4/#5/#6, audit #6, checks #1/#3/#4, #99", 0),
            "PR #20/#21": (f"PR {L(20)}/{L(21)}", 2),
            "PRs #20, #21 and #22": (f"PRs {L(20)}, {L(21)} and {L(22)}", 3),
            "issue #9; Issues #8 or #7": (f"issue {L(9)}; Issues {L(8)} or {L(7)}", 3),
            "pull request #5, pull #6, pullrequests #4": (
                f"pull request {L(5)}, pull {L(6)}, pullrequests {L(4)}", 3),
            "the issue tracker #9, PR 3 #8, PR-#7": ("the issue tracker #9, PR 3 #8, PR-#7", 0),
        }
        for src, want in cases.items():
            self.assertEqual(line(src), want, src)
        fenced = "~~~\n#101\n~~~\n#102\n"
        self.assertEqual(pe.rewrite_issue_refs_text(fenced, refs),
                         (f"~~~\n#101\n~~~\n{L(102)}\n", 1))
        comment = "a #101 <!-- start\n#102\nend --> #103\n#104\n"
        self.assertEqual(pe.rewrite_issue_refs_text(comment, refs),
                         (f"a {L(101)} <!-- start\n#102\nend --> #103\n{L(104)}\n", 2))
        # Deterministic and idempotent: a second pass finds nothing new.
        once = pe.rewrite_issue_refs_text(REFS, refs)
        self.assertEqual(once, pe.rewrite_issue_refs_text(REFS, refs))
        self.assertEqual(pe.rewrite_issue_refs_text(once[0], refs), (once[0], 0))

    def test_issue_refs_config(self):
        base = f'[export]\narchive_url = "{URL}"\n'
        self.assertIsNone(pe.parse_manifest(base).issue_refs)
        self.assertIsNone(pe.parse_manifest(base + "[issue_refs]\nenabled = false\n").issue_refs)
        refs = pe.parse_manifest(base + '[issue_refs]\nenabled = true\nrepo = "a/b"\n').issue_refs
        self.assertEqual((refs.repo, refs.globs, refs.max_issue), ("a/b", ["**/*.md"], None))
        self.assertEqual(refs.min_unqualified, 100)
        self.assertTrue(refs.matches("README.md") and refs.matches("docs/x/y.md"))
        self.assertFalse(refs.matches("tools/x.py"))
        for bad in ('enabled = "yes"\nrepo = "a/b"', 'enabled = true\nrepo = "ab"',
                    'enabled = true\nrepo = "a/b"\nglobs = []',
                    'enabled = true\nrepo = "a/b"\nmax_issue = 0',
                    'enabled = true\nrepo = "a/b"\nmin_unqualified = 0',
                    'enabled = true\nrepo = "a/b"\nskip_after_keywords = ["run"]',
                    'enabled = true\nrepo = "a/b"\n[[issue_refs.generated]]\noutput = "x.md"'):
            with self.assertRaises(pe.ExportError, msg=bad):
                pe.parse_manifest(base + "[issue_refs]\n" + bad + "\n")
        # Switched off: the export leaves every #N alone and the report says so.
        off = self.tmp / "no-refs.toml"
        off.write_text(MANIFEST.replace("enabled = true", "enabled = false"))
        rc, out, log = self.run_main("--manifest", str(off))
        self.assertEqual(rc, 0, log)
        self.assertIsNone(self.report()["issue_refs"])
        self.assertNotIn("https://github.com/arch/ive/issues/", (out / "docs/refs.md").read_text())

    REPLACE = ('\n[[replace]]\nreason = "trimmed public log"\npath = "CHANGES.md"\n'
               'from = "tools/public/CHANGES.md"\n')

    def add_changes(self):
        (self.repo / "CHANGES.md").write_text("# Full private log\nsha c71cd0f2\n")
        (self.repo / "tools/public").mkdir(parents=True, exist_ok=True)
        (self.repo / "tools/public/CHANGES.md").write_text(
            "# Trimmed\nSee #150 and [priv](docs/planning/PRIV.md).\n")
        return self.commit("changes")

    def test_replace_ships_the_source_at_the_target_path(self):
        sha = self.add_changes()
        manifest = self.tmp / "m.toml"
        manifest.write_text(MANIFEST + self.REPLACE)
        rc, out, log = self.run_main("--check", "--manifest", str(manifest))
        self.assertEqual(rc, 0, log)
        text = (out / "CHANGES.md").read_text()
        self.assertTrue(text.startswith("# Trimmed\n"))
        self.assertNotIn("c71cd0f2", text)
        # The replacement gets the ordinary link and `#N` rewrites.
        self.assertIn(ref(150), text)
        self.assertIn(f"[priv]({URL}/blob/{sha}/docs/planning/PRIV.md)", text)
        # The source is not shipped twice, and the private file is unchanged.
        self.assertFalse((out / "tools/public/CHANGES.md").exists())
        self.assertIn("c71cd0f2", (self.repo / "CHANGES.md").read_text())
        report = self.report()
        self.assertEqual(report["replaced"][0]["path"], "CHANGES.md")
        self.assertEqual(report["replaced"][0]["from"], "tools/public/CHANGES.md")
        self.assertEqual(report["excluded_by_group"][pe.REPLACE_SOURCE_GROUP], 1)

    def test_replace_is_read_from_the_source_commit_and_deterministic(self):
        self.add_changes()
        manifest = self.tmp / "m.toml"
        manifest.write_text(MANIFEST + self.REPLACE)
        # An uncommitted edit to the source must not leak into the export.
        (self.repo / "tools/public/CHANGES.md").write_text("# Dirty working copy\n")
        _, a, _ = self.run_main("--manifest", str(manifest), out=self.tmp / "a")
        _, b, _ = self.run_main("--manifest", str(manifest), out=self.tmp / "b")
        self.assertEqual((a / "CHANGES.md").read_bytes(), (b / "CHANGES.md").read_bytes())
        self.assertTrue((a / "CHANGES.md").read_text().startswith("# Trimmed\n"))
        ra, rb = self.report("a"), self.report("b")
        ra.pop("out"), rb.pop("out")
        self.assertEqual(ra, rb)

    def test_replace_fails_when_source_or_target_is_missing(self):
        self.add_changes()
        manifest = self.tmp / "m.toml"
        for n, bad in enumerate((self.REPLACE.replace('from = "tools/public/CHANGES.md"',
                                                      'from = "tools/public/NOPE.md"'),
                                 self.REPLACE.replace('path = "CHANGES.md"', 'path = "NOPE.md"'),
                                 self.REPLACE.replace('path = "CHANGES.md"',
                                                      'path = "docs/planning/PRIV.md"'))):
            manifest.write_text(MANIFEST + bad)
            rc, out, log = self.run_main("--manifest", str(manifest), out=self.tmp / f"bad{n}")
            self.assertEqual(rc, 2, log)
            self.assertIn("[[replace]]", log)
        for bad in ('\n[[replace]]\npath = "A.md"\nfrom = "B.md"\n',
                    '\n[[replace]]\nreason = "r"\npath = "A.md"\nfrom = "A.md"\n',
                    self.REPLACE + self.REPLACE):
            with self.assertRaises(pe.ExportError):
                pe.parse_manifest(MANIFEST + bad)

    def test_repository_manifest_parses_and_names_the_stub_banner(self):
        m = pe.parse_manifest((HERE / "public-export.toml").read_text())
        self.assertEqual(m.forbidden_text, [BANNER])
        self.assertTrue(any(g.matches("docs/archive/x.md") for g in m.excludes))
        self.assertIn(["python3", "tools/check_doc_links.py"], m.check_commands)
        self.assertIn(["python3", "tools/check_claim_references.py"], m.check_commands)
        self.assertIn(["python3", "tools/check_addresses_tsv.py"], m.check_commands)
        self.assertEqual(m.advisory_commands, [])
        self.assertEqual(m.issue_refs.repo, "khawkins98/NewSheep")
        self.assertEqual(m.issue_refs.globs, ["**/*.md"])
        self.assertEqual(m.issue_refs.min_unqualified, 100)
        self.assertGreaterEqual(m.issue_refs.max_issue, 3700)
        self.assertEqual([g.output for g in m.issue_refs.generated],
                         ["SheepShaver/docs/DIAGNOSTIC-INDEX.md"])
        self.assertIn(["python3", "tools/env_inventory.py", "check-generated"], m.check_commands)
        self.assertIn(["python3", "tools/check_test_references.py"], m.check_commands)
        self.assertIn(["python3", "-m", "unittest", "discover", "-s", "tools", "-p", "test_*.py"],
                      m.check_commands)
        self.assertEqual([(r.path, r.source) for r in m.replaces],
                         [("CHANGELOG.md", "tools/public/CHANGELOG.md"),
                          ("docs/dev/HANDOFF.md", "tools/public/HANDOFF.md")])
        # Not a file check: [[replace]] moves the source to CHANGELOG.md in the export,
        # so it is absent there by design. A missing source fails the export itself.

    def test_replace_filters_claim_registry_when_marker_is_dropped(self):
        # Replacing a file that previously carried CLAIM-REF markers (such as the
        # short public HANDOFF.md) drops those references from the exported registry
        # so check_claim_references.py still passes while keeping other references.
        (self.repo / "docs/LEDGER.md").write_text(
            LEDGER + "### `REPLACED-ONLY` — ⛔ WITHDRAWN 2026-01-01\n"
        )
        reg_src = json.loads((self.repo / "tools/claim-reference-registry.json").read_text())
        reg_src["claims"]["KEEP-ONE"]["required_references"].append("docs/planning/PUB.md")
        reg_src["claims"]["REPLACED-ONLY"] = {
            "status": "WITHDRAWN",
            "required_references": ["docs/planning/PUB.md"],
        }
        (self.repo / "tools/claim-reference-registry.json").write_text(json.dumps(reg_src, indent=2) + "\n")
        (self.repo / "docs/planning/PUB.md").write_text(
            f"# Top\n<!-- {TAG} KEEP-ONE status=WITHDRAWN -->\n"
            f"<!-- {TAG} REPLACED-ONLY status=WITHDRAWN -->\n"
            "[back](../../README.md)\n"
        )
        (self.repo / "tools/public").mkdir(parents=True, exist_ok=True)
        (self.repo / "tools/public/PUB.md").write_text("# Top\n\nFresh short public doc.\n")
        self.commit("add replacement public doc without claim markers")
        replace_pub = (
            '\n[[replace]]\nreason = "short public copy"\n'
            'path = "docs/planning/PUB.md"\nfrom = "tools/public/PUB.md"\n'
        )
        manifest = self.tmp / "replace-claim.toml"
        manifest.write_text(MANIFEST + replace_pub)
        rc, out, log = self.run_main("--manifest", str(manifest), "--check", "--strict",
                                     out=self.tmp / "replace-claim-out")
        self.assertEqual(rc, 0, log)
        reg = json.loads((out / "tools/claim-reference-registry.json").read_text())
        self.assertEqual(reg["claims"]["KEEP-ONE"]["required_references"], ["docs/pub-owner.md"])
        self.assertNotIn("REPLACED-ONLY", reg["claims"])
        self.assertIn("REPLACED-ONLY", reg.get("exempt_withdrawn", {}))

    def test_manifest_groups_need_reasons(self):
        with self.assertRaises(pe.ExportError):
            pe.parse_manifest(f'[export]\narchive_url = "{URL}"\n[[exclude]]\npaths = ["a"]\n')

    def test_checks_do_not_write_bytecode_and_fail_on_dirty_checker(self):
        (self.repo / ".gitignore").write_text("__pycache__/\n*.pyc\n*.tmp\n")
        (self.repo / "tools/local_helper.py").write_text("MSG = 'clean'\n")
        (self.repo / "tools/import_checker.py").write_text("import local_helper\nprint(local_helper.MSG)\n")
        (self.repo / "tools/dirty_checker.py").write_text(
            "from pathlib import Path\nPath('leaked.tmp').write_text('x\\n')\n"
        )
        self.commit("add bytecode and dirty checker fixtures")

        clean_manifest = self.tmp / "clean.toml"
        clean_manifest.write_text(
            MANIFEST.replace(
                '  ["python3", "tools/gen.py"],',
                '  ["python3", "tools/gen.py"],\n  ["python3", "tools/import_checker.py"],',
            )
        )
        rc, out, log = self.run_main("--manifest", str(clean_manifest), "--check", "--strict",
                                     out=self.tmp / "clean-out")
        self.assertEqual(rc, 0, log)
        self.assertEqual(list(out.rglob("*.pyc")), [])
        self.assertEqual(list(out.rglob("__pycache__")), [])

        dirty_manifest = self.tmp / "dirty.toml"
        dirty_manifest.write_text(
            MANIFEST.replace(
                '  ["python3", "tools/gen.py"],',
                '  ["python3", "tools/dirty_checker.py"],',
            )
        )
        rc, _, log = self.run_main("--manifest", str(dirty_manifest), "--check",
                                   out=self.tmp / "dirty-out")
        self.assertEqual(rc, 2, log)
        self.assertIn("checkers dirtied exported tree", log)
        self.assertIn("leaked.tmp", log)


if __name__ == "__main__":
    unittest.main()
