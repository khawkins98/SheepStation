#!/usr/bin/env python3
"""Every file the packaged `sheep` launcher can run or import must be in SheepStation's bundle.

WHY (technical): the release app copies the launcher into
`SheepStation.app/Contents/Resources/launcher/` from an explicit list, the `bundle.resources`
map in `SheepStation/src-tauri/tauri.conf.json`. Nothing tied that list to the launcher's own
code, so when #2911 made `sheep boot` exec `TOOLS_DIR / "core/ns-host-lease"` (which execs
`ns-boot-lock.sh`), the packaged app raised FileNotFoundError before the emulator started and
the golden path failed at `stage=install`. #2795 is the same class: three `ss-slot-boot.sh`
helpers were missing, so the #2642 stale-profile guard silently failed open in the app.
Plain terms: a new helper added to the launcher worked in every checkout and broke only the
shipped app, which is the one place no tool test looked.

HOW: statically, with no app build. Start from the launcher entry point (`sheep`), and follow
every run-time file reference it makes, transitively through each bundled file:
  * Python (by suffix or shebang), evaluated with `ast`, not regex:
      - `import x` / `from x import` that name a module beside the file or in `tools/` (the
        launchers put `tools/` on sys.path), `from sheeplib import x`, `from . import x`, and
        `importlib.import_module("x")` with a literal name;
      - paths rooted at `__file__`: `Path(__file__)` with `.resolve()`, `.parent`,
        `.parents[N]`, `.with_name("x")`, and `os.path.dirname/abspath/realpath(__file__)`;
        any name assigned one of those (flow-insensitive, so `TOOLS_DIR`, a local `here`);
      - joins onto such a root: `ROOT / "x"`, `str(ROOT) + "/x"`, `f"{ROOT}/x"` and
        `os.path.join(ROOT, "x", ...)`, all with literal string parts.
  * Shell: a script-dir root is `$(dirname "$0")`, `$(dirname "$BASH_SOURCE")`,
    `$(dirname "${BASH_SOURCE[0]}")`, `${0%/*}` or `${BASH_SOURCE[0]%/*}` (quoted or not); a
    root VAR is one assigned a root (also via `$(cd "<root>[/sub]" && pwd)`) or assigned another
    root VAR (`H="$SCRIPT_DIR"`, repeated to a fixed point). Then `<root>/x`, `$VAR/x` and
    `${VAR}/x` are references, wherever they appear (`bash "$H/x"`, `python3 "$VAR/x.py"`, ...).
  * Boot profiles: `PREFS=` / `TEMPLATE=` repo-relative paths.

NOT SEEN (references the scan cannot evaluate, so a new helper named this way escapes it):
names computed at run time (`import_module(name)`, `__import__`, `getattr`, `exec`, `runpy`
with a variable), paths whose literal part is held in a variable (`TOOLS_DIR / helper_name`,
`"$DIR/$f"`), paths read from data files other than boot profiles, `$PATH` lookups, `source`d
or `eval`'d shell text built from strings, and roots derived some other way (`$PWD`, `cd` then a
relative path, `sys.argv[0]`).
Each reference that names a git-tracked FILE must be covered by a resources entry
(an exact key, or a glob whose directory matches and whose basename pattern matches), and the
entry must place it at `launcher/<same repo path>`, because the launcher finds its helpers by
paths relative to itself.

WHAT THIS DOES NOT ESTABLISH: that a covered helper works in the app (its own run-time needs,
such as a binary on PATH, are not traced), references built dynamically (a path assembled from
a variable string, `getattr` imports), or that Tauri copies globs the way `fnmatch` reads them.
References to paths git does not track (user caches, `.venv`, configure and build outputs,
`$HOME`) are not bundling candidates and are skipped; directories are skipped because their
contents are matched file by file. A deliberately unbundled file needs an ALLOWLIST entry below
with the reason the packaged app cannot reach it; do not add one to make the test pass.
"""
from __future__ import annotations

import ast
import fnmatch
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path, PurePosixPath

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parent.parent
CONF = REPO / "SheepStation" / "src-tauri" / "tauri.conf.json"
RUST_SRC = REPO / "SheepStation" / "src-tauri" / "src"
PACKAGE_RELEASE = REPO / "SheepStation" / "tools" / "package-release.py"
# `sheep` is the launcher; the remaining entry points are invoked DIRECTLY by SheepStation's
# Rust side (guest_software_update.py in software_update.rs, native-hfsplus.py in
# volumes.rs/vm.rs, apm-tool in vm.rs), so `sheep` alone may not name all of them and listing
# them here ties both their bundle entries and their own imports to this audit.
ENTRY_POINTS: tuple[str, ...] = ()
LAUNCHER_PREFIX = "launcher/"

