#!/usr/bin/env python3
"""Regression controls for the scored JIT harness run-root allocator."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import uuid


HERE = Path(__file__).resolve().parent
RUNNER = HERE / "run.sh"


def allocate(parent: Path) -> Path:
    env = os.environ.copy()
    env["TMPDIR"] = str(parent)
    result = subprocess.run(
        ["bash", str(RUNNER), "--allocate-run-dir-only"],
        env=env,
        check=True,
        capture_output=True,
        text=True, timeout=120,
    )
    lines = result.stdout.splitlines()
    assert len(lines) == 1, result.stdout
    return Path(lines[0])


def same_pid_retained_root(runner: Path) -> tuple[Path, Path]:
    """Precreate the old $$ root, then exec the actual runner with that PID."""
    for _ in range(10):
        marker = f"retained-{uuid.uuid4().hex}"
        command = (
            'stale="/tmp/ss-jit-test-$$"; '
            'if ! mkdir "$stale"; then exit 75; fi; '
            f'touch "$stale/{marker}"; '
            'exec bash "$1" --allocate-run-dir-only'
        )
        result = subprocess.run(
            ["bash", "-c", command, "same-pid-control", str(runner)],
            capture_output=True,
            text=True, timeout=120,
        )
        if result.returncode == 75:
            # That PID belongs to retained evidence. We never wrote inside it.
            continue
        result.check_returncode()
        allocated = Path(result.stdout.strip())
        marker_path = next(Path("/tmp").glob(f"ss-jit-test-*/{marker}"), None)
        assert marker_path is not None
        stale = marker_path.parent
        assert list(stale.iterdir()) == [marker_path], stale
        return allocated, stale
    raise AssertionError("could not obtain an unowned same-PID test root")


def remove_owned_stale(path: Path) -> None:
    children = list(path.iterdir())
    assert len(children) == 1 and children[0].name.startswith("retained-"), path
    shutil.rmtree(path)


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="ss-jit-root-test.") as tmp:
        parent = Path(tmp)

        # Production control: two allocations are distinct even while the first
        # remains populated.  Neither invocation can append to retained evidence.
        first = allocate(parent)
        (first / "batch-interp-retained").mkdir()
        second = allocate(parent)
        assert first != second
        assert first.parent == parent and second.parent == parent
        assert first.name.startswith("ss-jit-test.")
        assert second.name.startswith("ss-jit-test.")
        assert not any(second.iterdir())
        shutil.rmtree(first)
        shutil.rmtree(second)

        # Strong collision control: the wrapper creates the exact former
        # /tmp/ss-jit-test-$$ path and then execs run.sh without changing PID.
        # The production allocator must return a different, empty directory.
        allocated, stale = same_pid_retained_root(RUNNER)
        try:
            assert allocated != stale
            assert not any(allocated.iterdir())
        finally:
            shutil.rmtree(allocated)
            remove_owned_stale(stale)

        # Compile a script mutation that restores the old allocation itself.
        # Under the identical same-PID setup it selects the populated stale root,
        # proving the preceding assertion detects the production regression.
        mutant_tree = parent / "mutant"
        mutant_harness = mutant_tree / "jit-test"
        (mutant_tree / "src/Unix").mkdir(parents=True)
        mutant_harness.mkdir()
        mutant = mutant_harness / "run.sh"
        source = RUNNER.read_text()
        old = ('RUN_ROOT_PARENT="${TMPDIR:-/tmp}"\n'
               'RUN_DIR="$(mktemp -d "${RUN_ROOT_PARENT%/}/ss-jit-test.XXXXXX")"')
        assert source.count(old) == 1
        mutant.write_text(source.replace(old, 'RUN_DIR="/tmp/ss-jit-test-$$"'))
        mutated, stale = same_pid_retained_root(mutant)
        try:
            assert mutated == stale
            assert any(mutated.iterdir())
        finally:
            remove_owned_stale(stale)

    print("JIT-RUN-ROOT same_pid_old_collision=1 atomic_distinct=1 mutant_killed=1 PASS")


if __name__ == "__main__":
    main()
