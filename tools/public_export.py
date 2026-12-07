#!/usr/bin/env python3
"""public_export.py -- build the curated public tree from one private commit (#3646).

WHY (technical).  The 1.0 public repository is the real upstream SheepShaver history
plus ONE squashed import commit of a curated tree.  The curation (no docs/archive/,
most of docs/planning/ and docs/newworld-boot/ private) must be reproducible from a
named source commit and reviewable as data, not a hand-run `rm` list.  Removing files
also breaks the tree's own doc gates: check_doc_links.py fails on every Markdown link
into a removed file, and check_claim_references.py fails on registry entries naming
one.  This tool exports the tracked tree minus tools/public-export.toml's exclusions,
rewrites those links as pinned links into the private archive at the source SHA, filters
the claim registry, and can run the checkers INSIDE the exported tree.

WHY (plain).  The private repo stays whole; the public one gets a clean copy whose links
still go somewhere (the private archive, on request) and whose own checks still pass.

WHAT IT DOES NOT DO, so nobody mistakes a clean run for more:
  * It never deletes, moves or commits anything in the source repository, and never
    creates or pushes a repository.  The output is a plain directory.
  * Links are rewritten in *.md only, outside code spans and fences (the fence rules
    are check_doc_links.py's own): inline links and images, including titled,
    `<bracketed>`, parenthesised, `?query` and percent-encoded destinations,
    reference definitions (not footnotes), and HTML href/src.  Anything that still
    resolves to an excluded path afterwards fails the export with file:line.
    Path MENTIONS in prose, code comments, JSON or shell are counted in the report
    ("unrewritten mentions") and left alone by maintainer decision: they are history.
  * Bare `#N` issue/PR references in Markdown become `[#N](<archive>/issues/N)` links
    into the private archive ([issue_refs] in the manifest), because the public tracker
    restarts at #1 and a bare `#N` would resolve to an unrelated public issue.  Only
    prose is touched; see rewrite_issue_refs_line and ref_is_skipped for the skip rules.
    The quoted strings of a generator's source ([[issue_refs.generated]]) get the same
    rewrite so its view still regenerates byte-identically.  Code comments, JSON and
    other non-Markdown files keep their bare `#N` by maintainer decision (revisitable).
    Private commit IDs are untouched.
  * A pass of --check means the listed checkers passed in the export.  Tests, builds
    and other gates are not run; their absence is UNMEASURED, not passing.
  * Content scanning (ROM listings, secrets) is out of scope; only the manifest's
    `forbidden_text` strings are searched for.
  * [[replace]] ships a different tracked file's bytes at a path (for example a
    trimmed public CHANGELOG.md).  Both files are read from the SOURCE COMMIT, never
    the working copy, so the result stays reproducible; a missing or non-regular
    source or target fails the export.  The replacement source itself is not
    shipped at its own path.  The replaced text then gets the same link and `#N`
    rewrites as any other file.

Usage:
    public_export.py --out DIR [--rev HEAD] [--repo .] [--manifest FILE]
                     [--report FILE] [--remote origin] [--check [--strict]]
By default the manifest is read FROM THE SOURCE COMMIT, so a rerun of the same SHA
gives the same tree.  The source commit must be on a branch of --remote, because the
rewritten links pin it.  The report records the tool version and sha256 and the
manifest sha256; nothing is added to the exported tree itself, so the tree stays
exactly "source minus exclusions plus rewrites".  Exit 0 on success, 1 on a failed
check, a residual private link, forbidden text, or a warning or advisory failure
under --strict, 2 on a usage or setup error.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import posixpath
import re
import shutil
import subprocess
import sys
import tomllib
import urllib.parse
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path

DEFAULT_MANIFEST = "tools/public-export.toml"
TOOL_VERSION = "5"
UNREVIEWED_GROUP = "UNREVIEWED file in a curated directory (default-deny; review it in the manifest)"
REPLACE_SOURCE_GROUP = "Replacement source: its bytes ship at the [[replace]] target path instead"
WITHDRAWN_STATUSES = ("WITHDRAWN", "PARTLY_WITHDRAWN")


def _load_doc_links():
    """Import check_doc_links.py from this directory for its fence and code-span rules.

    Why: the rewriter and the checker must agree on what is code. Sharing the
    checker's FenceTracker and INLINE_CODE (instead of a copy) keeps them from
    drifting, e.g. on a ```` fence that shows a ``` block.
    """
    spec = importlib.util.spec_from_file_location(
        "ns_check_doc_links", Path(__file__).resolve().with_name("check_doc_links.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


_DOC_LINKS = _load_doc_links()
FenceTracker = _DOC_LINKS.FenceTracker
INLINE_CODE = _DOC_LINKS.INLINE_CODE
# Reference definition `[id]: dest`, but NOT a footnote `[^id]: text`: a
# footnote's body is prose (its inline links are handled like any other line).
REF_DEF = re.compile(r"^ {0,3}\[(?!\^)[^\]]+\]:[ \t]*(<[^>]*>|\S+)")
HTML_ATTR = re.compile(r"""\b(?:href|src)\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>"']+))""", re.I)
SCHEME = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*:")
# Residual net: where a link destination STARTS, for the fail-closed scan.
DEST_START = re.compile(r"""\]\(\s*<?|\b(?:href|src)\s*=\s*["']?""", re.I)
# Repo-root-form path mentions in any text file, for the report only.
MENTION = re.compile(r"(?<![A-Za-z0-9_./-])((?:docs|tools|SheepShaver|shared|SheepStation)/[A-Za-z0-9_./@+-]+)")


class ExportError(Exception):
    pass


# ------------------------------------------------------------------ manifest

def glob_to_regex(pattern: str) -> re.Pattern:
    """Translate a manifest pattern to an anchored regex.

    `**` crosses `/`; `*` and `?` do not; `[...]` is a character class; a
    trailing `/` means everything under that directory.  fnmatch is not used
    because its `*` crosses `/`, which would let `docs/planning/20*` swallow
    files in subdirectories.
    """
    if pattern.endswith("/"):
        pattern += "**"
    out, i = [], 0
    while i < len(pattern):
        c = pattern[i]
        if pattern.startswith("**/", i):
            # Zero or more directories, as in gitignore: `**/*.md` must also match a
            # root-level README.md, which `.*/` alone would miss.
            out.append("(?:.*/)?")
            i += 3
        elif pattern.startswith("**", i):
            out.append(".*")
            i += 2
        elif c == "*":
            out.append("[^/]*")
            i += 1
        elif c == "?":
            out.append("[^/]")
            i += 1
        elif c == "[":
            j = pattern.find("]", i + 1)
            if j < 0:
                raise ExportError(f"unclosed [ in pattern {pattern!r}")
            out.append(pattern[i:j + 1])
            i = j + 1
        else:
            out.append(re.escape(c))
            i += 1
    return re.compile("".join(out) + r"\Z")


@dataclass
class Group:
    reason: str
    patterns: list[str]
    regexes: list[re.Pattern] = field(default_factory=list)

    def matches(self, path: str) -> bool:
        return any(r.match(path) for r in self.regexes)


@dataclass
class Manifest:
    archive_url: str
    excludes: list[Group]
    keeps: list[Group]
    check_commands: list[list[str]]
    advisory_commands: list[list[str]]
    forbidden_text: list[str]
    claim_registry: str | None
    curated_dirs: list[str]
    reviewed_public: list[Group]
    issue_refs: "IssueRefs | None" = None
    replaces: list["Replace"] = field(default_factory=list)


@dataclass
class Replace:
    """[[replace]]: ship `source`'s blob at `path` in place of `path`'s own blob."""
    path: str
    source: str
    reason: str


def _replaces(raw) -> list[Replace]:
    out, seen = [], set()
    for n, entry in enumerate(raw or []):
        path, src = entry.get("path"), entry.get("from")
        why = str(entry.get("reason", "")).strip()
        if not (isinstance(path, str) and path and isinstance(src, str) and src and why):
            raise ExportError(f"[[replace]] #{n + 1} needs path, from and reason")
        if path == src:
            raise ExportError(f"[[replace]] #{n + 1}: path and from are the same file")
        if path in seen:
            raise ExportError(f"[[replace]] #{n + 1}: {path} is replaced twice")
        seen.add(path)
        out.append(Replace(path, src, why))
    targets = {r.path for r in out}
    for r in out:
        if r.source in targets:
            raise ExportError(f"[[replace]]: {r.source} is both a target and a source")
    return out


# Below this number a `#N` is rewritten only when an issue/PR word introduces it
# (ref_is_skipped).  Measured on the 2026-12-03 export: rewrites at N >= 100 had no
# false positives in review samples, while about a third of N < 100 were ordinals
# (`audit #6`, `checks #1/#3/#4`, POKE-LEDGER row ids).
DEFAULT_MIN_UNQUALIFIED = 100