# Files the launcher code names that the packaged app deliberately does NOT carry. Each reason
# says why the packaged app cannot reach the reference (or reaches it only behind an existence
# check that degrades by design). Keep this short: every entry is a file the app runs without.
ALLOWLIST = {
    # The emulator binary is bundled by the app itself (not as a launcher resource) and passed
    # explicitly; these are the development-tree defaults (sheep BINARY, ss-slot-boot.sh
    # DEFAULT_BINARY, boot-signature.sh BIN, sheeplib DEFAULT_BINARY).
    "SheepShaver/src/Unix/SheepShaver": "emulator binary; the app passes its own",
    # Developer build-tree checks: `sheep doctor` remedies and build freshness, guarded by
    # `.exists()` in sheeplib/preflight.py; a packaged app has no source tree to measure.
    "SheepShaver/tools/core/check-build-fresh.sh": "dev build freshness; preflight skips when absent",
    "SheepShaver/tools/core/ns-ccache": "dev ccache wrapper; named only in `sheep doctor` text",
    # `sheep baseline` is a developer command against the 9.2.1 contract; the app never runs it.
    "SheepShaver/tools/baselines/newworld-921.toml": "`sheep baseline` default; dev-only",
    # Golden-path receipt reporting (`sheep doctor` / `sheep golden`), repo-root dev tooling.
    "tools/golden_path_receipt.py": "golden receipt report; dev-only command",
    "SheepStation/core/src/vm.rs": "readiness source scan; dev-only command",
    # Dev CLI boot admission (`sheep boot`); the packaged app sets NS_SHEEP_BOOT_NO_TOKEN=1
    # so end-user Macs run uncapped without dev-host boot tokens (#39).
    "SheepShaver/tools/core/ns-host-lease": "dev CLI boot admission; packaged app sets NS_SHEEP_BOOT_NO_TOKEN=1",
    # ata_driver.py rebuilds its committed payload from source only in its own tests (needs
    # GNU binutils); the launcher uses the embedded bytes.
    "SheepShaver/tools/ata-driver/atadisk.s": "driver source; rebuilt only by its tests",
}


# --------------------------------------------------------------------------- resources map

def load_resources(conf_path: Path = CONF) -> list[tuple[str, str]]:
    """(repo-relative source pattern, destination) pairs from bundle.resources."""
    data = json.loads(conf_path.read_text())
    resources = data["bundle"]["resources"]
    if not isinstance(resources, dict):
        raise AssertionError("bundle.resources must be the {source: destination} map form")
    base = conf_path.parent
    out = []
    for src, dest in resources.items():
        rel = os.path.normpath(os.path.join(os.path.relpath(base, REPO), src))
        out.append((PurePosixPath(rel).as_posix(), dest))
    return out


def covering_entry(rel: str, resources: list[tuple[str, str]]) -> str | None:
    """Return a problem string, or None if `rel` is bundled at launcher/<rel>."""
    want_dir = LAUNCHER_PREFIX + PurePosixPath(rel).parent.as_posix() + "/"
    for pat, dest in resources:
        if any(c in pat for c in "*?["):
            pdir, pbase = PurePosixPath(pat).parent.as_posix(), PurePosixPath(pat).name
            if pdir == PurePosixPath(rel).parent.as_posix() and fnmatch.fnmatchcase(PurePosixPath(rel).name, pbase):
                if dest.rstrip("/") + "/" != want_dir:
                    return f"glob {pat!r} places it under {dest!r}, launcher expects {want_dir!r}"
                return None
        elif pat == rel:
            if dest != LAUNCHER_PREFIX + rel:
                return f"entry {pat!r} places it at {dest!r}, launcher expects {LAUNCHER_PREFIX + rel!r}"
            return None
    return "not in bundle.resources"


# --------------------------------------------------------------------------- reference scan

def is_python(path: Path) -> bool:
    if path.suffix == ".py":
        return True
    try:
        first = path.read_text(errors="replace").split("\n", 1)[0]
    except OSError:
        return False
    return first.startswith("#!") and "python" in first


def is_shell(path: Path) -> bool:
    if path.suffix == ".sh":
        return True
    try:
        first = path.read_text(errors="replace").split("\n", 1)[0]
    except OSError:
        return False
    return first.startswith("#!") and ("bash" in first or first.rstrip().endswith("/sh"))


