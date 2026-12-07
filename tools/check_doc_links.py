#!/usr/bin/env python3
"""check_doc_links.py -- every Markdown link in an active doc must resolve AS RENDERED.

WHY THIS EXISTS, and why it does not reuse docs_inventory.py's classifier:

A Markdown link `[text](target)` is resolved by a renderer relative to the file it
appears in -- never relative to the repo root. docs_inventory.py deliberately accepts
both spellings, because this repo genuinely uses repo-root-form paths in prose. That
tolerance makes it STRUCTURALLY BLIND to the failure this script catches: a repo-root
path sitting inside a relative link classifies `repo-ok` there while rendering broken.

During the #392 pass that blindness nearly shipped 27 broken links green. The rule
earned from it: `repo-broken` is not a valid success signal for link correctness. This
check resolves source-relative ONLY, which is the semantics a reader actually gets.

Scope: tracked *.md outside docs/archive/. Archived docs are historical records and are
expected to contain pre-move paths.

Anchors (`FILE.md#anchor` and same-file `#anchor`) ARE checked (#1255): the cited anchor
must be present in the target file as either an explicit `<a id="...">`/`<a name="...">`
tag or a GitHub-style heading slug (lowercase, spaces to hyphens, punctuation stripped,
duplicate slugs suffixed `-1`, `-2`, ... in heading order -- see `slugify()`/`file_anchors()`).
This is presence, not correctness: an anchor that exists but whose section no longer
matches the link's implied meaning (content drifted out from under a stable id) is NOT
detected -- that is a semantic check, not a mechanical one, and is out of scope by design
(see #1255). Anchor matching is exact-case; GitHub's own slugs are always lowercase, so a
link using a different case than the generated slug will be reported even though GitHub's
renderer may still resolve it leniently in some cases -- narrow that gap if it ever fires.

Not checked, deliberately: external URLs, absolute paths (proprietary assets live at
/Users/Shared/macemu/...), and targets containing spaces (prose, not paths).

Usage:
    check_doc_links.py [-v]
Exit 0 if every link resolves, 1 otherwise (naming each with file:line).
"""
import os
import re
import subprocess
import sys
import unicodedata

LINK = re.compile(r"\]\(([^)]+)\)")
SKIP_PREFIX = ("http://", "https://", "mailto:")
EXCLUDE_DIRS = ("docs/archive/",)


def repo_root() -> str:
    return subprocess.run(
        ["git", "rev-parse", "--show-toplevel"],
        capture_output=True, text=True, check=True, timeout=300,
    ).stdout.strip()


def tracked_markdown(root: str):
    out = subprocess.run(
        ["git", "ls-files", "--", "*.md"],
        cwd=root, capture_output=True, text=True, check=True, timeout=300,
    ).stdout.split()
    return [f for f in out if not f.startswith(EXCLUDE_DIRS)]


# A link inside code is documentation ABOUT a link, not a link. Both forms bite:
# a fenced block showing example markdown, and an inline span quoting a pattern.
# The second one actually fired -- CONTRIBUTING.md documents the banned
# `Generated with [Claude Code](...)` footer, and the checker tried to resolve
# "..." as a path. Stripping code before matching is the fix; the alternative,
# rewording prose to appease the tool, would make the docs worse to read.
FENCE = re.compile(r"^\s*(`{3,}|~{3,})(.*)$")
INLINE_CODE = re.compile(r"`[^`]*`")


class FenceTracker:
    """CommonMark-style fenced-block state, one line at a time.

    Why: toggling on every ``` line desyncs on a ```` fence that SHOWS a ``` block
    (the inner line closes nothing in a renderer, but a toggle treats it as a close
    and starts reading the rest of the example as live links). A fence closes only
    on a line of the SAME character, at least as long as the opener, with nothing
    after it. Leading indentation is accepted, as before, so fences inside list items
    keep working. tools/public_export.py imports this class so the exporter's link
    rewriter and this checker always agree on what is code.
    """

    def __init__(self):
        self.opener = None  # (char, length) while inside a fence

    def in_code(self, line: str) -> bool:
        """Advance over `line`; True when it is a fence line or inside a fence."""
        m = FENCE.match(line.rstrip("\r\n"))
        if self.opener is None:
            # A backtick fence's info string may not contain a backtick (CommonMark).
            if m and not (m.group(1)[0] == "`" and "`" in m.group(2)):
                self.opener = (m.group(1)[0], len(m.group(1)))
                return True
            return False
        if (m and m.group(1)[0] == self.opener[0] and len(m.group(1)) >= self.opener[1]
                and not m.group(2).strip()):
            self.opener = None
        return True

# GitHub's heading-slug algorithm (reverse-engineered from github-slugger, the
# library GitHub itself uses): lowercase, drop a fixed punctuation class (ASCII
# punctuation minus `-`/`_`, plus the Unicode General/Supplemental Punctuation
# blocks -- this is what eats an em dash), THEN turn every remaining space into
# a hyphen. Order matters: a punctuation char removed from between two spaces
# leaves the two spaces adjacent, which is why "(A-traps) — the" slugs to
# "a-traps--the" with a DOUBLE hyphen, not a single one. Collapsing runs of
# hyphens here would silently disagree with real GitHub anchors.
_SLUG_STRIP_RE = re.compile(
    r"[ -⁯⸀-⹿\\'!\"#$%&()*+,./:;<=>?@\[\]^`{|}~]"
)
HEADING = re.compile(r"^(#{1,6})\s+(.+?)\s*#*\s*$")
# `<a id="...">` and the older `<a name="...">` form are both real anchors a
# link can target; GitHub renders either as a jump target.
ANCHOR_TAG = re.compile(r'<a\s[^>]*\b(?:id|name)=["\']([^"\']+)["\']', re.IGNORECASE)
MD_LINK_TEXT = re.compile(r"!?\[([^\]]*)\]\([^)]*\)")