@dataclass
class IssueRefs:
    """[issue_refs]: rewrite bare `#N` in matching files to a link into `<repo>`.

    `max_issue` and `min_unqualified` are the false-positive guards (see ref_is_skipped);
    `generated` names generator-owned outputs whose SOURCE is rewritten too.
    """
    repo: str
    globs: list[str] = field(default_factory=lambda: list(DEFAULT_ISSUE_REF_GLOBS))
    max_issue: int | None = None
    min_unqualified: int = DEFAULT_MIN_UNQUALIFIED
    generated: list["GeneratedPair"] = field(default_factory=list)
    regexes: list[re.Pattern] = field(default_factory=list)

    def __post_init__(self):
        if not self.regexes:
            self.regexes = [glob_to_regex(g) for g in self.globs]

    def matches(self, path: str) -> bool:
        return any(r.match(path) for r in self.regexes)

    def url(self, n: str) -> str:
        return f"https://github.com/{self.repo}/issues/{n}"


@dataclass
class GeneratedPair:
    """A Markdown view a checker regenerates from a source file and compares.

    The view is rewritten like any Markdown; the source's quoted string values get
    the same link and `#N` rewrites, so the regenerated view still matches.  The
    named checker (in [checks]) is what proves the two transforms agreed.
    """
    output: str
    source: str
    reason: str


DEFAULT_ISSUE_REF_GLOBS = ["**/*.md"]
OWNER_REPO = re.compile(r"[A-Za-z0-9][A-Za-z0-9-]*/[A-Za-z0-9._-]+\Z")


def _issue_refs(raw) -> IssueRefs | None:
    if raw is None:
        return None
    if not isinstance(raw.get("enabled"), bool):
        raise ExportError("[issue_refs].enabled must be true or false")
    if not raw["enabled"]:
        return None
    repo = str(raw.get("repo", ""))
    if not OWNER_REPO.match(repo):
        raise ExportError("[issue_refs].repo must be owner/repo")
    globs = raw.get("globs", DEFAULT_ISSUE_REF_GLOBS)
    if not globs or not all(isinstance(g, str) and g for g in globs):
        raise ExportError("[issue_refs].globs must be a non-empty list of patterns")
    max_issue = raw.get("max_issue")
    if max_issue is not None and (not isinstance(max_issue, int) or isinstance(max_issue, bool)
                                  or max_issue < 1):
        raise ExportError("[issue_refs].max_issue must be a positive integer")
    min_unq = raw.get("min_unqualified", DEFAULT_MIN_UNQUALIFIED)
    if not isinstance(min_unq, int) or isinstance(min_unq, bool) or min_unq < 1:
        raise ExportError("[issue_refs].min_unqualified must be a positive integer")
    if "skip_after_keywords" in raw:
        raise ExportError("[issue_refs].skip_after_keywords was replaced by min_unqualified")
    generated = []
    for n, g in enumerate(raw.get("generated", [])):
        out, src, why = g.get("output"), g.get("source"), str(g.get("reason", "")).strip()
        if not (isinstance(out, str) and out and isinstance(src, str) and src and why):
            raise ExportError(f"[[issue_refs.generated]] #{n + 1} needs output, source and reason")
        generated.append(GeneratedPair(out, src, why))
    return IssueRefs(repo, list(globs), max_issue, min_unq, generated)


def _groups(raw, kind: str) -> list[Group]:
    groups = []
    for n, entry in enumerate(raw or []):
        reason = str(entry.get("reason", "")).strip()
        paths = entry.get("paths") or []
        if not reason:
            raise ExportError(f"[[{kind}]] #{n + 1} needs a non-empty reason")
        if not paths or not all(isinstance(p, str) and p for p in paths):
            raise ExportError(f"[[{kind}]] #{n + 1} ({reason}) needs a non-empty paths list")
        groups.append(Group(reason, list(paths), [glob_to_regex(p) for p in paths]))
    return groups


def parse_manifest(text: str) -> Manifest:
    try:
        data = tomllib.loads(text)
    except tomllib.TOMLDecodeError as e:
        raise ExportError(f"manifest is not valid TOML: {e}") from e
    export = data.get("export", {})
    url = str(export.get("archive_url", "")).rstrip("/")
    if not url.startswith("https://"):
        raise ExportError("[export].archive_url must be an https:// URL")
    checks = data.get("checks", {})
    commands, advisory = checks.get("commands", []), checks.get("advisory", [])
    for name, value in (("commands", commands), ("advisory", advisory)):
        if not all(isinstance(c, list) and c and all(isinstance(a, str) for a in c) for c in value):
            raise ExportError(f"[checks].{name} must be a list of non-empty argv lists")
    curated = data.get("curated", {})
    reviewed = curated.get("reviewed_public", [])
    return Manifest(
        archive_url=url,
        excludes=_groups(data.get("exclude"), "exclude"),
        keeps=_groups(data.get("keep"), "keep"),
        check_commands=commands,
        advisory_commands=advisory,
        forbidden_text=list(export.get("forbidden_text", [])),
        claim_registry=data.get("claim_registry", {}).get("path"),
        curated_dirs=[d if d.endswith("/") else d + "/" for d in curated.get("dirs", [])],
        reviewed_public=_groups([{"reason": "reviewed public", "paths": reviewed}], "curated")
        if reviewed else [],
        issue_refs=_issue_refs(data.get("issue_refs")),
        replaces=_replaces(data.get("replace")),
    )