class _PathEval:
    """Evaluate the small Path-expression language the launcher uses to name its helpers."""

    def __init__(self, path: Path, tree: ast.AST):
        self.file = path.resolve()
        self.env: dict[str, Path] = {}
        # Flow-insensitive: a name assigned a Path expression anywhere names that path. The
        # launcher's constants are module-level and assigned once, so this is exact for them.
        for _ in range(3):  # names defined from other names (TOOLS_DIR -> SHEEPSHAVER_DIR)
            for node in ast.walk(tree):
                if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
                    val = self.eval(node.value)
                    if val is not None:
                        self.env[node.targets[0].id] = val

    @staticmethod
    def _literal(node: ast.AST) -> str | None:
        return node.value if isinstance(node, ast.Constant) and isinstance(node.value, str) else None

    def eval(self, node: ast.AST) -> Path | None:
        if isinstance(node, ast.Name) and node.id == "__file__":
            return self.file
        if isinstance(node, ast.Call):
            f = node.func
            # Path(x), str(x), os.fspath(x): the same location, as a Path or as a string.
            if isinstance(f, ast.Name) and f.id in ("Path", "str") and len(node.args) == 1:
                return self.eval(node.args[0])
            dotted = ast.unparse(f)
            if dotted in ("os.fspath", "os.path.abspath", "os.path.realpath", "os.path.normpath") \
                    and len(node.args) == 1:
                return self.eval(node.args[0])
            if dotted == "os.path.dirname" and len(node.args) == 1:
                base = self.eval(node.args[0])
                return base.parent if base is not None else None
            if dotted == "os.path.join" and node.args:
                base = self.eval(node.args[0])
                parts = [self._literal(a) for a in node.args[1:]]
                if base is None or not parts or any(x is None for x in parts):
                    return None
                return base.joinpath(*parts)
            if isinstance(f, ast.Attribute):
                base = self.eval(f.value)
                if base is None:
                    return None
                if f.attr in ("resolve", "absolute", "expanduser") and not node.args:
                    return base
                if f.attr == "with_name" and len(node.args) == 1 and isinstance(node.args[0], ast.Constant) \
                        and isinstance(node.args[0].value, str):
                    return base.with_name(node.args[0].value)
            return None
        if isinstance(node, ast.Attribute) and node.attr == "parent":
            base = self.eval(node.value)
            return base.parent if base is not None else None
        if isinstance(node, ast.Subscript) and isinstance(node.value, ast.Attribute) and node.value.attr == "parents":
            base = self.eval(node.value.value)
            idx = node.slice
            if base is not None and isinstance(idx, ast.Constant) and isinstance(idx.value, int):
                return base.parents[idx.value]
            return None
        if isinstance(node, ast.Name):
            return self.env.get(node.id)
        if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Div):
            left = self.eval(node.left)
            if left is not None and isinstance(node.right, ast.Constant) and isinstance(node.right.value, str):
                return left / node.right.value
        # String concatenation onto a root: `str(TOOLS_DIR) + "/x.py"` (the literal must start
        # with "/", otherwise it extends the root's last component rather than joining).
        if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
            left, lit = self.eval(node.left), self._literal(node.right)
            if left is not None and lit is not None and lit.startswith("/") and lit.strip("/"):
                return left / lit.lstrip("/")
        # f"{TOOLS_DIR}/x.py": one root placeholder first, then literal text only.
        if isinstance(node, ast.JoinedStr) and len(node.values) >= 2 \
                and isinstance(node.values[0], ast.FormattedValue) \
                and all(isinstance(v, ast.Constant) for v in node.values[1:]):
            root = self.eval(node.values[0].value)
            tail = "".join(v.value for v in node.values[1:])
            if root is not None and tail.startswith("/") and tail.strip("/"):
                return root / tail.lstrip("/")
        return None


def python_references(path: Path) -> set[Path]:
    tree = ast.parse(path.read_text(), filename=str(path))
    ev = _PathEval(path, tree)
    refs: set[Path] = set()

    def visit(node: ast.AST) -> None:
        joins = (isinstance(node, ast.BinOp) and isinstance(node.op, (ast.Div, ast.Add))) \
            or isinstance(node, ast.JoinedStr) \
            or (isinstance(node, ast.Call) and ast.unparse(node.func) == "os.path.join")
        if joins:
            val = ev.eval(node)
            if val is not None:
                refs.add(val)
                return  # inner `a / "b"` of `a / "b" / "c"` is a directory, not a reference
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == "with_name":
            val = ev.eval(node)
            if val is not None:
                refs.add(val)
        for child in ast.iter_child_nodes(node):
            visit(child)

    visit(tree)

    here = path.resolve().parent
    search = [here, TOOLS, TOOLS / "core", TOOLS / "diagnostics"]  # launchers insert tools/ and subdirs on sys.path
    for node in ast.walk(tree):
        names: list[tuple[Path, str]] = []
        if isinstance(node, ast.Import):
            names = [(d, a.name.split(".")[0]) for a in node.names for d in search]
        elif isinstance(node, ast.ImportFrom):
            if node.level:  # `from . import x` / `from .x import y`
                pkg = here
                for _ in range(node.level - 1):
                    pkg = pkg.parent
                if node.module:
                    names = [(pkg, node.module.split(".")[0])]
                else:
                    names = [(pkg, a.name) for a in node.names]
            elif node.module:
                top = node.module.split(".")[0]
                names = [(d, top) for d in search]
                for d in search:  # `from sheeplib import assets` names sheeplib/assets.py
                    if (d / top).is_dir():
                        names += [(d / top, a.name) for a in node.names]
        # importlib.import_module("x") / import_module("x"), literal names only.
        if isinstance(node, ast.Call) and ast.unparse(node.func) in ("importlib.import_module", "import_module") \
                and node.args and _PathEval._literal(node.args[0]):
            mod = _PathEval._literal(node.args[0])
            if not mod.startswith("."):
                parts = mod.split(".")
                for d in search:
                    names.append((d.joinpath(*parts[:-1]), parts[-1]))
        for d, name in names:
            for cand in (d / f"{name}.py", d / name / "__init__.py"):
                if cand.is_file():
                    refs.add(cand)
    return refs


# A script-dir root: `$(dirname "$0")`, `$(dirname "$BASH_SOURCE")`,
# `$(dirname "${BASH_SOURCE[0]}")` (quotes optional), `${0%/*}`, `${BASH_SOURCE[0]%/*}`.
_SELF = r'(?:0|\{0\}|BASH_SOURCE(?:\[0\])?|\{BASH_SOURCE(?:\[0\])?\})'
_ROOT = (r'(?:\$\(dirname\s+"?\$' + _SELF + r'"?\)'
         r'|\$\{(?:0|BASH_SOURCE(?:\[0\])?)%/\*\})')