def _strip_emoji(text: str) -> str:
    """GitHub's slugger drops emoji entirely rather than transliterating them --
    confirmed against two live anchors in this repo (SheepShaver/docs/DIAGNOSTICS.md
    headings starting `⚠`/`⚠️`): the emoji vanishes and leaves its
    neighbouring space to become the slug's leading hyphen, e.g. "⚠️ Which
    engine..." -> "-which-engine...". Symbol-category codepoints (Unicode general
    category `So`, which covers emoji, dingbats, and misc technical/pictographic
    symbols) plus variation selectors and the zero-width joiner are dropped; other
    scripts and math/punctuation symbols are left alone since nothing in this repo's
    headings exercised them.
    """
    return "".join(
        ch for ch in text
        if not (unicodedata.category(ch) == "So" or 0xFE00 <= ord(ch) <= 0xFE0F or ord(ch) == 0x200D)
    )


def slugify(heading_text: str) -> str:
    """GitHub-style heading slug. See the algorithm note above `_SLUG_STRIP_RE`."""
    text = MD_LINK_TEXT.sub(r"\1", heading_text)
    # Emoji removal is NOT followed by a strip(): dropping a leading emoji
    # exposes the space that used to separate it from the heading text, and
    # GitHub's own anchors keep that space as a leading hyphen (see
    # `_strip_emoji`'s docstring) -- stripping it here would silently disagree.
    text = _strip_emoji(text).lower()
    text = _SLUG_STRIP_RE.sub("", text)
    return text.replace(" ", "-")


def file_anchors(path: str):
    """Return the set of anchors resolvable inside `path`: explicit `<a id/name>`
    tags plus GitHub heading slugs, the latter de-duplicated the way GitHub does
    (repeat slug N gets a `-1`, `-2`, ... suffix, in document order)."""
    anchors = set()
    seen_slug_counts = {}
    try:
        with open(path, encoding="utf-8", errors="replace") as fh:
            fences = FenceTracker()
            for line in fh:
                if fences.in_code(line):
                    continue
                for m in ANCHOR_TAG.finditer(line):
                    anchors.add(m.group(1))
                hm = HEADING.match(line)
                if not hm:
                    continue
                base = slugify(hm.group(2))
                if not base:
                    continue
                if base in seen_slug_counts:
                    seen_slug_counts[base] += 1
                    anchors.add(f"{base}-{seen_slug_counts[base]}")
                else:
                    seen_slug_counts[base] = 0
                    anchors.add(base)
    except FileNotFoundError:
        pass
    return anchors


def link_targets(path: str):
    """Yield (line_no, target, anchor) for each link worth resolving. `target` is
    '' for a same-file `#anchor` link. `anchor` is None when the link has none."""
    with open(path, encoding="utf-8", errors="replace") as fh:
        fences = FenceTracker()
        for lineno, line in enumerate(fh, 1):
            if fences.in_code(line):
                continue
            line = INLINE_CODE.sub("", line)
            for m in LINK.finditer(line):
                raw = m.group(1).strip()
                if not raw or raw.startswith(SKIP_PREFIX):
                    continue
                if raw.startswith("#"):
                    target, anchor = "", raw[1:]
                else:
                    target, _, anchor = raw.partition("#")
                    target = target.strip()
                    anchor = anchor if _ else None
                if target.startswith("/"):
                    continue  # absolute paths: proprietary assets, out of scope
                if not target and anchor is None:
                    continue
                if target and ("://" in target or " " in target):
                    continue
                yield lineno, target, (anchor or None)


def check(root: str, verbose: bool = False):
    """Return a list of (file, line, target) that do not resolve source-relative,
    or whose cited anchor is absent from the (existing) target file."""
    broken = []
    checked = 0
    anchor_cache = {}

    def anchors_for(abs_path):
        if abs_path not in anchor_cache:
            anchor_cache[abs_path] = file_anchors(abs_path)
        return anchor_cache[abs_path]

    for rel in tracked_markdown(root):
        src_dir = os.path.dirname(os.path.join(root, rel))
        for lineno, target, anchor in link_targets(os.path.join(root, rel)):
            checked += 1
            dest_abs = os.path.join(src_dir, target) if target else os.path.join(root, rel)
            dest_display = target or "#" + (anchor or "")
            if not os.path.exists(dest_abs):
                broken.append((rel, lineno, dest_display))
                continue
            if anchor and os.path.isfile(dest_abs) and anchor not in anchors_for(dest_abs):
                label = f"{target}#{anchor}" if target else f"#{anchor}"
                broken.append((rel, lineno, label))
    if verbose:
        print(f"check_doc_links: {checked} link(s) checked", file=sys.stderr)
    return broken


def main(argv):
    verbose = "-v" in argv or "--verbose" in argv
    root = repo_root()
    broken = check(root, verbose=verbose)
    for rel, lineno, target in broken:
        print(f"BROKEN: {rel}:{lineno}: `{target}` does not resolve from {os.path.dirname(rel) or '.'}/")
    if broken:
        print(f"check_doc_links: {len(broken)} unresolved link(s)")
        return 1
    print("check_doc_links: all Markdown links resolve as rendered")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
