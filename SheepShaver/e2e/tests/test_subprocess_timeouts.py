"""Keep offline test subprocess.run calls bounded when a child stalls."""

import ast
import math
import subprocess
import sys
import time
from pathlib import Path

import pytest


def _is_bounded(call):
    # A literal lets the audit verify the deadline without executing test code.
    for keyword in call.keywords:
        if keyword.arg == "timeout":
            value = keyword.value
            return (
                isinstance(value, ast.Constant)
                and type(value.value) in (int, float)
                and 0 < value.value < math.inf
            )
    return False


def _audit_tree(root):
    count = 0
    unbounded = []
    for path in sorted(root.rglob("*.py")):
        relative = path.relative_to(root)
        nodes = list(ast.walk(ast.parse(path.read_bytes(), filename=str(relative))))
        modules = {"subprocess"}
        imported_runs = set()
        for node in nodes:
            if isinstance(node, ast.Import):
                modules.update(alias.asname or alias.name for alias in node.names
                               if alias.name == "subprocess")
            elif isinstance(node, ast.ImportFrom) and node.module == "subprocess":
                imported_runs.update(alias.asname or "run" for alias in node.names
                                     if alias.name in ("run", "*"))

        for node in nodes:
            if not isinstance(node, ast.Call):
                continue
            func = node.func
            if isinstance(func, ast.Attribute):
                base = func.value
                is_module = isinstance(base, ast.Name) and base.id in modules
                is_qualified = isinstance(base, ast.Attribute) and base.attr == "subprocess"
                is_run = func.attr == "run" and (is_module or is_qualified)
            else:
                is_run = isinstance(func, ast.Name) and func.id in imported_runs
            if is_run:
                count += 1
                if not _is_bounded(node):
                    unbounded.append(f"{relative}:{node.lineno}")
    return count, unbounded


def test_offline_subprocess_runs_have_finite_timeouts():
    count, unbounded = _audit_tree(Path(__file__).resolve().parent)
    assert count > 0, "timeout audit found no subprocess.run calls"
    assert not unbounded, (
        "subprocess.run needs a positive finite timeout in seconds:\n" + "\n".join(unbounded)
    )


def test_timeout_audit_detects_unbounded_calls_in_nested_sources(tmp_path):
    nested = tmp_path / "nested"
    nested.mkdir()
    (nested / "sample.py").write_text(
        "import subprocess as sp\n"
        "from subprocess import run as spawn\n"
        "sp.run(['tool'])\n"
        "spawn(['tool'], timeout=None)\n"
        "sp.run(['tool'], timeout=1e999)\n"
        "spawn(['tool'], timeout=0.5)\n"
        "runner.subprocess.run(['tool'])\n"
        "fixture.runner.subprocess.run(['tool'], timeout=30)\n",
        encoding="utf-8",
    )
    sample = Path("nested") / "sample.py"
    assert _audit_tree(tmp_path) == (6, [f"{sample}:{line}" for line in (3, 4, 5, 7)])


def test_sleeping_child_expires_promptly():
    start = time.monotonic()
    with pytest.raises(subprocess.TimeoutExpired) as expired:
        subprocess.run(
            [sys.executable, "-c", "import time; print('sleeping', flush=True); time.sleep(30)"],
            capture_output=True,
            timeout=1,
        )
    assert expired.value.stdout and expired.value.stdout.strip() == b"sleeping"
    assert time.monotonic() - start < 10