_NAME = r'[A-Za-z_][A-Za-z0-9_]*'
_SUB = r'((?:/[A-Za-z0-9_.-]+)*)'
_PATH_TAIL = r'/([A-Za-z0-9_.][A-Za-z0-9_./-]*)'


def _var_ref(var: str) -> str:
    return r'\$(?:' + re.escape(var) + r'\b|\{' + re.escape(var) + r'\})'


def shell_references(path: Path) -> set[Path]:
    text = path.read_text(errors="replace")
    here = path.resolve().parent

    def under(base: Path, sub: str | None) -> Path:
        return Path(os.path.normpath(base / (sub or "").lstrip("/"))) if sub else base

    # Root variables: assigned a root directly, through `$(cd "<root>[/sub]" && pwd)`, or
    # (repeated to a fixed point) from another root variable, e.g. `H="$SCRIPT_DIR"`.
    dirs: dict[str, Path] = {}
    assign = re.compile(r'^\s*(?:local\s+|export\s+|readonly\s+)?(' + _NAME + r')=(.*)$', re.M)
    for _ in range(4):
        before = dict(dirs)
        for m in assign.finditer(text):
            var, rhs = m.group(1), m.group(2).strip().strip('"\'')
            if "$" not in rhs:
                continue
            hit = re.match(r'"?\$\(cd\s+"?' + _ROOT + _SUB + r'"?\s*&&\s*pwd', rhs) \
                or re.match(r'"?' + _ROOT + _SUB + r'"?\s*$', rhs)
            if hit:
                dirs[var] = under(here, hit.group(1))
                continue
            hit = re.match(r'"?\$(?:(' + _NAME + r')|\{(' + _NAME + r')\})' + _SUB + r'"?\s*$', rhs) \
                or re.match(r'"?\$\(cd\s+"?\$(?:(' + _NAME + r')|\{(' + _NAME + r')\})' + _SUB
                            + r'"?\s*&&\s*pwd', rhs)
            if hit:
                other = hit.group(1) or hit.group(2)
                if other in before and other != var:
                    dirs[var] = under(before[other], hit.group(3))
        if dirs == before:
            break
    refs: set[Path] = set()
    for m in re.finditer(_ROOT + _PATH_TAIL, text):
        refs.add(Path(os.path.normpath(here / m.group(1))))
    for var, base in dirs.items():
        for m in re.finditer(_var_ref(var) + _PATH_TAIL, text):
            refs.add(Path(os.path.normpath(base / m.group(1))))
    return refs


def profile_references(path: Path) -> set[Path]:
    refs = set()
    for line in path.read_text(errors="replace").splitlines():
        m = re.match(r"""^(?:PREFS|TEMPLATE)=['"]?([^'"\s]+)""", line)
        if m and not m.group(1).startswith("/"):
            refs.add(REPO / m.group(1))
    return refs


def references(path: Path) -> set[Path]:
    if path.suffix == ".profile":
        return profile_references(path)
    if is_python(path):
        return python_references(path)
    if is_shell(path):
        return shell_references(path)
    return set()


def repo_rel(p: Path) -> str | None:
    try:
        return Path(os.path.normpath(p)).relative_to(REPO).as_posix()
    except ValueError:
        return None


def bundled_files(resources: list[tuple[str, str]]) -> set[str]:
    """Every checkout file a resources entry covers (globs expanded on disk)."""
    out = set()
    for pat, _dest in resources:
        for hit in REPO.glob(pat):
            if hit.is_file():
                out.add(hit.relative_to(REPO).as_posix())
    return out


def tracked_files() -> set[str]:
    """Files git tracks. Only these are bundling candidates.

    WHY: a configured or test-ready checkout also holds generated files the launcher names
    (`src/Unix/Makefile` after configure, `e2e/.venv/bin/python` after `make e2e-setup`). Their
    presence depends on the checkout's history, not on the bundle, so judging them by existence
    made this test pass on a fresh clone and fail on a configured one. A tracked file is the
    same on every checkout and in CI.
    """
    out = subprocess.run(["git", "-C", str(REPO), "ls-files", "-z"], capture_output=True, check=True, timeout=60)
    return {p for p in out.stdout.decode().split("\0") if p}


