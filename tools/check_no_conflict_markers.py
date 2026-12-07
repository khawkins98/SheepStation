#!/usr/bin/env python3
"""Fail if any tracked text file still contains a git conflict marker.

WHY THIS EXISTS: on 2026-09-03 a merge left `<<<<<<< HEAD` / `=======` /
`>>>>>>> branch` in docs/newworld-boot/I1151-README.md, and the change was
COMMITTED AND PUSHED with all six then-existing doc gates green. None of them
looks at raw text: the budget gate counts lines, the link gate resolves links,
the tally gate parses table rows, the premise gate reads prose. A conflict
marker is invisible to every one of them, and in a corpus where six lanes merge
into one router table per day that is a recurring shape, not a one-off.

The specific trap: an "ours-empty" conflict (`<<<<<<< HEAD` immediately followed
by `=======`) renders almost invisibly in a diff review and leaves a document
that still reads correctly to a human skimming the rendered Markdown.

WHAT IT CANNOT DO: it detects the MARKERS, not a bad resolution. A merge
resolved incorrectly but cleanly is invisible here, and no lexical gate can see
that -- it is a fact about intent, not text.
"""
import re
import subprocess
import sys

# A marker only counts at the start of a line. `=======` needs a length guard so
# a Markdown setext heading underline (`====`) is not mistaken for one.
PATTERNS = (
    re.compile(r"^<{7}\s"),
    re.compile(r"^={7}$"),
    re.compile(r"^>{7}\s"),
)
SKIP_SUFFIXES = (".png", ".jpg", ".jpeg", ".gif", ".pdf", ".ico", ".zip", ".bin")


def main() -> int:
    try:
        files = subprocess.run(
            ["git", "ls-files"], capture_output=True, text=True, check=True, timeout=300
        ).stdout.split("\n")
    except (subprocess.CalledProcessError, FileNotFoundError) as exc:
        print(f"check_no_conflict_markers: FAIL cannot list tracked files: {exc}",
              file=sys.stderr)
        return 2

    files = [f for f in files if f and not f.lower().endswith(SKIP_SUFFIXES)]
    # Print the denominator BEFORE any verdict: a bare "clean" is
    # indistinguishable from "I scanned nothing", which is this project's
    # commonest way of being fooled.
    scanned = 0
    hits = []
    for path in files:
        try:
            with open(path, "r", encoding="utf-8", errors="strict") as fh:
                lines = fh.read().split("\n")
        except (OSError, UnicodeDecodeError):
            continue  # binary or unreadable; not our business
        scanned += 1
        for n, line in enumerate(lines, 1):
            if any(p.match(line) for p in PATTERNS):
                hits.append((path, n, line[:60]))

    print(f"check_no_conflict_markers: scanned {scanned} of {len(files)} "
          f"tracked text files")
    if scanned == 0:
        print("check_no_conflict_markers: FAIL scanned ZERO files -- the tool is "
              "blind; fix it rather than trusting its silence.", file=sys.stderr)
        return 1
    for path, n, text in hits:
        print(f"  CONFLICT MARKER  {path}:{n}  {text!r}", file=sys.stderr)
    if hits:
        print(f"check_no_conflict_markers: FAIL {len(hits)} marker(s) -- an "
              "unresolved merge was committed.", file=sys.stderr)
        return 1
    print("check_no_conflict_markers: no conflict markers in tracked text")
    return 0


if __name__ == "__main__":
    sys.exit(main())
