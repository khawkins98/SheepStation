#!/usr/bin/env python3
"""Make HANDOFF's RIGHT NOW box state, mechanically, how old its evidence is.

WHY (technical).  `docs/dev/HANDOFF.md` declares itself "the single live frontier", but nothing
in the file distinguishes a box written an hour ago from one written two weeks and forty
commits ago.  A reader cannot tell, and neither can a checkout: `git fetch` does not move
the working tree, so an agent sitting on a stale `main` reads a stale RIGHT NOW that looks
current.  This script pins the box to a commit and reports the drift since.

WHY (plain).  Agents keep acting on a frontier that moved.  It happened again on
2026-09-19: a cold-reader agent read RIGHT NOW from a checkout eight commits behind
`origin/main`, reported the frontier as #1621/#1653 instead of #1691/#1704, and correctly
said it had no way to tell from the document alone.

WHAT THIS DOES NOT ESTABLISH.  A fresh marker does NOT mean the box is accurate -- only that
someone stamped it at that commit.  The drift list is built from commit SUBJECTS, so a
commit that changes the frontier without naming an issue number is invisible to it, and an
issue number mentioned anywhere in RIGHT NOW counts as "mentioned" even if the mention is
stale.  This is a staleness tripwire, not a correctness check.

WHY IT IS NOT A BLOCKING GATE FOR EVERY PR.  Failing whenever main moves ahead of the marker
would tax every unrelated PR with a HANDOFF edit, and a gate people must route around stops
being read (see docs/dev/HOW-WE-WORK.md on exhortation vs mechanism).  So:

  * MISSING or unparseable marker      -> FAIL.  The stamp is mandatory.
  * marker is not an ancestor of HEAD  -> FAIL.  It names a commit this history does not have.
  * a READER-FACING copy of the sha in the freshness banner disagrees with the marker
                                       -> FAIL.  See below.
  * HANDOFF.md is being CHANGED in this checkout and the marker was not refreshed
                                       -> FAIL.  If you edited the frontier, stamp it.
  * otherwise                          -> PASS, and PRINT the drift so it is visible.

WHY THE BANNER COPIES ARE CHECKED TOO (#1746).  HANDOFF records the verified-at commit in
THREE places: the machine-readable HTML comment, the sentence a human reads, and the
`git log <sha>..origin/main` command a human RUNS to compute the drift.  Checking only the
comment green-lights the exact failure this file exists to catch, one layer up: an editor
restamps the marker, forgets the banner, and the document then tells its reader a stale sha
and hands them a command that UNDER-reports the drift -- with the tripwire already saying
everything is fine.  A mechanism that passes the thing it was built to catch is worse than
no mechanism, because it transfers the reader's trust onto an unchecked string.

SCOPE OF THAT CHECK, DELIBERATELY NARROW.  Only the span between the marker and the first
`## ` heading is scanned -- the freshness banner.  HANDOFF quotes many other commit shas in
its evidence prose, and those are not copies of the stamp.  A banner token counts as a sha
if it is 7-40 hex characters AND contains a digit (English words are hex-shaped surprisingly
often; `decade` is not a commit).  Abbreviations are accepted in either direction, so a
banner may spell the stamp short while the marker spells it long.
"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

HANDOFF = Path("docs/dev/HANDOFF.md")
LEGACY_HANDOFF = Path("docs/HANDOFF.md")
MARKER = re.compile(r"<!--\s*RIGHT-NOW-VERIFIED-AT:\s*([0-9a-f]{7,40})\s*-->")
# The RIGHT NOW *box* is not one "## " section: it opens at "## RIGHT NOW" and runs through
# the numbered sub-sections (What works today / What is broken / What not to trust / Ranked
# next actions) until the document's own "everything below is older" divider.  Stopping at the
# first "## " instead -- which an earlier revision of this script did -- captured only the
# two-paragraph preamble and then reported #1691, #1704 and #1653 as "never mentioned" while
# RIGHT NOW discusses all three at length.  A tripwire that cries wolf gets muted, so the
# boundary is pinned to the divider, with a whole-file fallback if the divider is ever renamed.
RIGHT_NOW = re.compile(r"^## RIGHT NOW$(.*?)^## Background", re.M | re.S)
ISSUE = re.compile(r"[(#](\d{3,5})\)?")
# A sha-shaped token in the freshness banner (#1746).  The digit requirement is what keeps
# ordinary prose out: "defaced", "cabbage" and friends are all-hex but carry no digit.
BANNER_SHA = re.compile(r"\b(?=[0-9a-f]*\d)[0-9a-f]{7,40}\b")
HEADING = re.compile(r"^## ", re.M)
# IMPORT PROVENANCE (#3646).  The public repository is one squashed import of this private
# repository, so its HANDOFF must be able to say, truthfully, "RIGHT NOW reflects private state
# <P>, imported in <I>" -- naming commits the public history does not have.  This optional
# marker lists those foreign commits.  It is deliberately narrow so it cannot become a way to
# silence a stale stamp:
#   * every listed sha must NOT be a commit in this repository (a local, stale sha listed here
#     FAILS -- provenance is by definition foreign);
#   * a provenance sha may appear only in banner PROSE; a `git log` line in the banner must
#     still name the stamp, because that is the command a reader runs to measure drift.
# The private repository carries no such marker, so its behaviour is unchanged.
PROVENANCE = re.compile(r"<!--\s*RIGHT-NOW-IMPORTED-FROM:\s*((?:[0-9a-f]{7,40}\s*)+)-->")


def _same(a: str, b: str) -> bool:
    return a.startswith(b) or b.startswith(a)


def banner_sha_mismatches(text: str, marker_end: int, sha: str,
                          provenance: tuple[str, ...] = ()) -> list[str]:
    """Reader-facing sha copies in the freshness banner that do not name `sha`.

    The banner is everything between the marker and the first "## " heading.  Tokens naming a
    `provenance` sha are accepted outside `git log` lines (see PROVENANCE).  Returns the
    offending tokens in document order, de-duplicated; an empty list means agreement.
    """
    stop = HEADING.search(text, marker_end)
    banner = text[marker_end:stop.start() if stop else len(text)]
    bad: list[str] = []
    for line in banner.splitlines():
        command = "git log" in line
        for tok in BANNER_SHA.findall(line):
            if _same(sha, tok):
                continue          # same commit, possibly abbreviated differently
            if not command and any(_same(p, tok) for p in provenance):
                continue          # declared foreign provenance, cited in prose
            if tok not in bad:
                bad.append(tok)
    return bad


def git(*args: str) -> str:
    return subprocess.run(("git", *args), capture_output=True, text=True, timeout=300).stdout.strip()


def _git_in(cwd: Path | None, *args: str) -> subprocess.CompletedProcess[str]:
    cmd = ("git", "-C", str(cwd), *args) if cwd is not None else ("git", *args)
    return subprocess.run(cmd, capture_output=True, text=True, timeout=300)


def handoff_modified_without_restamp(text: str, sha: str, cwd: Path | None = None) -> bool:
    """True when HANDOFF content changed relative to HEAD without restamping `sha`.

    Falls back to HEAD:docs/HANDOFF.md when HEAD predates the move to docs/dev/HANDOFF.md,
    treating a pure rename with identical content as unmodified while still failing
    content edits whose RIGHT-NOW-VERIFIED-AT marker was not refreshed.
    """
    if _git_in(cwd, "diff", "--quiet", "HEAD", "--", str(HANDOFF)).returncode == 0:
        return False
    head_proc = _git_in(cwd, "show", f"HEAD:{HANDOFF}")
    if head_proc.returncode != 0:
        head_proc = _git_in(cwd, "show", f"HEAD:{LEGACY_HANDOFF}")
    if head_proc.returncode != 0 or head_proc.stdout == text:
        return False
    prev = MARKER.search(head_proc.stdout)
    return bool(prev and prev.group(1) == sha)


def main() -> int:
    if not HANDOFF.exists():
        print(f"check_handoff_freshness: {HANDOFF} not found", file=sys.stderr)
        return 1
    text = HANDOFF.read_text(encoding="utf8")

    m = MARKER.search(text)
    if not m:
        print("check_handoff_freshness: FAIL -- no RIGHT-NOW-VERIFIED-AT marker in "
              f"{HANDOFF}.\n"
              "  Add, near the top:  <!-- RIGHT-NOW-VERIFIED-AT: <full-sha> -->\n"
              "  naming the commit whose tree you actually checked RIGHT NOW against.",
              file=sys.stderr)
        return 1
    sha = m.group(1)

    if git("cat-file", "-t", sha) != "commit":
        print(f"check_handoff_freshness: FAIL -- marker names {sha}, which is not a commit "
              "in this repository.", file=sys.stderr)
        return 1
    if subprocess.run(("git", "merge-base", "--is-ancestor", sha, "HEAD"), timeout=300).returncode != 0:
        print(f"check_handoff_freshness: FAIL -- marker {sha[:9]} is not an ancestor of HEAD. "
              "Stamp a commit this history contains.", file=sys.stderr)
        return 1

    pm = PROVENANCE.search(text)
    provenance = tuple(pm.group(1).split()) if pm else ()
    local = [p for p in provenance if git("cat-file", "-t", p) == "commit"]
    if local:
        print(f"check_handoff_freshness: FAIL -- RIGHT-NOW-IMPORTED-FROM lists {', '.join(local)}, "
              "which this repository has. That marker is only for commits of the repository the "
              "tree was imported from; restamp RIGHT-NOW-VERIFIED-AT instead.", file=sys.stderr)
        return 1

    bad = banner_sha_mismatches(text, m.end(), sha, provenance)
    if bad:
        print(f"check_handoff_freshness: FAIL -- the RIGHT-NOW-VERIFIED-AT marker says {sha}, "
              "but the reader-facing freshness banner below it names "
              f"{', '.join(bad)}.\n"
              "  HANDOFF carries the sha three times: the marker, the sentence a reader reads, "
              "and the `git log <sha>..origin/main` command a reader RUNS. A stale copy hands "
              "that reader the wrong drift while this check says the stamp is fine (#1746).\n"
              "  Restamp every copy in the banner to the same commit.", file=sys.stderr)
        return 1

    log = git("log", "--format=%h %s", f"{sha}..HEAD")
    commits = [l for l in log.splitlines() if l.strip()]

    # Is HANDOFF.md itself modified here, without the marker being refreshed?
    if handoff_modified_without_restamp(text, sha):
        print(f"check_handoff_freshness: FAIL -- {HANDOFF} is modified in this "
              f"checkout but RIGHT-NOW-VERIFIED-AT is unchanged ({sha[:9]}).\n"
              "  If you edited the frontier, restamp it with the commit you verified "
              "against. If your edit does not touch RIGHT NOW, restamp it anyway: it is "
              "cheap, and a marker nobody refreshes is the failure this check exists to "
              "prevent.", file=sys.stderr)
        return 1

    box = RIGHT_NOW.search(text)
    mentioned = set(ISSUE.findall(box.group(1))) if box else set()
    if box is None:
        print("check_handoff_freshness: WARNING -- could not locate the RIGHT NOW section; "
              "drift is reported against the whole file instead.", file=sys.stderr)
        mentioned = set(ISSUE.findall(text))

    unmentioned: list[str] = []
    for line in commits:
        for num in ISSUE.findall(line):
            if num not in mentioned and num not in unmentioned:
                unmentioned.append(num)

    print(f"check_handoff_freshness: marker {sha[:9]}, {len(commits)} commit(s) since.")
    if not commits:
        print("  RIGHT NOW is stamped at HEAD.")
        return 0
    for line in commits[:12]:
        print(f"    {line}")
    if len(commits) > 12:
        print(f"    ... and {len(commits) - 12} more")
    if unmentioned:
        print("  ADVISORY: issue/PR numbers landed since the stamp that RIGHT NOW does not "
              f"mention: {', '.join('#' + n for n in unmentioned)}")
        print("  That is a prompt to re-read, NOT a finding that the box is wrong.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
