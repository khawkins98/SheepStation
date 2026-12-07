#!/usr/bin/env python3
"""Is a SheepShaver/Makefile change nothing but test modules ADDED to a runner list? (#2227)

WHY (technical): SheepShaver/Makefile is an observer policy surface -- it holds the
test-tools-ci recipe, lock-root variables and the runner target lists -- so any edit to it
sends a change to the FULL observer route (tools/gates.sh gates_observer_select_mode) and
refuses the tools tier (gates_tools_scope). But `test_tool_test_runner_inventory` REQUIRES
every new test_*.py to be named in those lists, so adding one tool test cost ~30-55 min of
host-lock time (#2224, #2216). Plain terms: registering a new test should not cost the same
as changing how tests are run.

THE RULE (deliberately narrow; widen only with a new issue):
  - every changed line is paired one-for-one with an original line (equal -/+ counts in
    each zero-context hunk; no pure additions or deletions of whole lines);
  - the original and the new line each consist ONLY of `test_[A-Za-z0-9_]+` tokens, with
    the same leading whitespace and the same trailing `\\` continuation (present or not);
  - the new token list is the old one with tokens INSERTED (old is an in-order subsequence
    of new) and at least one token added;
  - every changed line sits in the recipe of a target in LIST_TARGETS, and every added
    module also appears on a test-list line of `test-tools-ci` in the new Makefile -- the
    aggregate the tools tier runs -- so the admitting tier really executes the new test.
    (A module added only to test-sheep, test-tools-ci-strict, test-source-shape or any
    other list is not run by the tools tier and keeps the escalation.)
Removing a test, reordering, touching a recipe, a variable, a target line or a prefix such
as #2221's `$(NS_E2E_ADMIT)` all fail the rule and keep today's escalation.

WHAT IT DOES NOT ESTABLISH: that the added module exists or passes (the tools tier runs
test-tools-ci and the runner inventory for that). Target membership is read with a simple
"last `name:` rule line above" scan of the new Makefile, which is right for this file's
flat target/recipe layout but is not a make parser.

Output contract (fail closed): exit 0 AND a `MAKEFILE-LIST-ONLY added=...` line means the
change is list-only. Anything else -- another exit code, or no such line (an empty stub, a
crash) -- must be read as "not list-only". Exit 1 prints the reason; exit 2 means the diff
could not be read.

Usage: makefile_list_edit.py <repo-root> <base-commit>
"""
import re
import subprocess
import sys

MAKEFILE = "SheepShaver/Makefile"
LIST_TARGETS = ("test-tools-ci", "test-sheep")
AGGREGATE = "test-tools-ci"
RULE = re.compile(r"([A-Za-z0-9_.%-]+)\s*:(?![:=])")
TOKEN = re.compile(r"test_[A-Za-z0-9_]+\Z")
EXISTING_ARG = re.compile(r"(?:[A-Za-z0-9_-]+\.)?test_[A-Za-z0-9_]+\Z")
HUNK = re.compile(r"@@ -\d+(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")


def split_line(line):
    """(indent, tokens, continued) for a pure test-token line, else None."""
    body = line.rstrip("\n")
    # In Make/sh, trailing whitespace after `\` silently breaks line continuation.
    if body.rstrip(" \t").endswith("\\") and not body.endswith("\\"):
        return None
    indent = body[: len(body) - len(body.lstrip(" \t"))]
    rest = body[len(indent):].rstrip(" \t")
    continued = rest.endswith("\\")
    if continued:
        rest = rest[:-1].rstrip(" \t")
    tokens = rest.split()
    if not indent or not tokens or not all(TOKEN.match(t) for t in tokens):
        return None
    return indent, tokens, continued


def _is_existing_unittest_list_line(line, indent):
    """True for an untouched unittest invocation or test-module continuation line."""
    if split_line(line) is not None:
        return split_line(line)[0] == indent
    body = line.rstrip("\n")
    if body.rstrip(" \t").endswith("\\") and not body.endswith("\\"):
        return False
    stripped = body.lstrip(" \t")
    if not line.startswith("\t") or stripped.startswith("#"):
        return False
    if "unittest" in body and body.endswith("\\"):
        return True
    if not body.startswith(indent):
        return False
    rest = body[len(indent):].rstrip(" \t")
    if rest.endswith("\\"):
        rest = rest[:-1].rstrip(" \t")
    tokens = rest.split()
    return bool(tokens) and all(EXISTING_ARG.match(t) for t in tokens)


def _valid_predecessor(new_lines, new_start, where, target, indent):
    """Ensure the line immediately preceding a hunk continues a unittest list."""
    if new_start < 2 or new_start - 1 > len(new_lines):
        return False
    prev_ln = new_lines[new_start - 2]
    if where.get(new_start - 1) != target or not prev_ln.rstrip("\n").endswith("\\"):
        return False
    return _is_existing_unittest_list_line(prev_ln, indent)


def _valid_successor(new_lines, next_line_no, where, target, indent):
    """Ensure a continued hunk is followed by an indented unittest list line."""
    if next_line_no < 1 or next_line_no > len(new_lines):
        return False
    next_ln = new_lines[next_line_no - 1]
    if where.get(next_line_no) != target:
        return False
    return _is_existing_unittest_list_line(next_ln, indent)


def is_insertion(old, new):
    """True when `new` is `old` with one or more tokens inserted, order preserved."""
    if len(new) <= len(old):
        return False
    it = iter(new)
    return all(any(tok == cand for cand in it) for tok in old)


def targets_by_line(makefile_text):
    """1-based line number -> enclosing target name (None before the first rule)."""
    out, current = {}, None
    for n, line in enumerate(makefile_text.splitlines(), 1):
        if line and not line[0].isspace() and not line.startswith("#"):
            m = RULE.match(line)
            current = m.group(1) if m else None
        out[n] = current
    return out


