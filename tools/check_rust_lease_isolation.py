#!/usr/bin/env python3
"""Fail when a SheepStation Rust test takes a close-only storage lock outside isolation.

WHY (technical): TransitionLease, LocalStorageGuard and the library CommitLock are flock(2)
locks released by close, never by LOCK_UN (nvram_ownership.rs explains why). `cargo test`
runs tests as threads of one process, and any test that spawns a child forks a copy of every
open descriptor; until that child execs, its copy keeps the open-file description, and with
it the lock, alive. A test that drops a lock and then acquires the same file again, or hands
it to a child, can therefore get EAGAIN because an unrelated test forked at the wrong moment.
The cure is the audited self-exec wrapper (#2739): the body runs as an `#[ignore]`d
`*_isolated_worker` in a fresh single-threaded process via
`manifest_store::test_run_isolated_fork_control`, and ends with `test_fork_control_complete()`.

WHY (plain): this race failed Linux CI three times as new tests were added without the
wrapper, each found only after a red run. This lint makes the omission fail at once.

Rule, for every `#[test]` function under SheepStation/src-tauri/src and SheepStation/core/src:
  * a body that calls `TransitionLease::acquire` must be `#[ignore]`d (so it runs only alone,
    through the wrapper or an explicit `--exact` child spawn), or be listed in the allowlist
    with its exact count of acquirer call sites and a written reason;
  * every wrapper's `test_run_isolated_fork_control("mod::tests::name")` must name an
    existing `#[ignore]`d worker that calls `test_fork_control_complete()`;
  * an allowlist entry that is stale (test gone, no longer acquires, or the site count
    changed) fails too, so a second acquisition added to an allowlisted test is re-triaged.

What it does NOT establish: it reads source text, so it cannot see a lock taken INDIRECTLY
through a product function (create_profile, nvram_cli::run, a launch path) called from a
test. Those still need review. It also does not prove an allowlisted test is race-free;
the allowlist reason is the reviewed claim.
"""
from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SOURCE = REPO / "SheepStation" / "core" / "src"
ALLOWLIST = REPO / "tools" / "rust-lease-isolation-allowlist.tsv"

# Only TransitionLease is close-only. LocalStorageGuard and manifest_store's CommitLock end
# their lock with an explicit LOCK_UN on release/Drop (see their Drop impls), so a fork copy
# cannot keep them held. A LocalStorageGuard acquisition still counts as a SITE inside a test
# that uses TransitionLease, because it contends for the same `.storage.lock` inode.
TRIGGER = "TransitionLease::acquire"
SITES = ("TransitionLease::acquire", "LocalStorageGuard::acquire")
_TRIGGER_RE = re.compile(r"\b%s\s*\(" % re.escape(TRIGGER))
_SITE_RE = re.compile(r"\b(?:%s)\s*\(" % "|".join(re.escape(a) for a in SITES))
_WRAP_RE = re.compile(r"test_run_isolated_fork_control\s*\(\s*\"([^\"]+)\"")