# ----------------------------------------------------------------------- git

def git(repo: Path, *args: str, binary: bool = False) -> str | bytes:
    proc = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, timeout=600)
    if proc.returncode != 0:
        raise ExportError(f"git {' '.join(args)} failed: {proc.stderr.decode(errors='replace').strip()}")
    return proc.stdout if binary else proc.stdout.decode()


@dataclass
class Entry:
    mode: str
    kind: str
    oid: str
    size: int
    path: str


def remote_refs_containing(repo: Path, sha: str, remote: str) -> list[str]:
    """Remote-tracking refs of `remote` that contain `sha`; refuse when there are none.

    Why: every rewritten link pins `sha` in the private archive's URLs. A commit
    that exists only locally would make all of them 404. This checks the local
    view of the remote, so run `git fetch` first.
    """
    out = git(repo, "branch", "-r", "--contains", sha)
    refs = [r.strip() for r in out.splitlines() if r.strip().startswith(remote + "/")]
    if not refs:
        raise ExportError(f"{sha} is not on any {remote}/ branch (push it and fetch, "
                          f"or the pinned archive links would 404)")
    return refs


def list_tree(repo: Path, sha: str) -> list[Entry]:
    raw = git(repo, "ls-tree", "-r", "-l", "-z", "--full-tree", sha, binary=True)
    entries = []
    for rec in raw.split(b"\0"):
        if not rec:
            continue
        meta, path = rec.split(b"\t", 1)
        mode, kind, oid, size = meta.decode().split()
        entries.append(Entry(mode, kind, oid, int(size) if size != "-" else 0, path.decode()))
    return entries