def audit(resources: list[tuple[str, str]], allowlist: dict[str, str] = ALLOWLIST,
          entry_points=None) -> tuple[list[str], set[str]]:
    """Return (problems, scanned). Scans the entry points plus every bundled launcher file."""
    if entry_points is None:
        entry_points = tuple(sorted(set(ENTRY_POINTS) | rust_invoked_launcher_files()))
    problems: list[str] = []
    # Every launcher-side entry must mirror the checkout layout, including ones reached only
    # through a directory listing (boot-profiles/, prefs-templates/), which no single file
    # reference names: the launcher finds them relative to itself.
    for pat, dest in resources:
        if pat.startswith("SheepShaver/"):
            want = LAUNCHER_PREFIX + (PurePosixPath(pat).parent.as_posix() + "/" if any(c in pat for c in "*?[") else pat)
            if dest != want:
                problems.append(f"{pat}: bundled at {dest!r}, launcher layout needs {want!r}")
    for ep in entry_points:
        why = covering_entry(ep, resources)
        if why:
            problems.append(f"{ep}: entry point {why}")
    queue = list(entry_points) + sorted(f for f in bundled_files(resources)
                                         if covering_entry(f, resources) is None
                                         and f.startswith("SheepShaver/"))
    scanned: set[str] = set()
    tracked = tracked_files()
    while queue:
        rel = queue.pop()
        if rel in scanned:
            continue
        scanned.add(rel)
        src = REPO / rel
        if not src.is_file():
            continue
        for ref in sorted(references(src)):
            r = repo_rel(ref)
            if r is None or r not in tracked:
                continue  # outside the checkout, a directory, generated or untracked: skipped
            if r in allowlist:
                continue
            why = covering_entry(r, resources)
            if why:
                problems.append(f"{r}: referenced by {rel}: {why}")
            elif r not in scanned:
                queue.append(r)
    return sorted(set(problems)), scanned


def _tokenize_rust(text: str) -> list[tuple[str, str]]:
    """Tokenize Rust source into (kind, value) while stripping comments and char literals."""
    tokens: list[tuple[str, str]] = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c.isspace():
            i += 1
            continue
        if text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j + 1
            continue
        if text.startswith("/*", i):
            depth, j = 1, i + 2
            while j < n and depth:
                if text.startswith("/*", j):
                    depth, j = depth + 1, j + 2
                elif text.startswith("*/", j):
                    depth, j = depth - 1, j + 2
                else:
                    j += 1
            i = j
            continue
        # Raw strings: r"...", r#"..."#, br"...", br#"..."#.
        raw_match = re.match(r'(?:b?r)(#*)"', text[i:i + 32])
        if raw_match and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
            close = '"' + raw_match.group(1)
            start = i + raw_match.end()
            end = text.find(close, start)
            if end < 0:
                tokens.append(("STRING", text[start:]))
                break
            tokens.append(("STRING", text[start:end]))
            i = end + len(close)
            continue
        # Regular or byte string literals.
        if (c == '"' or (c == "b" and i + 1 < n and text[i + 1] == '"'
                         and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")))):
            start = i + (2 if c == "b" else 1)
            j = start
            chars: list[str] = []
            while j < n and text[j] != '"':
                if text[j] == "\\" and j + 1 < n:
                    chars.append(text[j:j + 2])
                    j += 2
                else:
                    chars.append(text[j])
                    j += 1
            tokens.append(("STRING", "".join(chars)))
            i = j + 1
            continue
        # Char literals (must not mistake lifetimes `'a` for char literals).
        if c == "'":
            char_match = re.match(r"'(?:\\(?:x[0-9a-fA-F]{2}|u\{[0-9a-fA-F]+\}|.)|[^\\'\n])'",
                                  text[i:i + 16])
            if char_match:
                i += char_match.end()
                continue
            tokens.append(("PUNCT", c))
            i += 1
            continue
        if c.isalpha() or c == "_":
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] == "_"):
                j += 1
            tokens.append(("IDENT", text[i:j]))
            i = j
            continue
        if c.isdigit():
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] == "_"):
                j += 1
            tokens.append(("OTHER", text[i:j]))
            i = j
            continue
        tokens.append(("PUNCT", c))
        i += 1
    return tokens


def _skip_rust_attr(tokens: list[tuple[str, str]], idx: int) -> tuple[int, str | None]:
    """Skip `#[...]` starting at `#`; return `(next_idx, path_attr_value)`."""
    if idx + 1 >= len(tokens) or tokens[idx] != ("PUNCT", "#") or tokens[idx + 1] != ("PUNCT", "["):
        return idx, None
    depth = 1
    j = idx + 2
    inner: list[tuple[str, str]] = []
    while j < len(tokens) and depth:
        if tokens[j] == ("PUNCT", "["):
            depth += 1
        elif tokens[j] == ("PUNCT", "]"):
            depth -= 1
            if depth == 0:
                j += 1
                break
        inner.append(tokens[j])
        j += 1
    path_val = None
    if len(inner) == 3 and inner[0] == ("IDENT", "path") and inner[1] == ("PUNCT", "=") \
            and inner[2][0] == "STRING":
        path_val = inner[2][1]
    return j, path_val


def _is_cfg_test_attr(tokens: list[tuple[str, str]], idx: int) -> int | None:
    """If `tokens[idx:]` starts with `#[cfg(test)]`, return index right after `]`, else None."""
    if idx + 7 <= len(tokens) and tokens[idx:idx + 7] == [
        ("PUNCT", "#"), ("PUNCT", "["), ("IDENT", "cfg"), ("PUNCT", "("),
        ("IDENT", "test"), ("PUNCT", ")"), ("PUNCT", "]"),
    ]:
        return idx + 7
    return None