def strip_rust(text: str) -> str:
    """Blank comments and string/char literal contents, keeping offsets and newlines.

    String contents are replaced by spaces except for wrapper-call strings, which are kept
    verbatim so the wrapper target can still be read. A naive brace counter otherwise ends a
    body early on a literal such as b"{partial" (one exists in nvram_ownership.rs)."""
    out = list(text)
    i, n = 0, len(text)

    def blank(a: int, b: int) -> None:
        for k in range(a, b):
            if out[k] != "\n":
                out[k] = " "

    while i < n:
        c = text[i]
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            blank(i, j)
            i = j
        elif text.startswith("/*", i):
            depth, j = 1, i + 2
            while j < n and depth:
                if text.startswith("/*", j):
                    depth, j = depth + 1, j + 2
                elif text.startswith("*/", j):
                    depth, j = depth - 1, j + 2
                else:
                    j += 1
            blank(i, j)
            i = j
        elif (c in "rb" and re.match(r"(?:b?r)(#*)\"", text[i:i + 260])
              and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_"))):
            m = re.match(r"(?:b?r)(#*)\"", text[i:])
            close = "\"" + m.group(1)
            start = i + m.end()
            j = text.find(close, start)
            j = n if j < 0 else j + len(close)
            blank(start, j - len(close))
            i = j
        elif c == "\"":
            j = i + 1
            while j < n and text[j] != "\"":
                j += 2 if text[j] == "\\" else 1
            prefix = text[max(0, i - 80):i]
            if not re.search(r"test_run_isolated_fork_control\s*\(\s*$", prefix):
                blank(i + 1, j)
            i = j + 1
        elif c == "'":
            m = re.match(r"'(?:\\(?:x[0-9a-fA-F]{2}|u\{[0-9a-fA-F]+\}|.)|[^\\'\n])'", text[i:])
            if m:
                blank(i + 1, i + m.end() - 1)
                i += m.end()
            else:
                i += 1  # a lifetime such as 'a
        else:
            i += 1
    return "".join(out)


@dataclass
class TestFn:
    file: str
    name: str
    line: int
    attrs: str
    body: str
    module: str

    @property
    def ignored(self) -> bool:
        return "#[ignore" in self.attrs

    @property
    def worker(self) -> bool:
        return self.ignored and "test_fork_control_complete" in self.body

    @property
    def sites(self) -> int:
        if not _TRIGGER_RE.search(self.body):
            return 0
        return len(_SITE_RE.findall(self.body))


_TEST_RE = re.compile(r"#\[test\]((?:\s*#\[[^\]]*\])*)\s*(?:pub(?:\([^)]*\))?\s+)?fn\s+(\w+)\s*\(")


def tests_in(path: Path, root: Path) -> list[TestFn]:
    text = path.read_text()
    code = strip_rust(text)
    module = path.stem
    found = []
    for m in _TEST_RE.finditer(code):
        brace = code.find("{", m.end())
        if brace < 0:
            continue
        depth, j = 1, brace + 1
        while j < len(code) and depth:
            depth += {"{": 1, "}": -1}.get(code[j], 0)
            j += 1
        found.append(TestFn(str(path.relative_to(root)), m.group(2),
                            code.count("\n", 0, m.start()) + 1, m.group(1),
                            code[brace:j], module))
    return found


def read_allowlist(path: Path) -> tuple[dict[tuple[str, str], tuple[int, str]], list[str]]:
    entries, errors = {}, []
    for number, raw in enumerate(path.read_text().splitlines(), 1):
        if not raw.strip() or raw.lstrip().startswith("#"):
            continue
        parts = raw.split("\t")
        if len(parts) != 4 or not parts[2].isdigit() or len(parts[3].strip()) < 20:
            errors.append(f"{path.name}:{number}: need file<TAB>test<TAB>sites<TAB>reason "
                          f"(reason of at least 20 characters)")
            continue
        key = (parts[0], parts[1])
        if key in entries:
            errors.append(f"{path.name}:{number}: duplicate entry {parts[0]}::{parts[1]}")
        entries[key] = (int(parts[2]), parts[3].strip())
    return entries, errors


def check(source: Path = SOURCE, allowlist: Path | None = ALLOWLIST) -> list[str]:
    tests = [t for p in sorted(source.rglob("*.rs")) for t in tests_in(p, source)]
    # Resolve wrapper targets by their final path segment: module paths differ by file
    # (`nvram_ownership::tests::x`, but `main_tests::x` in the crate root).
    by_name: dict[str, list[TestFn]] = {}
    for t in tests:
        by_name.setdefault(t.name, []).append(t)
    allowed, errors = read_allowlist(allowlist) if allowlist else ({}, [])
    label = allowlist.name if allowlist else "the allowlist"
    seen = set()
    for t in tests:
        for target in _WRAP_RE.findall(t.body):
            candidates = by_name.get(target.rsplit("::", 1)[-1], [])
            worker = candidates[0] if len(candidates) == 1 else None
            if worker is None:
                errors.append(f"{t.file}:{t.line}: {t.name} wraps {target!r}, which does not "
                              f"exist (or is ambiguous)")
            elif not worker.worker:
                errors.append(f"{worker.file}:{worker.line}: {worker.name} is wrapped by "
                              f"{t.name} but is not an #[ignore]d worker that calls "
                              f"test_fork_control_complete()")
        # An #[ignore]d test never runs in the parallel harness; it runs only when a parent
        # invokes it alone with --exact --ignored (the wrapper or an explicit child spawn).
        if not t.sites or t.ignored:
            continue
        key = (t.file, t.name)
        seen.add(key)
        if key not in allowed:
            errors.append(
                f"{t.file}:{t.line}: test {t.name} takes a close-only storage lock "
                f"({t.sites} acquirer site(s)) outside the isolated-worker wrapper. Move the "
                f"body into an #[ignore]d `{t.name}_isolated_worker` run by "
                f"manifest_store::test_run_isolated_fork_control (#2739).")
        elif allowed[key][0] != t.sites:
            errors.append(f"{t.file}:{t.line}: {t.name} now has {t.sites} acquirer site(s); "
                          f"its allowlist entry says {allowed[key][0]}. Re-triage it.")
    for key in sorted(set(allowed) - seen):
        errors.append(f"{label}: stale entry {key[0]}::{key[1]} (missing, isolated, "
                      f"or no longer acquiring); remove it")
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--source", type=Path, default=SOURCE)
    parser.add_argument("--allowlist", type=Path, default=ALLOWLIST)
    args = parser.parse_args(argv)
    errors = check(args.source, args.allowlist)
    # A wrapper must find its worker in the same test binary. Never grant a
    # core exception to a same-named shell test.
    if args.source == SOURCE:
        shell = REPO / "SheepStation/src-tauri/src"
        if not (SOURCE / "lib.rs").is_file():
            errors.append("missing SheepStation/core/src/lib.rs")
        if not (shell / "main.rs").is_file():
            errors.append("missing SheepStation/src-tauri/src/main.rs")
        else:
            errors.extend(f"shell/{error}" for error in check(shell, None))
    for error in errors:
        print(f"LEASE-ISOLATION: {error}", file=sys.stderr)
    if errors:
        print(f"check_rust_lease_isolation: FAIL ({len(errors)} finding(s))", file=sys.stderr)
        return 1
    print("check_rust_lease_isolation: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