def write_blobs(repo: Path, entries: list[Entry], out: Path) -> None:
    """Write blobs with `git cat-file --batch`, not `git archive`.

    Why: git archive applies export-ignore/export-subst attributes, which would make
    the output depend on attribute files rather than on the manifest alone.
    """
    proc = subprocess.Popen(["git", "-C", str(repo), "cat-file", "--batch"],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        for e in entries:
            proc.stdin.write(e.oid.encode() + b"\n")
            proc.stdin.flush()
            header = proc.stdout.readline().split()
            if len(header) != 3 or header[1] != b"blob":
                raise ExportError(f"cat-file could not read {e.path}: {header!r}")
            data = proc.stdout.read(int(header[2]))
            proc.stdout.read(1)
            dest = out / e.path
            dest.parent.mkdir(parents=True, exist_ok=True)
            if e.mode == "120000":
                os.symlink(data.decode(), dest)
            else:
                dest.write_bytes(data)
                # Explicit modes, not the umask: two runs must give identical trees.
                dest.chmod(0o755 if e.mode == "100755" else 0o644)
    finally:
        proc.stdin.close()
        proc.wait(timeout=60)
        proc.stdout.close()


# ------------------------------------------------------------ classification

@dataclass
class Plan:
    exported: list[Entry]
    excluded: list[Entry]
    skipped: list[Entry]          # submodules and other non-blob entries
    excluded_by_group: dict[str, list[str]]
    kept_overrides: dict[str, list[str]]
    unreviewed: list[str]
    unused_patterns: list[str]
    replaced: list[dict] = field(default_factory=list)


def apply_replaces(entries: list[Entry], plan: Plan, replaces: list[Replace]) -> None:
    """Swap each [[replace]] target's blob for its source's, in place in `plan`.

    WHY (technical): the target keeps its path and mode but takes the source's oid
    and size, so write_blobs, the byte counts and every later rewrite treat it like
    any exported file.  The source is moved to `excluded`, so it is not shipped twice
    and a Markdown link to it is rewritten into the archive.  Both blobs come from
    the source commit's tree, so the output depends only on the commit.
    WHY (plain): the public repo gets the trimmed file under the familiar name, and
    a typo in the manifest stops the export instead of shipping the private file.
    Not established: that the replacement's CONTENT is right; review owns that.
    """
    by_path = {e.path: e for e in entries}
    for r in replaces:
        src, dst = by_path.get(r.source), by_path.get(r.path)
        if src is None or src.kind != "blob" or src.mode == "120000":
            raise ExportError(f"[[replace]] source {r.source} is not a regular tracked file "
                              f"at the source commit")
        if dst is None or dst.kind != "blob" or dst.mode == "120000":
            raise ExportError(f"[[replace]] target {r.path} is not a regular tracked file "
                              f"at the source commit")
        idx = next((i for i, e in enumerate(plan.exported) if e.path == r.path), None)
        if idx is None:
            raise ExportError(f"[[replace]] target {r.path} is excluded; replacing it would "
                              f"ship nothing")
        plan.exported[idx] = Entry(dst.mode, "blob", src.oid, src.size, dst.path)
        if src in plan.exported:
            plan.exported.remove(src)
            plan.excluded.append(src)
            plan.excluded_by_group.setdefault(REPLACE_SOURCE_GROUP, []).append(src.path)
        plan.replaced.append({"path": r.path, "from": r.source, "reason": r.reason,
                              "bytes_before": dst.size, "bytes_after": src.size})


def classify(entries: list[Entry], m: Manifest) -> Plan:
    exported, excluded, skipped = [], [], []
    by_group: dict[str, list[str]] = defaultdict(list)
    overrides: dict[str, list[str]] = defaultdict(list)
    used: set[str] = set()
    for e in entries:
        if e.kind != "blob":
            skipped.append(e)
            continue
        hit = next((g for g in m.excludes if g.matches(e.path)), None)
        keep = next((g for g in m.keeps if g.matches(e.path)), None)
        for g in m.excludes + m.keeps + m.reviewed_public:
            for pat, rx in zip(g.patterns, g.regexes):
                if rx.match(e.path):
                    used.add(pat)
        # Curated directories are default-deny: a file there ships only when it is
        # listed as reviewed-public or kept. Why: a new campaign note must not
        # reach the public tree because nobody remembered to exclude it.
        unreviewed_here = (not hit and not keep
                           and any(e.path.startswith(d) for d in m.curated_dirs)
                           and not any(g.matches(e.path) for g in m.reviewed_public))
        if hit and keep:
            overrides[keep.reason].append(e.path)
            exported.append(e)
        elif hit:
            by_group[hit.reason].append(e.path)
            excluded.append(e)
        elif unreviewed_here:
            by_group[UNREVIEWED_GROUP].append(e.path)
            excluded.append(e)
        else:
            exported.append(e)
    unreviewed = sorted(by_group.get(UNREVIEWED_GROUP, []))
    all_patterns = [p for g in m.excludes + m.keeps + m.reviewed_public for p in g.patterns]
    unused = sorted({p for p in all_patterns if p not in used})
    return Plan(exported, excluded, skipped, dict(by_group), dict(overrides), unreviewed, unused)


# ------------------------------------------------------------- link rewriting

@dataclass
class LinkIndex:
    excluded_files: set[str]
    source_dirs: set[str]
    exported_dirs: set[str]
    archive_url: str
    sha: str

    @classmethod
    def build(cls, plan: Plan, archive_url: str, sha: str) -> "LinkIndex":
        def dirs(paths):
            out = set()
            for p in paths:
                d = posixpath.dirname(p)
                while d:
                    out.add(d)
                    d = posixpath.dirname(d)
            return out
        return cls({e.path for e in plan.excluded},
                   dirs(e.path for e in plan.exported + plan.excluded),
                   dirs(e.path for e in plan.exported), archive_url, sha)

    def private_url(self, path: str) -> str | None:
        """Archive URL when `path` (repo-relative) exists only in the private tree."""
        path = path.rstrip("/")
        quoted = urllib.parse.quote(path, safe="/")
        if path in self.excluded_files:
            return f"{self.archive_url}/blob/{self.sha}/{quoted}"
        if path in self.source_dirs and path not in self.exported_dirs:
            return f"{self.archive_url}/tree/{self.sha}/{quoted}"
        return None

    def resolve(self, src: str, raw: str) -> tuple[str, str] | None:
        """(private_path, new_target) when `raw`, a link destination in `src`,
        resolves to a path that exists only in the private tree; else None.

        Handles `../`, percent-encoding (decoded for lookup), `?query` and
        `#anchor` (both kept on the new URL). External, scheme-qualified,
        absolute and same-file targets are never touched.
        """
        raw = raw.strip()
        if not raw or raw.startswith(("#", "/")) or SCHEME.match(raw):
            return None
        path, hsep, anchor = raw.partition("#")
        path, qsep, query = path.partition("?")
        if not path:
            return None
        resolved = posixpath.normpath(posixpath.join(posixpath.dirname(src),
                                                     urllib.parse.unquote(path)))
        if resolved in (".", "..") or resolved.startswith("../"):
            return None
        url = self.private_url(resolved)
        if url is None:
            return None
        return resolved.rstrip("/"), url + (f"?{query}" if qsep else "") + (f"#{anchor}" if hsep else "")


def _blank_code_spans(line: str) -> str:
    """Replace inline code spans with spaces, keeping every other offset."""
    return INLINE_CODE.sub(lambda m: " " * len(m.group(0)), line)


def link_destinations(line: str) -> list[tuple[int, int]]:
    """Spans of link destinations on one non-fenced line, outside code spans.

    Covers inline links and images `[t](dest "title")`, `<dest with spaces>`,
    balanced parentheses inside a destination, reference definitions (not
    footnotes), and HTML href/src attributes. Spans exclude angle brackets.
    """
    text = _blank_code_spans(line)
    spans = []
    ref = REF_DEF.match(text)
    if ref:
        a, b = ref.span(1)
        spans.append((a + 1, b - 1) if text[a] == "<" else (a, b))
    i = text.find("](")
    while i >= 0:
        j = i + 2
        while j < len(text) and text[j] in " \t":
            j += 1
        if j < len(text) and text[j] == "<":
            k = text.find(">", j + 1)
            if k > j:
                spans.append((j + 1, k))
        else:
            depth, k = 0, j
            while k < len(text):
                c = text[k]
                if c == "\\":
                    k += 2
                    continue
                if c.isspace():
                    break
                if c == "(":
                    depth += 1
                elif c == ")":
                    if depth == 0:
                        break
                    depth -= 1
                k += 1
            if k > j:
                spans.append((j, min(k, len(text))))
        i = text.find("](", i + 2)
    for m in HTML_ATTR.finditer(text):
        g = next(n for n in (1, 2, 3) if m.group(n) is not None)
        spans.append(m.span(g))
    return sorted(set(spans))


def residual_candidates(line: str):
    """Every plausible destination reading at each place a link starts.

    The fail-closed net behind link_destinations: for each `](`, `](<` or
    href=/src= it yields the first token, that token with trailing `)` peeled
    off one at a time, and the run up to the next `>`, `)` or quote (for an
    unbracketed destination with a space). It deliberately over-reads; a
    false hit fails the export rather than shipping a dead link.
    """
    text = _blank_code_spans(line)
    for m in DEST_START.finditer(text):
        rest = text[m.end():]
        tok = re.split(r"""[\s"'<>]""", rest, maxsplit=1)[0]
        cands = {tok}
        while tok.endswith(")"):
            tok = tok[:-1]
            cands.add(tok)
        run = re.match(r"""[^>)"']*""", rest).group(0).strip()
        cands.add(run)
        yield from (c for c in cands if c)


def rewrite_markdown(text: str, src: str, idx: LinkIndex):
    """Rewrite one Markdown file. Returns (new_text, private paths hit, residuals),
    where residuals are `src:line: token` strings that still resolve privately."""
    hits: list[str] = []
    residual: list[str] = []
    out_lines = []
    fences = FenceTracker()
    for lineno, line in enumerate(text.splitlines(keepends=True), 1):
        if fences.in_code(line):
            out_lines.append(line)
            continue
        pieces, pos = [], 0
        for a, b in link_destinations(line):
            if a < pos:
                continue
            res = idx.resolve(src, line[a:b])
            if not res:
                continue
            pieces += [line[pos:a], res[1]]
            pos = b
            hits.append(res[0])
        pieces.append(line[pos:])
        new = "".join(pieces)
        for cand in residual_candidates(new):
            if idx.resolve(src, cand):
                residual.append(f"{src}:{lineno}: {cand}")
                break
        out_lines.append(new)
    return "".join(out_lines), hits, residual


def rewrite_links(out: Path, plan: Plan, idx: LinkIndex):
    by_target: Counter = Counter()
    by_source: Counter = Counter()
    residual: list[str] = []
    for e in plan.exported:
        if not e.path.endswith(".md") or e.mode == "120000":
            continue
        path = out / e.path
        # newline="" keeps CRLF files byte-identical apart from the rewrites.
        with open(path, encoding="utf-8", errors="surrogateescape", newline="") as fh:
            text = fh.read()
        new, hits, left = rewrite_markdown(text, e.path, idx)
        residual += left
        if hits:
            with open(path, "w", encoding="utf-8", errors="surrogateescape", newline="") as fh:
                fh.write(new)
            by_target.update(hits)
            by_source[e.path] += len(hits)
    return by_target, by_source, residual


# ------------------------------------------------------ issue references

# A bare GitHub reference: `#` and 1-5 digits with no leading zero.
#   (?<![\w&\\#])   not glued to a word (`abc#12`), not already qualified
#                    (`owner/repo#12` ends in a word char), not an HTML entity
#                    (`&#8212;`), not escaped (`\#12`), not `##12`.  A `/` before the
#                    `#` is allowed: `#416/#420` is two references.
#   [1-9]\d{0,4}     digits only, so CSS colours with letters (`#fff`, `#a1b2c3`) never
#                    match; no leading zero and at most 5 digits, so all-digit colours
#                    such as `#000`, `#000000` and `#333333` do not either.
#   (?![\w])         not followed by a word char: `#0x1F`, `#12abc` are not references.
# What this does NOT establish: that the number is a real issue in the archive
# (max_issue and min_unqualified only remove the commonest non-issue uses).
ISSUE_REF = re.compile(r"(?<![\w&\\#])#([1-9]\d{0,4})(?![\w])")
# Regions on a line that are not prose, in addition to code spans and link
# destinations (link_destinations): ANY bracketed text (link text `[#12](url)`,
# reference and shortcut links `[#12][r]`, `[#12]`, image alt text; rewriting inside
# brackets would nest a link in a link), HTML tags and single-line comments
# (attributes such as `id="#12"`), and bare or autolinked URLs (`.../x#123`).
BRACKETED = re.compile(r"\[(?:[^\[\]\\]|\\.)*\]")
HTML_TAG = re.compile(r"<!--.*?-->|</?[A-Za-z][^<>]*>")
GENERATED_BEGIN = re.compile(r"^\s*<!--\s*BEGIN GENERATED\b")
GENERATED_END = re.compile(r"^\s*<!--\s*END GENERATED\b")
BARE_URL = re.compile(r"\b[A-Za-z][A-Za-z0-9+.-]*://[^\s<>\]\[)(\"'`]+")
# An issue/PR word directly before the `#` (optionally through earlier refs of the
# same list: `PRs #20/#21`, `issues #4, #5 and #6`).
QUALIFIER = re.compile(
    r"(?i)\b(?:issues?|PRs?|pull\s*requests?|pulls?)\s*"
    r"(?:#[1-9]\d{0,4}\s*(?:[/,&]|\band\b|\bor\b)\s*)*\Z")


def ref_is_skipped(line: str, m: re.Match, refs: IssueRefs) -> str | None:
    """Why the reference `m` on `line` is not rewritten, or None.

    `max_issue`: the archive has no issue above it, so a larger number is something
    else (`emaculation #7159`, a forum thread).  Below `min_unqualified` (100) a bare
    `#N` is usually an ordinal (`audit #6`, `checks #1/#3/#4`, a POKE-LEDGER row id),
    so it is rewritten only when "issue", "PR" or "pull request" directly introduces
    it (QUALIFIER).  At or above it every candidate is rewritten: review samples found
    no false positives there, and the earlier keyword list wrongly dropped real ones
    (`fix #2062`, `runs the #3245`).  A skipped number stays bare text, which is the
    pre-export state, never a wrong link.
    """
    n = int(m.group(1))
    if refs.max_issue is not None and n > refs.max_issue:
        return "above max_issue"
    if n < refs.min_unqualified and not QUALIFIER.search(line[:m.start()]):
        return f"below {refs.min_unqualified} without issue/PR word"
    return None


def rewrite_issue_refs_line(line: str, refs: IssueRefs, skipped: Counter | None = None
                            ) -> tuple[str, int]:
    """Rewrite bare `#N` on one non-fenced Markdown line to `[#N](<repo>/issues/N)`.

    WHY (technical): the public repository's tracker restarts at #1, so GitHub would
    autolink `#1234` to an unrelated public issue.  An explicit link keeps the visible
    text `#1234`, needs no autolinking (so `#1/#2` and `#1-#2` work), and leaves a
    heading's anchor slug unchanged, because GitHub slugs a link by its text.
    WHY (plain): old references keep meaning what they meant, and read the same.

    Skipped, on purpose: code spans, link destinations and anchors (`(#heading)`),
    bracketed text (`[#12](url)`, `[#12]`), HTML tags and comments, URLs, anything
    ISSUE_REF rejects, and what ref_is_skipped rejects (counted in `skipped`).
    Returns (new_line, count).
    """
    if "#" not in line:
        return line, 0
    masked = bytearray(len(line))

    def mask(a, b):
        masked[a:b] = b"\x01" * (b - a)
    for m in INLINE_CODE.finditer(line):
        mask(*m.span())
    blanked = _blank_code_spans(line)
    for a, b in link_destinations(line):
        mask(a, b)
    for rx in (BRACKETED, HTML_TAG, BARE_URL):
        for m in rx.finditer(blanked):
            mask(*m.span())
    pieces, pos, n = [], 0, 0
    for m in ISSUE_REF.finditer(line):
        if masked[m.start()]:
            continue
        why = ref_is_skipped(line, m, refs)
        if why:
            if skipped is not None:
                skipped[why] += 1
            continue
        pieces += [line[pos:m.start()], f"[#{m.group(1)}]({refs.url(m.group(1))})"]
        pos = m.end()
        n += 1
    pieces.append(line[pos:])
    return "".join(pieces), n


def rewrite_issue_refs_text(text: str, refs: IssueRefs, skipped: Counter | None = None
                            ) -> tuple[str, int]:
    """Apply rewrite_issue_refs_line outside fences, multi-line HTML comments and
    `<!-- BEGIN GENERATED -->` blocks.

    A generated block stays byte-identical because a checker regenerates it and
    compares: ADDRESS-CODEX.md's sample is rebuilt from addresses.tsv, which is
    also byte-embedded in C++ (ns_m18_addresses.inc), so its source cannot be
    rewritten the way [[issue_refs.generated]] rewrites a records file.  The
    bare references left there are counted as "generated block".
    """
    fences = FenceTracker()
    out, total, generated, comment = [], 0, False, False
    for line in text.splitlines(keepends=True):
        if comment:
            comment = "-->" not in line
            out.append(line)
            continue
        if fences.in_code(line):
            out.append(line)
            continue
        if GENERATED_BEGIN.match(line):
            generated = True
        if generated:
            generated = not GENERATED_END.match(line)
            if skipped is not None:
                skipped["generated block"] += len(ISSUE_REF.findall(_blank_code_spans(line)))
            out.append(line)
            continue
        head, tail = line, ""
        opened = line.rfind("<!--")
        if opened >= 0 and "-->" not in line[opened:]:
            head, tail, comment = line[:opened], line[opened:], True
        new, n = rewrite_issue_refs_line(head, refs, skipped)
        out.append(new + tail)
        total += n
    return "".join(out), total


QUOTED_VALUE = re.compile(r'^(\s*(?:- )?(?:"[^"]*"|[A-Za-z_][\w-]*): )("(?:[^"\\]|\\.)*")(\s*)$')


def rewrite_generated_source(path: Path, output: str, refs: IssueRefs, idx: LinkIndex
                             ) -> tuple[int, int, list[str]]:
    """Give a generator's source the same rewrites its Markdown view gets.

    Each `key: "json string"` line's value is treated as Markdown that will be
    rendered into `output` (so relative links resolve from `output`'s directory):
    links into private files become archive links, then `#N` become links.  Only a
    changed value is re-serialised (json.dumps, ensure_ascii=False, which is how
    env_inventory.py writes records); every other byte is kept.  Returns (links,
    refs, residuals).  The view's own checker, run with --check, is what proves the
    two transforms agreed; this function does not.
    """
    text = path.read_text(encoding="utf-8")
    out, links, n_refs, residual = [], 0, 0, []
    for line in text.splitlines(keepends=True):
        body = line.rstrip("\n")
        m = QUOTED_VALUE.match(body)
        if not m:
            out.append(line)
            continue
        value = json.loads(m.group(2))
        new, hits, left = rewrite_markdown(value, output, idx)
        new, n = rewrite_issue_refs_text(new, refs)
        residual += [f"{path.name} value for {output}: {r}" for r in left]
        if new == value:
            out.append(line)
            continue
        links += len(hits)
        n_refs += n
        out.append(m.group(1) + json.dumps(new, ensure_ascii=False) + m.group(3)
                   + line[len(body):])
    path.write_text("".join(out), encoding="utf-8")
    return links, n_refs, residual


def rewrite_issue_refs(out: Path, plan: Plan, refs: IssueRefs | None, idx: LinkIndex):
    """Rewrite bare `#N` in the exported files [issue_refs].globs selects, and in
    the sources of [[issue_refs.generated]] views.  Returns (by_source, skipped,
    generated report, residual links)."""
    by_source: Counter = Counter()
    skipped: Counter = Counter()
    generated, residual = [], []
    if refs is None:
        return by_source, skipped, generated, residual
    for e in plan.exported:
        if e.mode == "120000" or not refs.matches(e.path):
            continue
        path = out / e.path
        with open(path, encoding="utf-8", errors="surrogateescape", newline="") as fh:
            text = fh.read()
        new, n = rewrite_issue_refs_text(text, refs, skipped)
        if n:
            with open(path, "w", encoding="utf-8", errors="surrogateescape", newline="") as fh:
                fh.write(new)
            by_source[e.path] = n
    exported = {e.path for e in plan.exported}
    for g in refs.generated:
        if g.output not in exported or g.source not in exported:
            raise ExportError(f"[[issue_refs.generated]] {g.output} / {g.source} is not exported")
        links, n, left = rewrite_generated_source(out / g.source, g.output, refs, idx)
        residual += left
        generated.append({"source": g.source, "output": g.output,
                          "links_rewritten": links, "issue_refs_rewritten": n})
    return by_source, skipped, generated, residual


# --------------------------------------------------------- claim registry

CLAIM_REF_MARKER = re.compile("CLAIM" + r"-REF:\s+([A-Z0-9-]+)\s+status=([A-Z_]+)")


def filter_claim_registry(
    out: Path, rel: str, idx: LinkIndex, replaced: tuple[str, ...] = ()
) -> dict:
    """Drop registry references to excluded files, or replaced files that dropped the marker.

    Generic: no claim IDs are named. A claim whose every reference was excluded
    or dropped by replacement is removed; if it is a withdrawal it moves to
    exempt_withdrawn, because check_claim_references.py's #1572 ratchet requires
    every withdrawn ledger heading to be registered or exempt. The exemption
    reason names the private commit holding its restatements.
    """
    path = out / rel
    if not path.exists():
        raise ExportError(f"claim registry {rel} is not in the export")
    cfg = json.loads(path.read_text())
    ledger = cfg.get("ledger")
    if ledger in idx.excluded_files:
        raise ExportError(f"claim registry ledger {ledger} is excluded; keep it")
    if ledger in set(replaced):
        raise ExportError(f"claim registry ledger {ledger} is replaced; keep it intact")
    replaced_claims: dict[str, set[str]] = {}
    for rep in replaced:
        rp = out / rep
        if rp.is_file() and not rp.is_symlink() and is_text(rp):
            text = rp.read_text(encoding="utf-8", errors="replace")
            replaced_claims[rep] = {cid for cid, _ in CLAIM_REF_MARKER.findall(text)}
        else:
            replaced_claims[rep] = set()
    dropped_refs: dict[str, list[str]] = {}
    removed, exempted = [], []
    claims = cfg.get("claims", {})
    for cid in list(claims):
        refs = claims[cid].get("required_references", [])
        gone = [
            r for r in refs
            if r in idx.excluded_files or (r in replaced_claims and cid not in replaced_claims[r])
        ]
        if not gone:
            continue
        dropped_refs[cid] = gone
        gone_set = set(gone)
        kept = [r for r in refs if r not in gone_set]
        if kept:
            claims[cid]["required_references"] = kept
            continue
        status = claims[cid].get("status")
        del claims[cid]
        removed.append(cid)
        if status in WITHDRAWN_STATUSES:
            cfg.setdefault("exempt_withdrawn", {})[cid] = (
                f"Public export: every restating file is in the private archive "
                f"({idx.archive_url} at {idx.sha}).")
            exempted.append(cid)
    if not claims:
        raise ExportError("claim registry would have zero claims after filtering")
    path.write_text(json.dumps(cfg, indent=2, ensure_ascii=False) + "\n")
    return {"path": rel, "claims_kept": len(claims), "claims_removed": removed,
            "moved_to_exempt_withdrawn": exempted,
            "references_dropped": sum(len(v) for v in dropped_refs.values()),
            "references_dropped_by_claim": dropped_refs}


# ------------------------------------------------------------------ scans

def is_text(path: Path) -> bool:
    try:
        with open(path, "rb") as fh:
            return b"\0" not in fh.read(8192)
    except OSError:
        return False


def scan_tree(out: Path, plan: Plan, idx: LinkIndex, forbidden: list[str]):
    """Forbidden-text hits, plus repo-root path mentions of private files."""
    forbidden_hits: list[str] = []
    mentions_by_file: Counter = Counter()
    mentions_by_target: Counter = Counter()
    for e in plan.exported:
        p = out / e.path
        if e.mode == "120000" or not is_text(p):
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        for s in forbidden:
            if s in text:
                forbidden_hits.append(f"{e.path}: {s!r}")
        for line in text.splitlines():
            if "docs/" not in line and "tools/" not in line:
                continue
            for m in MENTION.finditer(line):
                cand = m.group(1).rstrip(".,;:")
                if f"{idx.archive_url}/" in line[max(0, m.start() - 120):m.start()]:
                    continue  # the rewritten URL itself
                if idx.private_url(cand):
                    mentions_by_file[e.path] += 1
                    top = cand if not cand.startswith("docs/archive/") else "docs/archive/**"
                    mentions_by_target[top] += 1
    dangling = []
    for e in plan.exported:
        if e.mode == "120000":
            p = out / e.path
            if not p.exists():
                dangling.append(f"{e.path} -> {os.readlink(p)}")
    return forbidden_hits, mentions_by_file, mentions_by_target, dangling


# ----------------------------------------------------------------- checks

def run_checks(out: Path, commands: list[list[str]], advisory: list[list[str]] = ()) -> list[dict]:
    """Run each checker in the export, using a throwaway git index.

    The checkers call `git ls-files`/`git grep`, so the export needs a repository;
    the `.git` made here is deleted afterwards so the output stays a plain tree.
    """
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    # Prevent Python checkers (notably unittest discovery) from writing __pycache__/*.pyc
    # inside the exported tree; public_cutover.py force-stages the export with `git add -A -f`.
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    gitdir = out / ".git"
    if gitdir.exists():
        raise ExportError(f"{gitdir} already exists; refusing to reuse it")
    results = []
    try:
        for args in (["init", "-q"], ["add", "-A", "-f", "."]):
            subprocess.run(["git", "-c", "init.defaultBranch=main", *args], cwd=out, env=env,
                           check=True, capture_output=True, timeout=600)
        for cmd, required in [(c, True) for c in commands] + [(c, False) for c in advisory]:
            argv = [sys.executable if cmd[0] in ("python3", "python") else cmd[0], *cmd[1:]]
            proc = subprocess.run(argv, cwd=out, env=env, capture_output=True, text=True, timeout=1800)
            tail = (proc.stdout + proc.stderr).strip().splitlines()
            results.append({"command": " ".join(cmd), "returncode": proc.returncode,
                            "required": required, "tail": tail[-15:]})
        # Every exported file was staged onto an unborn branch (`A `). Any other status
        # (including ignored artifacts via `--ignored`) means a checker dirtied the export.
        status = subprocess.run(
            ["git", "status", "--porcelain", "--ignored", "-z"],
            cwd=out, env=env, check=True, capture_output=True, text=True, timeout=120,
        ).stdout
        dirty = [entry for entry in status.split("\0") if entry and entry[:2] != "A "]
        if dirty:
            sample = ", ".join(dirty[:10])
            raise ExportError(f"checkers dirtied exported tree ({len(dirty)} path(s)): {sample}")
    finally:
        shutil.rmtree(gitdir, ignore_errors=True)
    return results


# ----------------------------------------------------------------- report

def human(n: int) -> str:
    for unit in ("B", "KiB", "MiB", "GiB"):
        if n < 1024 or unit == "GiB":
            return f"{n:.1f} {unit}" if unit != "B" else f"{n} B"
        n /= 1024
    return str(n)


def tree_bytes(out: Path, plan: Plan) -> int:
    return sum((out / e.path).lstat().st_size for e in plan.exported)


def render_report(r: dict) -> str:
    L = [f"# Public export report", "",
         f"- Source: `{r['source_sha']}` ({r['manifest_source']}); on {', '.join(r['remote_refs'])}",
         f"- Tool: public_export.py version {r['tool_version']}, sha256 `{r['tool_sha256']}`",
         f"- Manifest sha256: `{r['manifest_sha256']}`",
         f"- Output: `{r['out']}`", "",
         "## Files and bytes", "",
         "| | Files | Bytes |", "|---|---:|---:|",
         f"| Source tree (tracked blobs) | {r['source_files']} | {r['source_bytes']} ({human(r['source_bytes'])}) |",
         f"| Excluded | {r['excluded_files']} | {r['excluded_bytes']} ({human(r['excluded_bytes'])}) |",
         f"| Exported, before link rewrite | {r['exported_files']} | {r['exported_bytes']} ({human(r['exported_bytes'])}) |",
         f"| Exported, after link rewrite | {r['exported_files']} | {r['exported_bytes_after']} ({human(r['exported_bytes_after'])}) |",
         ""]
    if r["skipped_entries"]:
        L += [f"Skipped non-blob entries (submodules): {', '.join(r['skipped_entries'])}", ""]
    L += ["## Exclusions by group", "", "| Files | Reason |", "|---:|---|"]
    L += [f"| {n} | {reason} |" for reason, n in r["excluded_by_group"].items()]
    L += ["", "## Keep overrides that fired", ""]
    L += [f"- {reason}: {', '.join(paths)}" for reason, paths in r["kept_overrides"].items()] or ["- none"]
    L += ["", "## Replaced files", ""]
    L += [f"- `{x['path']}` <- `{x['from']}` ({x['bytes_before']} -> {x['bytes_after']} bytes): "
          f"{x['reason']}" for x in r.get("replaced", [])] or ["- none"]
    L += ["", f"## Links rewritten: {r['links_rewritten']} in {len(r['links_by_source'])} files", "",
          "| Links | Private target |", "|---:|---|"]
    L += [f"| {n} | `{t}` |" for t, n in r["links_by_target_summary"]]
    refs = r.get("issue_refs")
    L += [""]
    if refs is None:
        L += ["## Issue references: rewrite off ([issue_refs] absent or disabled)"]
    else:
        L += [f"## Issue references rewritten: {refs['rewritten']} in {refs['files']} files", "",
              f"Bare `#N` in files matching {', '.join(f'`{g}`' for g in refs['globs'])} "
              f"became `[#N](https://github.com/{refs['repo']}/issues/N)` "
              f"(max_issue {refs['max_issue']}).", ""]
        L += [f"- left bare ({why}): {n}" for why, n in refs["left_bare"].items()]
        L += [f"- generated source `{g['source']}` (view `{g['output']}`): "
              f"{g['issue_refs_rewritten']} references and {g['links_rewritten']} links rewritten"
              for g in refs["generated_sources"]]
        L += ["", "| Rewrites | File |", "|---:|---|"]
        L += [f"| {n} | `{p}` |" for p, n in list(refs["by_source"].items())[:40]]
    reg = r.get("claim_registry")
    if reg:
        L += ["", "## Claim registry", "",
              f"- `{reg['path']}`: {reg['references_dropped']} references to excluded files dropped; "
              f"{reg['claims_kept']} claims kept; removed {reg['claims_removed'] or 'none'}; "
              f"moved to exempt_withdrawn {reg['moved_to_exempt_withdrawn'] or 'none'}"]
    L += ["", f"## Unrewritten mentions of private paths: {sum(r['mentions_by_file'].values())} "
          f"in {len(r['mentions_by_file'])} files", "",
          "Path mentions outside Markdown links (prose, code comments, JSON). Left as-is.", "",
          "| Mentions | Target |", "|---:|---|"]
    L += [f"| {n} | `{t}` |" for t, n in r["mentions_by_target_summary"]]
    L += ["", "## Checks", ""]
    L += [f"- residual links to private paths: "
          f"{'FAIL ' + '; '.join(r['residual_private_links']) if r['residual_private_links'] else 'PASS (none)'}"]
    L += [f"- forbidden text: {'FAIL ' + '; '.join(r['forbidden_hits']) if r['forbidden_hits'] else 'PASS (none found)'}"]
    if r["checks"] is None:
        L += ["- checkers: not run (pass --check); UNMEASURED"]
    for c in r["checks"] or []:
        verdict = "PASS" if c["returncode"] == 0 else f"FAIL (exit {c['returncode']})"
        if not c["required"]:
            verdict = f"advisory {verdict}"
        L += [f"- `{c['command']}`: {verdict}: {c['tail'][-1] if c['tail'] else ''}"]
    L += ["", "## Warnings", ""]
    warn = ([f"- UNREVIEWED curated file (excluded by default): `{p}`" for p in r["unreviewed"]]
            + [f"- manifest pattern matched nothing: `{p}`" for p in r["unused_patterns"]]
            + [f"- dangling symlink: `{d}`" for d in r["dangling_symlinks"]])
    L += warn or ["- none"]
    return "\n".join(L) + "\n"


# ------------------------------------------------------------------- main

def export(repo: Path, rev: str, out: Path, manifest_path: Path | None,
           check: bool, top: int = 40, remote: str = "origin") -> dict:
    sha = git(repo, "rev-parse", "--verify", "--quiet", f"{rev}^{{commit}}").strip()
    refs = remote_refs_containing(repo, sha, remote)
    if manifest_path:
        manifest_text, manifest_source = manifest_path.read_text(), f"manifest {manifest_path}"
    else:
        manifest_text = git(repo, "show", f"{sha}:{DEFAULT_MANIFEST}")
        manifest_source = f"manifest {DEFAULT_MANIFEST} at source commit"
    m = parse_manifest(manifest_text)
    manifest_sha256 = hashlib.sha256(manifest_text.encode("utf-8")).hexdigest()
    tool_sha256 = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    if out.exists() and any(out.iterdir()):
        raise ExportError(f"output directory {out} is not empty")
    out.mkdir(parents=True, exist_ok=True)

    entries = list_tree(repo, sha)
    plan = classify(entries, m)
    apply_replaces(entries, plan, m.replaces)
    write_blobs(repo, plan.exported, out)
    idx = LinkIndex.build(plan, m.archive_url, sha)
    exported_bytes = sum(e.size for e in plan.exported)

    by_target, by_source, residual = rewrite_links(out, plan, idx)
    # After the link pass, so a destination it rewrote is masked like any other.
    refs_by_source, refs_skipped, refs_generated, refs_residual = rewrite_issue_refs(
        out, plan, m.issue_refs, idx)
    residual += refs_residual
    replaced_paths = tuple(r["path"] for r in plan.replaced)
    registry = (filter_claim_registry(out, m.claim_registry, idx, replaced_paths)
                if m.claim_registry else None)
    forbidden, mentions_file, mentions_target, dangling = scan_tree(out, plan, idx, m.forbidden_text)
    checks = run_checks(out, m.check_commands, m.advisory_commands) if check else None

    def summarise(counter: Counter):
        in_archive = lambda t: t == "docs/archive" or t.startswith("docs/archive/")
        archive = sum(n for t, n in counter.items() if in_archive(t))
        rest = [(t, n) for t, n in counter.most_common() if not in_archive(t)]
        rows = ([("docs/archive/** (all files)", archive)] if archive else []) + rest[:top]
        if len(rest) > top:
            rows.append((f"... {len(rest) - top} more targets", sum(n for _, n in rest[top:])))
        return rows

    return {
        "source_sha": sha, "manifest_source": manifest_source, "out": str(out),
        "remote_refs": refs[:5], "tool_version": TOOL_VERSION, "tool_sha256": tool_sha256,
        "manifest_sha256": manifest_sha256, "residual_private_links": residual,
        "source_files": sum(1 for e in entries if e.kind == "blob"),
        "source_bytes": sum(e.size for e in entries if e.kind == "blob"),
        "excluded_files": len(plan.excluded), "excluded_bytes": sum(e.size for e in plan.excluded),
        "exported_files": len(plan.exported), "exported_bytes": exported_bytes,
        "exported_bytes_after": tree_bytes(out, plan),
        "skipped_entries": [e.path for e in plan.skipped],
        "excluded_by_group": {k: len(v) for k, v in plan.excluded_by_group.items()},
        "kept_overrides": plan.kept_overrides,
        "replaced": plan.replaced,
        "links_rewritten": sum(by_target.values()),
        "links_by_target": dict(by_target.most_common()),
        "links_by_target_summary": summarise(by_target),
        "links_by_source": dict(by_source.most_common()),
        "issue_refs": None if m.issue_refs is None else {
            "repo": m.issue_refs.repo, "globs": m.issue_refs.globs,
            "max_issue": m.issue_refs.max_issue, "min_unqualified": m.issue_refs.min_unqualified,
            "rewritten": sum(refs_by_source.values()),
            "files": len(refs_by_source),
            "by_source": dict(sorted(refs_by_source.items(), key=lambda kv: (-kv[1], kv[0]))),
            "left_bare": dict(sorted(refs_skipped.items())),
            "generated_sources": refs_generated,
        },
        "claim_registry": registry,
        "mentions_by_file": dict(mentions_file.most_common()),
        "mentions_by_target_summary": summarise(mentions_target),
        "forbidden_hits": forbidden, "dangling_symlinks": dangling,
        "unreviewed": plan.unreviewed, "unused_patterns": plan.unused_patterns,
        "checks": checks,
    }


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", required=True, type=Path, help="output directory (must be empty or absent)")
    ap.add_argument("--rev", default="HEAD", help="source commit (default HEAD)")
    ap.add_argument("--repo", type=Path, default=None, help="source repository (default: this checkout)")
    ap.add_argument("--manifest", type=Path, default=None,
                    help=f"manifest file (default: {DEFAULT_MANIFEST} read from the source commit)")
    ap.add_argument("--report", type=Path, default=None, help="report path (default: <out>.report.md)")
    ap.add_argument("--check", action="store_true", help="run [checks].commands inside the export")
    ap.add_argument("--strict", action="store_true",
                    help="requires --check; fail on warnings (unreviewed curated files, unused "
                         "patterns, dangling symlinks) and on advisory checker failures")
    ap.add_argument("--remote", default="origin",
                    help="the source commit must be on a branch of this remote (default origin)")
    args = ap.parse_args(argv)
    if args.strict and not args.check:
        print("public-export: ERROR --strict requires --check", file=sys.stderr)
        return 2
    repo = args.repo or Path(__file__).resolve().parents[1]
    out = args.out.resolve()
    report_md = args.report or out.with_name(out.name + ".report.md")
    try:
        r = export(repo, args.rev, out, args.manifest, args.check, remote=args.remote)
    except (ExportError, OSError, subprocess.SubprocessError) as e:
        print(f"public-export: ERROR {e}", file=sys.stderr)
        return 2
    report_md.write_text(render_report(r))
    report_md.with_suffix(".json").write_text(json.dumps(r, indent=2) + "\n")
    failed = (bool(r["forbidden_hits"]) or bool(r["residual_private_links"])
              or any(c["returncode"] and (c["required"] or args.strict) for c in r["checks"] or []))
    warned = bool(r["unreviewed"] or r["unused_patterns"] or r["dangling_symlinks"])
    checks = "not run" if r["checks"] is None else ", ".join(
        f"{c['command'].split('/')[-1]}={'PASS' if c['returncode'] == 0 else 'FAIL'}"
        f"{'' if c['required'] else '(advisory)'}" for c in r["checks"])
    print(f"public-export: source={r['source_sha']} files {r['source_files']}->{r['exported_files']} "
          f"bytes {r['source_bytes']}->{r['exported_bytes_after']} links_rewritten={r['links_rewritten']} "
          f"issue_refs_rewritten={'off' if r['issue_refs'] is None else r['issue_refs']['rewritten']} "
          f"issue_refs_left_bare={'off' if r['issue_refs'] is None else sum(r['issue_refs']['left_bare'].values())} "
          f"forbidden={'FAIL' if r['forbidden_hits'] else 'PASS'} "
          f"residual_links={len(r['residual_private_links'])} checks: {checks} "
          f"warnings={len(r['unreviewed']) + len(r['unused_patterns']) + len(r['dangling_symlinks'])}")
    print(f"public-export: report {report_md}")
    if failed or (args.strict and warned):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
