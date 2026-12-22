#!/usr/bin/env python3
"""Refuse source comments that record a code port from a project CREDITS.md does not list.

WHY: CREDITS.md ships inside the app and is the one list of people whose code SheepStation
copied or adapted (CONTRIBUTING.md, "Sources and donor policy"). The December 2026 ports were
credited beside the code but left out of that list for two weeks. This makes the omission fail.

A port is a comment that uses a phrase such as "Tier 3 port", "port of" or "adapted from" within
WINDOW_LINES of an upstream project. An upstream project is an `owner/repo` that is a macemu fork,
is written as a GitHub URL, or is linked from CREDITS.md, the lineage ledger or the sources page. Paths such
as `shared/extfs.cpp` match none of those and are ignored.

LIMITS: this reads comments, so it cannot find a port nobody labelled, a project named without its
owner, a new project written as bare `owner/repo` instead of a URL, or a second author in a project that is already listed. A PASS is not a licence review.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE_DIRS = ("SheepShaver", "SheepStation")
SOURCE_SUFFIXES = {".c", ".cpp", ".h", ".hpp", ".hlsl", ".inc", ".m", ".mm", ".py", ".rs", ".sh", ".ts"}
PROJECT_DOCS = (
    "CREDITS.md",
    "docs/UPSTREAM-LINEAGE-SYNC.md",
    "docs/FORK-ECOSYSTEM.md",
    "docs/newworld-boot/glossary-and-sources.md",
)
SECTION_START = "## Code we adapted\n"
SECTION_END = "\n## "
OWN_OWNER = "khawkins98"
WINDOW_LINES = 4

# Projects named beside a port phrase without their code being copied, per file so that a real port
# elsewhere still fails. Keep the reason: an entry claims that no such credit is needed.
NOT_COPIED = {
    # Test oracle that confirmed the AltiVec rounding fix.
    "alollini/shapeshiftshaver": {
        "SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp",
        "SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-fp-vec.cpp",
        "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.hpp",
    },
    # Architecture references; the comments say no code was copied.
    "chromasystemprofessional/zac-os-9": {
        "SheepShaver/src/include/seamless_regions.h",
        "SheepShaver/src/seamless_regions.cpp",
    },
    "mcbridet/blue": {
        "SheepShaver/src/include/seamless_regions.h",
        "SheepShaver/src/seamless_regions.cpp",
    },
    # Fixed the same ARM64 lock separately; the port is from e-z-g.
    "cronocide/macemu": {"SheepShaver/src/Unix/sysdeps.h"},
    # Slot names only, cited as a reverse-engineering reference.
    "elliotnunn/powermac-rom": {"SheepShaver/src/kpx_cpu/src/cpu/ppc/ns_m18_addresses.inc"},
}

PORT = re.compile(
    r"\btier 3\b(?! technique)|\bport(?:ed)? (?:from|of)\b"
    r"|\b(?:backported|adapted|derived|copied|taken) from\b",
    re.IGNORECASE,
)
# "No code was copied from X" and "not derived from X" are the opposite of a port.
DENIED = re.compile(r"\b(?:no|not|never|zero|nothing)\b[^.;]{0,40}$", re.IGNORECASE)
# Any other host counts only as a full URL: https://gitlab.example.org/group/repo.
OTHER_HOST = re.compile(r"https?://(?!github\.com/)([\w.-]*(?:gitlab|codeberg|sr\.ht|bitbucket)[\w.-]*/[\w.~-]+/[\w.-]+)")
SLUG = re.compile(r"(?<![\w./-])(https?://github\.com/)?([A-Za-z0-9][A-Za-z0-9-]*/[A-Za-z0-9][\w.-]*)")
GITHUB_LINK = re.compile(r"github\.com/([A-Za-z0-9][A-Za-z0-9-]*/[A-Za-z0-9][\w.-]*)")
COMMENT_LEAD = re.compile(r"^[\s*/#;]+")


def normalise(slug: str) -> str:
    slug = slug.rstrip(".-").lower()
    return slug[:-4] if slug.endswith(".git") else slug


def known_projects(texts: list[str]) -> set[str]:
    return {normalise(m) for text in texts for link in (GITHUB_LINK, OTHER_HOST) for m in link.findall(text)}


def credited_projects(credits_text: str) -> set[str]:
    """Projects linked under "Code we adapted"; a mention elsewhere is not a port credit."""
    start = credits_text.find(SECTION_START)
    end = credits_text.find(SECTION_END, start + 1)
    if start < 0 or end < 0:
        raise ValueError(f"CREDITS.md needs a {SECTION_START.strip()!r} section with another section after it")
    return known_projects([credits_text[start:end]])


def ports_in(text: str, known: set[str]) -> list[tuple[int, str]]:
    lines = text.splitlines()
    found: dict[str, int] = {}
    for number, line in enumerate(lines):
        # Join the next line so that "ported" / "from" split by a line break still matches here.
        following = COMMENT_LEAD.sub("", lines[number + 1]) if number + 1 < len(lines) else ""
        joined = f"{line.rstrip()} {following}"
        if not any(m.start() < len(line) and not DENIED.search(joined[:m.start()])
                   for m in PORT.finditer(joined)):
            continue
        # Look back one line because "owner/repo hash, Tier 3" often wraps before the phrase.
        nearby = lines[max(0, number - 1):number + WINDOW_LINES]
        window = " ".join(COMMENT_LEAD.sub("", part) for part in nearby)
        for hit in SLUG.finditer(window):
            slug = normalise(hit.group(2))
            owner, repo = slug.split("/", 1)
            upstream = bool(hit.group(1)) or slug in known or re.fullmatch(r"macemu(?:-[\w-]+)?", repo)
            if upstream and owner != OWN_OWNER:
                found.setdefault(slug, number + 1)
        for link in OTHER_HOST.findall(window):
            found.setdefault(normalise(link), number + 1)
    return sorted((line, slug) for slug, line in found.items())


def problems(sources: dict[str, str], known: set[str], credited: set[str]) -> list[str]:
    return [
        f"{path}:{line}: records a port from {slug}, which CREDITS.md does not list"
        for path, text in sorted(sources.items())
        for line, slug in ports_in(text, known)
        if slug not in credited and path not in NOT_COPIED.get(slug, ())
    ]


def tracked_sources(root: Path) -> dict[str, str]:
    names = subprocess.run(
        ["git", "-C", str(root), "ls-files", "-z", "--", *SOURCE_DIRS],
        check=True, capture_output=True, text=True, timeout=30,
    ).stdout.split("\0")
    paths = [root / name for name in names if name and Path(name).suffix in SOURCE_SUFFIXES]
    # SheepShaver/src links to many files in shared/; read each file once.
    return {
        str(path.relative_to(root)): path.read_text(encoding="utf-8", errors="replace")
        for path in paths if path.is_file() and not path.is_symlink()
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=ROOT)
    root = parser.parse_args(argv).root
    known = known_projects([(root / name).read_text(encoding="utf-8") for name in PROJECT_DOCS])
    credited = credited_projects((root / "CREDITS.md").read_text(encoding="utf-8"))
    sources = tracked_sources(root)
    found = problems(sources, known, credited)
    for problem in found:
        print(problem, file=sys.stderr)
    if found:
        print("Add the author and a link to the project under 'Code we adapted' in CREDITS.md, "
              "or explain in NOT_COPIED why no code was copied.", file=sys.stderr)
    ports = sum(len(ports_in(text, known)) for text in sources.values())
    print(f"upstream-credits: {'FAIL' if found else 'PASS'} files={len(sources)} ports={ports} "
          "scope=labelled_ports_only")
    # Zero ports means the scan broke: the tree has carried labelled ports since June 2026.
    return 1 if found or not ports else 0


if __name__ == "__main__":
    raise SystemExit(main())
