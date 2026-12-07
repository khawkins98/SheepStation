"""Controls for admission and reporting at the offline host lane boundary."""

import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


E2E = Path(__file__).resolve().parents[1]


@pytest.mark.parametrize("delegated", [False, True])
def test_host_lane_checks_measurement_at_fixture_lock_boundary(tmp_path, delegated):
    e2e = tmp_path / "e2e"
    e2e.mkdir()
    shutil.copyfile(E2E / "Makefile", e2e / "Makefile")
    tools = tmp_path / "tools"
    tools.mkdir()
    shutil.copy2(E2E.parent / "tools/ns-measurement-lease.sh", tools)
    (tmp_path / "Makefile").write_text("e2e/.venv/.installed:\n")
    executable = e2e / ".venv/bin/python"
    executable.parent.mkdir(parents=True)
    executable.write_text('#!/bin/sh\ntest "$NS_MEASUREMENT_LEASE_WAITED" = 1 && touch launched\n')
    executable.chmod(0o755)
    mutex = tmp_path / "mutex"
    # Publish a live lease between the outer check and the simulated lock's
    # child exec, with no scheduler-dependent sleep or shared state.
    mutex.write_text(f'#!/bin/sh\nprintf "measurement=1\\npid={os.getpid()}\\n" > "$NS_MEASUREMENT_LEASE"\n'
                     'exec "$@"\n')
    mutex.chmod(0o755)
    env = {**os.environ, "NS_MEASUREMENT_LEASE": str(tmp_path / "measurement"),
           "NS_BOOT_LOCK_ROOT": str(tmp_path / "boot"), "NS_GATES_IGNORE_MEASUREMENT": "0",
           "NS_MEASUREMENT_WAIT": "0", "NS_MEASUREMENT_LEASE_WAITED": str(int(delegated))}
    result = subprocess.run(["make", "test-host-integration", f"E2E_HOST_LOCK={mutex}"],
                            cwd=e2e, env=env, text=True, capture_output=True, timeout=15)
    assert (e2e / "launched").exists() == delegated
    if delegated:
        assert result.returncode == 0, result.stdout + result.stderr
    else:
        assert result.returncode != 0
        assert "E2E-HOST: UNMEASURED (measurement admission changed" in result.stdout


@pytest.mark.parametrize("terminal", [True, False])
@pytest.mark.parametrize("collection", [False, True])
def test_darwin_host_skip_reports_unmeasured_without_terminal(tmp_path, terminal, collection):
    # Execute the actual hooks and reports in isolated pytest. Override only
    # the platform view in the hook module so Linux exercises the Darwin rule.
    hooks = (E2E / "tests/conftest.py").read_text()
    (tmp_path / "conftest.py").write_text(
        hooks + '\nsys = SimpleNamespace(platform="darwin", stderr=sys.stderr)\n')
    if collection:
        source = "pytest.skip('native tool absent', allow_module_level=True)\n"
    else:
        source = ("@pytest.mark.host_integration\ndef test_prerequisite():\n"
                  "    pytest.skip('native tool absent')\n")
    (tmp_path / "test_prerequisite.py").write_text("import pytest\n\n" + source)
    env = {**os.environ, "PYTHONPATH": str(E2E), "PYTEST_ADDOPTS": ""}
    flags = [] if terminal else ["-p", "no:terminal"]
    result = subprocess.run([sys.executable, "-m", "pytest", "--e2e-lane=host", *flags],
                            cwd=tmp_path, env=env, text=True, capture_output=True, timeout=15)
    assert result.returncode == pytest.ExitCode.TESTS_FAILED, result.stdout + result.stderr
    assert "E2E-HOST: UNMEASURED (required host fixtures skipped)" in result.stderr
    assert "Traceback" not in result.stderr