def _non_test_rust_strings(text: str) -> tuple[list[str], set[str]]:
    """Return `(string_literals_in_prod, test_only_included_filenames)` from Rust source."""
    tokens = _tokenize_rust(text)
    strings: list[str] = []
    test_only_paths: set[str] = set()
    i, n = 0, len(tokens)
    while i < n:
        after_cfg = _is_cfg_test_attr(tokens, i)
        if after_cfg is not None:
            i = after_cfg
            # Consume chained attributes on the same test-only item (e.g. `#[path = "..."]`).
            while i < n and tokens[i] == ("PUNCT", "#") and i + 1 < n and tokens[i + 1] == ("PUNCT", "["):
                i, path_val = _skip_rust_attr(tokens, i)
                if path_val is not None:
                    test_only_paths.add(path_val)
            if i >= n:
                break
            first_ident = tokens[i][1] if tokens[i][0] == "IDENT" else ""
            brace_depth = 0
            paren_depth = 0
            saw_brace = False
            statement_like = first_ident in {"static", "const", "let", "type", "use"}
            while i < n:
                kind, val = tokens[i]
                if kind == "PUNCT":
                    if val == "{":
                        saw_brace = True
                        brace_depth += 1
                    elif val == "}":
                        if brace_depth == 0:
                            # Closing brace of enclosing struct/block around a trailing `#[cfg(test)]` field.
                            break
                        brace_depth -= 1
                        if saw_brace and brace_depth == 0 and not statement_like:
                            i += 1
                            if first_ident == "if" and i < n and tokens[i] == ("IDENT", "else"):
                                i += 1
                                saw_brace = False
                                continue
                            break
                    elif val in ("(", "["):
                        paren_depth += 1
                    elif val in (")", "]"):
                        paren_depth = max(0, paren_depth - 1)
                    elif val == ";" and brace_depth == 0 and paren_depth == 0:
                        i += 1
                        break
                    elif val == "," and brace_depth == 0 and paren_depth == 0 and not saw_brace:
                        i += 1
                        break
                i += 1
            continue
        if tokens[i][0] == "STRING":
            strings.append(tokens[i][1])
        i += 1
    return strings, test_only_paths


def rust_invoked_launcher_files(src_dir: Path = RUST_SRC) -> set[str]:
    """Launcher-relative paths named by non-test SheepStation Rust code."""
    found: set[str] = set()
    rs_files = sorted(src_dir.glob("*.rs"))
    if src_dir == RUST_SRC:
        rs_files.extend(sorted((REPO / "SheepStation/core/src").glob("*.rs")))
    parsed = {rs: _non_test_rust_strings(rs.read_text()) for rs in rs_files}
    test_only_files = {
        (rs.parent / rel).resolve()
        for rs, (_strings, rels) in parsed.items()
        for rel in rels
    }
    for rs, (strings, _rels) in parsed.items():
        if rs.resolve() in test_only_files:
            continue
        for raw in strings:
            if not raw or any(ch.isspace() for ch in raw):
                continue
            if "SheepShaver/tools/" in raw:
                tail = raw.split("SheepShaver/tools/", 1)[1]
                if tail and not tail.endswith("/"):
                    found.add(f"SheepShaver/tools/{tail}")
            elif "SheepShaver/e2e/" in raw and raw.endswith(".py"):
                found.add("SheepShaver/e2e/" + raw.split("SheepShaver/e2e/", 1)[1])
            elif raw == "apm-tool" or raw.endswith("/apm-tool"):
                found.add("SheepShaver/tools/apm-tool")
            elif raw.endswith(".py"):
                if raw.startswith("e2e/"):
                    found.add(f"SheepShaver/{raw}")
                else:
                    found.add(f"SheepShaver/tools/{raw.lstrip('./')}")
    return found


def unar_bundle_problems(
        package_release: Path = PACKAGE_RELEASE,
        staging_ops: Path = REPO / "SheepStation/core/src/staging_ops.rs") -> list[str]:
    """Verify `package-release.py` and `staging_ops.rs` agree on bundled `Contents/MacOS/unar`."""
    problems: list[str] = []
    pr_text = package_release.read_text()
    for needle, label in (
        ('UNAR_NAME = "unar"', "UNAR_NAME constant"),
        ("extra_executables={f\"MacOS/{UNAR_NAME}\":", "stage() extra_executables for MacOS/unar"),
        ("executables={f\"MacOS/{UNAR_NAME}\":", "stage_licences() executables for MacOS/unar"),
        ("unar_problems(app)", "verify_app() unar_problems check"),
    ):
        if needle not in pr_text:
            problems.append(f"{package_release.name}: missing {label} ({needle!r})")

    staging_text = staging_ops.read_text()
    if 'dir.join("unar")' not in staging_text:
        problems.append('staging_ops.rs: expected bundled Contents/MacOS/unar lookup via dir.join("unar")')
    return problems


