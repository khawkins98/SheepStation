#!/usr/bin/env python3
"""check_test_references.py -- every test a runner names must exist in this tree (#3646).

WHY (technical).  The public export removes files by manifest.  A Makefile recipe,
`tools/gates.sh` or a workflow that still names a removed test module fails only when
that runner executes (`python3 -m unittest test_gone` -> ModuleNotFoundError), which the
export's doc checkers never do.  The dead-weight PR (#3720) shipped exactly that: three
`test_hvf_*` modules excluded from the export but still listed in `test-tools-ci`.  This
checker reads the runners as text and resolves every name they hand to unittest, every
`test_*.py` path they mention, and every module in the runner-inventory backlog, so the
export fails at build time instead of in the first public CI run.

WHY (plain).  If a runner names a test, the test has to be there.

What it reads (tracked files only, via `git ls-files`):
  * Makefiles (`Makefile`, `GNUmakefile`, `*.mk`; not configure templates), `tools/gates.sh`,
    `.github/workflows/*.yml|yaml`.  Backslash continuations are joined first.
  * After `-m unittest`: each module argument (`test_x`, `pkg.test_x`, `dir-with-dash.test_x`,
    or a `*.py` path), and for `discover`, the `-s` directory and a literal `-p` file name.
  * Anywhere outside a full-line comment: a path-like token ending in `test_*.py`.
  * `SheepShaver/tools/tool-test-runner-backlog.json`: every module name in its lists.
A name resolves if it exists relative to any candidate base: a `cd DIR` on the same logical
line, a workflow's `working-directory:` values, the file's own directory, or the repo root.

DELIBERATE LIMITS (it does not establish these):
  * That the named tests pass, or that the runner reaches them; it checks existence only.
  * Names built at run time (anything containing `$`, globs, `%`) are skipped, not resolved.
  * Mentions in full-line comments are ignored; a trailing comment is still scanned.
  * Resolution against several bases is lenient: a name that exists under some other base
    than the one the runner really uses passes, and a bare name (`test_x`, `test_x.py`)
    passes when any tracked file has that name, because runners often `cd` through a shell
    variable.  It catches deletions, not wrong directories.
Exit 0 when every name resolves, 1 with one `file:line: name` per miss, 2 on a setup error.
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import sys
from pathlib import Path

BACKLOGS = {"SheepShaver/tools/tool-test-runner-backlog.json": "SheepShaver/tools/tests"}
UNITTEST = re.compile(r"-m\s+unittest\b(.*)")
CD = re.compile(r"\bcd\s+([^\s;&|)]+)")
WORKDIR = re.compile(r"^\s*working-directory:\s*['\"]?([^'\"\s#]+)")
PATH_TOKEN = re.compile(r"(?<![\w$./*%-])((?:[\w.-]+/)*test_[\w-]*\.py)\b")
MODULE = re.compile(r"[A-Za-z_][\w-]*(?:\.[A-Za-z_][\w-]*)*\Z")
STOP = re.compile(r"[;&|)`'\"]")


def tracked(root: Path) -> list[str]:
    out = subprocess.run(["git", "-C", str(root), "ls-files", "-z"], capture_output=True,
                         check=True, timeout=120).stdout.decode()
    return [p for p in out.split("\0") if p]


def runner_files(paths: list[str]) -> list[str]:
    def wanted(p: str) -> bool:
        name = p.rsplit("/", 1)[-1]
        return (name in ("Makefile", "GNUmakefile") or name.endswith(".mk")
                or (p.startswith("SheepShaver/mk/") and name.endswith(".txt"))
                or p == "tools/gates.sh"
                or (p.startswith(".github/workflows/") and name.endswith((".yml", ".yaml"))))
    return sorted(p for p in paths if wanted(p))


def logical_lines(text: str):
    """Yield (first line number, joined text), joining backslash continuations."""
    buf, start = [], None
    for n, line in enumerate(text.splitlines(), 1):
        if start is None:
            start = n
        if line.rstrip().endswith("\\"):
            buf.append(line.rstrip()[:-1])
            continue
        buf.append(line)
        yield start, " ".join(buf)
        buf, start = [], None
    if buf:
        yield start, " ".join(buf)


def unittest_names(args: str) -> list[str]:
    """Module/path/discover names after `-m unittest`, up to the end of that command."""
    args = STOP.split(args, 1)[0]
    words = args.split()
    names = []
    if words and words[0] == "discover":
        it = iter(words[1:])
        start = None
        for w in it:
            if w in ("-s", "--start-directory"):
                start = next(it, None)
                if start:
                    names.append(start.rstrip("/") + "/")
            elif w in ("-p", "--pattern"):
                pat = next(it, None)
                if pat and not any(c in pat for c in "*?["):
                    names.append(f"{start.rstrip('/')}/{pat}" if start else pat)
            elif w in ("-t", "--top-level-directory"):
                next(it, None)
        return names
    for w in words:
        if w.startswith("-"):
            continue
        names.append(w)
    return names


def candidates(name: str) -> list[str]:
    if name.endswith("/") or name.endswith(".py"):
        return [name]
    if not MODULE.match(name):
        return []
    rel = name.replace(".", "/")
    return [rel + ".py", rel + "/__init__.py"]


def resolves(root: Path, bases: list[Path], name: str, basenames: set[str]) -> bool:
    forms = candidates(name)
    if not forms:
        return True  # not a module or path we can judge
    if any((b / f).exists() for b in bases for f in forms):
        return True
    # A bare name (no directory, no package) is often resolved against a directory held
    # in a shell variable (`"$NS_DIR/tools/$input"`, `cd "$NS_DIR/tools"`) that this text
    # scan cannot evaluate.  Accept it when a tracked file anywhere has that name, so a
    # deletion is still caught; a wrong directory is not (see DELIBERATE LIMITS).
    return "/" not in name and "." not in name.removesuffix(".py") and (
        (name if name.endswith(".py") else name + ".py") in basenames)


def skip(name: str) -> bool:
    return any(c in name for c in "$*?[%{") or name in ("discover",)


def check(root: Path) -> list[str]:
    paths = tracked(root)
    basenames = {p.rsplit("/", 1)[-1] for p in paths}
    misses: list[str] = []
    for rel in runner_files(paths):
        text = (root / rel).read_text(encoding="utf-8", errors="replace")
        own = (root / rel).parent
        if rel.startswith("SheepShaver/mk/") and rel.endswith(".txt"):
            bases = [root / "SheepShaver/tools", own, root]
            for lineno, line in enumerate(text.splitlines(), 1):
                body = line.split("#", 1)[0].strip()
                if not body:
                    continue
                for name in body.split():
                    if skip(name) or resolves(root, bases, name, basenames):
                        continue
                    misses.append(f"{rel}:{lineno}: {name}")
            continue
        workdirs = [root / m.group(1) for m in map(WORKDIR.match, text.splitlines()) if m]
        for lineno, line in logical_lines(text):
            if line.lstrip().startswith("#"):
                continue
            bases = [own / d for d in CD.findall(line)] + [root / d for d in CD.findall(line)]
            if rel.endswith(".mk") and own.name == "mk":
                bases += [own.parent]
            elif rel == "tools/gates.sh":
                bases += [root / "SheepShaver/tools", root / "SheepShaver/e2e"]
            bases += workdirs + [own, root]
            names = []
            for m in UNITTEST.finditer(line):
                names += unittest_names(m.group(1))
            names += PATH_TOKEN.findall(line)
            for name in dict.fromkeys(names):
                if skip(name) or resolves(root, bases, name, basenames):
                    continue
                misses.append(f"{rel}:{lineno}: {name}")
    for rel, base in BACKLOGS.items():
        p = root / rel
        if not p.exists():
            continue
        data = json.loads(p.read_text())
        for key, value in data.items():
            if key.startswith("_") or not isinstance(value, list):
                continue
            for name in value:
                if not (root / base / f"{name}.py").exists():
                    misses.append(f"{rel}: {key}: {name}")
    return misses


def main(argv=None) -> int:
    args = sys.argv[1:] if argv is None else argv
    root = Path(args[0]) if args else Path(__file__).resolve().parents[1]
    try:
        misses = check(root)
    except (OSError, subprocess.SubprocessError, json.JSONDecodeError) as e:
        print(f"check_test_references: ERROR {e}", file=sys.stderr)
        return 2
    for m in misses:
        print(f"check_test_references: MISSING {m}")
    print(f"check_test_references: {'FAIL' if misses else 'PASS'} missing={len(misses)}")
    return 1 if misses else 0


if __name__ == "__main__":
    sys.exit(main())