def aggregate_tokens(makefile_text):
    """Every module named on a pure test-list line inside the AGGREGATE target."""
    where = targets_by_line(makefile_text)
    found = set()
    for n, line in enumerate(makefile_text.splitlines(), 1):
        parsed = split_line(line)
        if parsed and where.get(n) == AGGREGATE:
            found.update(parsed[1])
    return found


def classify(diff_text, new_text):
    """Return (True, added_tokens) or (False, reason)."""
    new_lines = new_text.splitlines()
    where = targets_by_line(new_text)
    added_all = []
    lines = diff_text.splitlines()
    i = 0
    saw_hunk = False
    while i < len(lines):
        line = lines[i]
        if line.startswith("@@"):
            saw_hunk = True
            m = HUNK.match(line)
            if not m:
                return False, f"unparsed hunk header: {line}"
            old_n = int(m.group(1) if m.group(1) is not None else 1)
            new_n = int(m.group(3) if m.group(3) is not None else 1)
            new_start = int(m.group(2))
            if new_n == 0 or new_n < old_n:
                return False, f"hunk removes lines ({old_n} -> {new_n}): {line}"
            olds = lines[i + 1: i + 1 + old_n]
            news = lines[i + 1 + old_n: i + 1 + old_n + new_n]
            if (len(olds) != old_n or len(news) != new_n
                    or not all(o.startswith("-") for o in olds)
                    or not all(n.startswith("+") for n in news)):
                return False, f"hunk is not a clean replacement/insertion: {line}"
            targets = [where.get(new_start + k) for k in range(new_n)]
            for target in targets:
                if target not in LIST_TARGETS:
                    return False, f"changed line is in target {target!r}, not a runner list {LIST_TARGETS}"
            target = targets[0]
            if any(t != target for t in targets):
                return False, f"hunk spans multiple targets: {line}"
            parsed_news = []
            for n in news:
                b = split_line(n[1:])
                if b is None:
                    return False, f"changed line is not a pure test-module list line: {n[1:].strip()!r}"
                parsed_news.append(b)
            indent = parsed_news[0][0]
            if any(b[0] != indent for b in parsed_news) or not all(b[2] for b in parsed_news[:-1]):
                return False, f"indentation or continuation changed: {news[-1][1:].strip()!r}"
            if old_n == 0:
                if not parsed_news[-1][2]:
                    return False, f"indentation or continuation changed: {news[-1][1:].strip()!r}"
                if not _valid_predecessor(new_lines, new_start, where, target, indent):
                    return False, f"inserted line does not follow a continued unittest list: {line}"
                if not _valid_successor(new_lines, new_start + new_n, where, target, indent):
                    return False, f"inserted continuation does not precede a unittest list line: {line}"
                for b in parsed_news:
                    added_all.extend(b[1])
            else:
                parsed_olds = []
                for o in olds:
                    a = split_line(o[1:])
                    if a is None:
                        return False, f"changed line is not a pure test-module list line: {o[1:].strip()!r}"
                    parsed_olds.append(a)
                if (any(a[0] != indent for a in parsed_olds)
                        or not all(a[2] for a in parsed_olds[:-1])
                        or parsed_news[-1][2] != parsed_olds[-1][2]):
                    return False, f"indentation or continuation changed: {news[-1][1:].strip()!r}"
                if not _valid_predecessor(new_lines, new_start, where, target, indent):
                    return False, f"changed line does not follow a continued unittest list: {line}"
                if parsed_news[-1][2] and not _valid_successor(new_lines, new_start + new_n, where, target, indent):
                    return False, f"continued line does not precede a unittest list line: {line}"
                old_tokens = [tok for a in parsed_olds for tok in a[1]]
                new_tokens = [tok for b in parsed_news for tok in b[1]]
                if not is_insertion(old_tokens, new_tokens):
                    return False, f"tokens were removed or reordered, not only added: {news[-1][1:].strip()!r}"
                it = iter(old_tokens)
                next_old = next(it, None)
                for tok in new_tokens:
                    if next_old is not None and tok == next_old:
                        next_old = next(it, None)
                    else:
                        added_all.append(tok)
            i += 1 + old_n + new_n
            continue
        if line.startswith(("diff --git", "index ", "--- ", "+++ ")):
            i += 1
            continue
        # Mode changes, renames, deletions, binary markers, "\ No newline at end of file".
        return False, f"unsupported diff line: {line}"
    if not saw_hunk:
        return True, []
    missing = sorted(set(added_all) - aggregate_tokens(new_text))
    if missing:
        return False, f"added modules not run by {AGGREGATE}: {','.join(missing)}"
    return True, added_all


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip().splitlines()[-1])
        return 2
    root, base = argv[1], argv[2]
    try:
        # Working tree against the base covers committed, staged and unstaged edits at once.
        diff = subprocess.run(
            ["git", "-C", root, "diff", "--no-renames", "--no-ext-diff", "--no-color", "-U0",
             base, "--", MAKEFILE],
            check=True, text=True, capture_output=True).stdout
        with open(f"{root}/{MAKEFILE}", encoding="utf-8") as fh:
            new_text = fh.read()
    except (OSError, UnicodeDecodeError, subprocess.CalledProcessError) as exc:
        print(f"makefile_list_edit: cannot read the {MAKEFILE} change: {exc}")
        return 2
    ok, detail = classify(diff, new_text)
    if not ok:
        print(f"makefile_list_edit: not list-only: {detail}")
        return 1
    print("MAKEFILE-LIST-ONLY added=" + ",".join(detail))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