class BundleCoversLauncher(unittest.TestCase):
    def test_retired_launcher_and_cpython_are_not_bundled(self):
        resources = load_resources()
        for src, dest in resources:
            name = PurePosixPath(src).name.lower()
            self.assertNotIn("launcher/", dest.lower(), f"retired destination {dest!r}")
            self.assertNotIn("python", dest.lower(), f"retired destination {dest!r}")
            self.assertNotIn("python", src.lower(), f"retired source {src!r}")
            self.assertNotIn(name, {"sheep", "ss-slot-boot.sh", "ss-reap.sh", "apm-tool", "boot-signature.sh"},
                             f"retired launcher script {src!r}")
            self.assertNotEqual(PurePosixPath(src).suffix.lower(), ".py", f"retired Python script {src!r}")
            for tok in ("boot-profiles", "prefs-templates", "sheeplib"):
                self.assertNotIn(tok, src.lower(), f"retired launcher/python resource {src!r}")
                self.assertNotIn(tok, dest.lower(), f"retired destination {dest!r}")

        self.assertIn(
            ("SheepShaver/tools/ether-ndrv/ethernet-pci.pef", "ether-ndrv/ethernet-pci.pef"),
            resources,
        )
        self.assertIn(("docs/FAQ.md", "docs/FAQ.md"), resources)
        self.assertFalse((RUST_SRC / "python_runtime.rs").exists())

    def test_rust_invokes_zero_launcher_or_python_scripts(self):
        invoked = rust_invoked_launcher_files()
        allowed_static_assets = {
            "SheepShaver/tools/ether-ndrv/ethernet-pci.pef",
            "SheepShaver/tools/sheeplib/catalog-seed.json",
            "SheepShaver/tools/guest-tools/sheepstation-apps-disc.lock.json",
        }
        self.assertEqual(invoked - allowed_static_assets, set(), invoked)

    def test_unar_bundling_and_rust_staging_ops_agree(self):
        self.assertEqual(unar_bundle_problems(), [])

    def test_scanner_sees_known_reference_forms(self):
        """Pin each extraction form on a real launcher line, so a parser change cannot go blind."""
        sheep = python_references(TOOLS / "core/sheep")
        self.assertIn(TOOLS / "core/ns-host-lease", sheep)            # TOOLS_DIR / "x"
        self.assertIn(TOOLS / "sheeplib" / "assets.py", sheep)   # from sheeplib import x
        stage = python_references(TOOLS / "sheeplib" / "software_stage.py")
        self.assertIn(TOOLS / "core/native-hfsplus.py", stage)        # Path(__file__).parents[2] / "x"
        self.assertIn(TOOLS / "core/apm.py", stage)                   # import x (tools on sys.path)
        lease = python_references(TOOLS / "core/ns-host-lease")
        self.assertIn(TOOLS / "core/ns-boot-lock.sh", lease)          # TOOLS / "x" (other name)
        slot = shell_references(TOOLS / "core/ss-slot-boot.sh")
        self.assertIn(TOOLS / "diagnostics/ss-media-release.py", slot)       # $SCRIPT_DIR/x
        self.assertIn(TOOLS.parent / "e2e" / "sse2e" / "shutdown_wait.py", slot)  # $SCRIPT_DIR/../x
        sig = shell_references(TOOLS / "diagnostics/boot-signature.sh")
        self.assertIn(TOOLS / "core/build-identity", sig)             # $(dirname "${BASH_SOURCE[0]}")/x


class Mutants(unittest.TestCase):
    """The audit must fail on each way a bundle map or scanner can drift."""

    def _audit_with_resources(self, drop_rel: str | None = None,
                              mutate: tuple[str, str] | None = None) -> list[str]:
        resources = [
            ("SheepShaver/tools/core/sheep", "launcher/SheepShaver/tools/core/sheep"),
            ("SheepShaver/tools/core/ss-slot-boot.sh", "launcher/SheepShaver/tools/core/ss-slot-boot.sh"),
            ("SheepShaver/tools/core/ns_flock.py", "launcher/SheepShaver/tools/core/ns_flock.py"),
            ("SheepShaver/tools/sheeplib/*.py", "launcher/SheepShaver/tools/sheeplib/"),
            ("SheepShaver/tools/sheeplib/*.json", "launcher/SheepShaver/tools/sheeplib/"),
            ("SheepShaver/tools/boot-profiles/*.profile", "launcher/SheepShaver/tools/boot-profiles/"),
            ("SheepShaver/tools/prefs-templates/*.prefs", "launcher/SheepShaver/tools/prefs-templates/"),
        ]
        if drop_rel:
            resources = [(p, d) for p, d in resources if p != drop_rel]
        if mutate:
            old, new = mutate
            resources = [(p.replace(old, new), d.replace(old, new)) for p, d in resources]
        problems, _ = audit(resources, entry_points=("SheepShaver/tools/core/sheep",))
        return problems

    def test_removed_resource_fails(self):
        problems = self._audit_with_resources(drop_rel="SheepShaver/tools/core/ss-slot-boot.sh")
        self.assertTrue(any(p.startswith("SheepShaver/tools/core/ss-slot-boot.sh:") for p in problems), problems)

    def test_missing_unar_packaging_hook_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            broken_pr = Path(tmp) / "package-release.py"
            broken_pr.write_text(PACKAGE_RELEASE.read_text().replace("unar_problems(app)", ""))
            problems = unar_bundle_problems(package_release=broken_pr)
            self.assertTrue(any("verify_app" in p for p in problems), problems)

    def test_removed_transitive_resource_fails(self):
        problems = self._audit_with_resources(drop_rel="SheepShaver/tools/core/ns_flock.py")
        self.assertTrue(any(p.startswith("SheepShaver/tools/core/ns_flock.py:") for p in problems), problems)

    def test_broken_glob_fails(self):
        problems = self._audit_with_resources(mutate=("sheeplib/*.py", "sheeplib/*.pyc"))
        self.assertTrue(any(p.startswith("SheepShaver/tools/sheeplib/") for p in problems), problems)

    def test_glob_to_wrong_destination_fails(self):
        problems = self._audit_with_resources(mutate=("tools/sheeplib/", "tools/bad-lib/"))
        self.assertTrue(any("sheeplib" in p for p in problems), problems)

    def _fixture_problems(self, suffix: str, body: str) -> list[str]:
        """Audit with one extra launcher file holding `body`, bundled itself, as an entry point.

        The fixture lives in tools/ so its self-relative roots (`Path(__file__).parents[1]`,
        `$(dirname "$0")`) resolve exactly as the real launcher files' do.
        """
        import tempfile
        with tempfile.NamedTemporaryFile("w", dir=TOOLS, prefix=".mutant-", suffix=suffix, delete=False) as fh:
            fh.write(body)
        try:
            rel = Path(fh.name).relative_to(REPO).as_posix()
            resources = load_resources() + [(rel, LAUNCHER_PREFIX + rel)]
            problems, _ = audit(resources, entry_points=ENTRY_POINTS + (rel,))
            return problems
        finally:
            os.unlink(fh.name)

    def assertReported(self, problems: list[str], rel: str) -> None:
        self.assertTrue(any(p.startswith(rel + ":") for p in problems), problems)

    def test_new_tools_dir_reference_fails(self):
        self.assertReported(self._fixture_problems(".py", (
            'from pathlib import Path\nTOOLS_DIR = Path(__file__).resolve().parent\n'
            'X = TOOLS_DIR / "diagnostics/ns-load-ab"\n')), "SheepShaver/tools/diagnostics/ns-load-ab")

    def test_python_reference_forms_fail(self):
        prelude = ('import importlib, os\nfrom pathlib import Path\n'
                   'TOOLS_DIR = Path(__file__).resolve().parent\n')
        forms = {
            "import_module": 'importlib.import_module("gdbcli")\n',
            "str concatenation": 'X = str(TOOLS_DIR) + "/diagnostics/ns-load-ab"\n',
            "f-string": 'X = f"{TOOLS_DIR}/diagnostics/ns-load-ab"\n',
            "os.path.join": 'X = os.path.join(os.path.dirname(os.path.realpath(__file__)), "diagnostics/ns-load-ab")\n',
        }
        for name, line in forms.items():
            with self.subTest(form=name):
                want = "SheepShaver/tools/diagnostics/gdbcli.py" if "gdbcli" in line else "SheepShaver/tools/diagnostics/ns-load-ab"
                self.assertReported(self._fixture_problems(".py", prelude + line), want)

    def test_shell_reference_forms_fail(self):
        forms = {
            "aliased script dir": ('SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"\n'
                                   'H="$SCRIPT_DIR"\nbash "$H/diagnostics/ns-load-ab"\n'),
            "dirname $0": 'bash "$(dirname "$0")/diagnostics/ns-load-ab"\n',
            "${0%/*}": 'python3 "${0%/*}/diagnostics/ns-load-ab"\n',
            "dirname $BASH_SOURCE": '"$(dirname "$BASH_SOURCE")/diagnostics/ns-load-ab"\n',
            "root var from $0": 'D="$(dirname "$0")"\nexec "${D}/diagnostics/ns-load-ab"\n',
        }
        for name, body in forms.items():
            with self.subTest(form=name):
                self.assertReported(self._fixture_problems(".sh", "#!/bin/bash\n" + body),
                                    "SheepShaver/tools/diagnostics/ns-load-ab")

    def test_rust_scan_catches_unbundled_prod_scripts_and_skips_cfg_test_modules(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)
            (src / "main.rs").write_text(
                'fn prod() {\n'
                '    // "comment_only.py" and "SheepShaver/tools/comment-only"\n'
                '    let _a = "../../SheepShaver/tools/unbundled-helper";\n'
                '    let _b = "unbundled_script.py";\n'
                '}\n'
                '#[cfg(test)]\n'
                'fn test_only_helper() { let _ = "ignored_fn_script.py"; }\n'
                '#[cfg(test)]\n'
                'mod main_tests {\n'
                '    fn inside_main_tests() {\n'
                '        let _ = "test_main_only.py";\n'
                '        let _ = "../../SheepShaver/tools/test-main-tool";\n'
                '    }\n'
                '}\n'
                '#[cfg(test)]\n'
                '#[path = "extra_recovery_tests.rs"]\n'
                'mod extra_recovery_tests;\n'
                '#[cfg(test)]\n'
                'mod tests {\n'
                '    fn inside_tests() { let _ = "test_mod_only.py"; }\n'
                '}\n'
            )
            (src / "extra_recovery_tests.rs").write_text(
                'fn fixture() { let _ = "included_test_only.py"; }\n'
            )
            invoked = rust_invoked_launcher_files(src)
            self.assertEqual(invoked, {
                "SheepShaver/tools/unbundled-helper",
                "SheepShaver/tools/unbundled_script.py",
            })
            problems, _ = audit(
                load_resources(),
                entry_points=tuple(sorted(set(ENTRY_POINTS) | invoked)),
            )
            self.assertReported(problems, "SheepShaver/tools/unbundled-helper")
            self.assertReported(problems, "SheepShaver/tools/unbundled_script.py")

if __name__ == "__main__":
    unittest.main()
