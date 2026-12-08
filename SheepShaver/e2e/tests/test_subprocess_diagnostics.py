import os
import subprocess
import sys

import pytest

import subprocess_diagnostics as diagnostics


@pytest.mark.parametrize("returncode", [0, 3])
def test_diagnostics_preserve_output_and_exit_status(tmp_path, returncode):
    result = diagnostics.run_with_timeout_diagnostics(
        [sys.executable, "-c", "import sys; print('out'); print('err', file=sys.stderr); "
         f"sys.exit({returncode})"],
        cwd=tmp_path, env=os.environ, timeout=5, artifacts=tmp_path,
    )
    assert (result.returncode, result.stdout, result.stderr) == (returncode, "out\n", "err\n")
    assert not (tmp_path / "admission-processes.txt").exists()


def test_inherited_trace_fd_keeps_a_bounded_tail(tmp_path, monkeypatch):
    # Exercise inherited-FD transport even on Darwin, whose Bash cannot route xtrace.
    monkeypatch.setattr(diagnostics.sys, "platform", "linux")
    result = diagnostics.run_with_timeout_diagnostics(
        [sys.executable, "-c", "import os; fd=int(os.environ['BASH_XTRACEFD']); "
         "os.write(fd, b'x' * 65536 + b'trace-end'); print('out')"],
        cwd=tmp_path, env=os.environ, timeout=5, artifacts=tmp_path,
    )
    assert (result.stdout, result.stderr) == ("out\n", "")
    trace = (tmp_path / "admission-shell.trace").read_bytes()
    assert len(trace) == diagnostics.TAIL_BYTES
    assert trace.endswith(b"trace-end")


@pytest.mark.skipif(sys.platform != "linux", reason="CI Bash supports BASH_XTRACEFD")
def test_shell_trace_is_separate_from_stderr(tmp_path):
    result = diagnostics.run_with_timeout_diagnostics(
        ["/bin/bash", "-c", "echo out; echo err >&2; exit 3"],
        cwd=tmp_path, env=os.environ, timeout=5, artifacts=tmp_path,
    )
    assert (result.returncode, result.stdout, result.stderr) == (3, "out\n", "err\n")
    trace = (tmp_path / "admission-shell.trace").read_text()
    assert "echo out" in trace and "echo err" in trace and "pid=" in trace


def test_timeout_keeps_original_exception_and_partial_output(tmp_path, monkeypatch):
    observed = []
    real_communicate = subprocess.Popen.communicate

    def communicate(child, *args, **kwargs):
        try:
            return real_communicate(child, *args, **kwargs)
        except subprocess.TimeoutExpired as error:
            observed.append(error)
            raise

    monkeypatch.setattr(subprocess.Popen, "communicate", communicate)
    monkeypatch.setattr(diagnostics, "_process_tree", lambda pid: f"owned pid={pid}\n")
    with pytest.raises(subprocess.TimeoutExpired) as expired:
        diagnostics.run_with_timeout_diagnostics(
            [sys.executable, "-c", "import time; print('ready', flush=True); time.sleep(30)"],
            cwd=tmp_path, env=os.environ, timeout=0.5, artifacts=tmp_path,
        )
    assert expired.value is observed[0]
    assert expired.value.timeout == 0.5
    # Startup can itself consume the deadline on a loaded runner; preserve whichever
    # partial output the real communicate call observed instead of assuming readiness.
    assert expired.value.stdout in (None, b"ready\n")
    assert "owned pid=" in "\n".join(expired.value.__notes__)
    assert (tmp_path / "admission-processes.txt").read_text().startswith("owned pid=")


def test_failed_diagnostic_does_not_replace_timeout(tmp_path, monkeypatch):
    def fail(pid):
        raise OSError("fixture census failure")

    monkeypatch.setattr(diagnostics, "_process_tree", fail)
    with pytest.raises(subprocess.TimeoutExpired) as expired:
        diagnostics.run_with_timeout_diagnostics(
            [sys.executable, "-c", "import time; time.sleep(30)"],
            cwd=tmp_path, env=os.environ, timeout=0.1, artifacts=tmp_path,
        )
    assert "fixture census failure" in "\n".join(expired.value.__notes__)


def test_process_census_has_its_own_finite_deadline(monkeypatch):
    def run(command, **kwargs):
        assert kwargs["timeout"] == 2
        raise subprocess.TimeoutExpired(command, 2)

    monkeypatch.setattr(subprocess, "run", run)
    assert diagnostics._process_tree(123) == "process census unavailable: TimeoutExpired\n"


def test_process_tree_excludes_unrelated_processes(monkeypatch):
    census = "1 0 Ss 10 init\n10 1 S 2 parent\n20 10 S 1 child\n30 20 S 1 helper\n99 1 S 1 other\n"
    monkeypatch.setattr(subprocess, "run", lambda *a, **k: subprocess.CompletedProcess(a, 0, census))
    tree = diagnostics._process_tree(20)
    assert "parent" in tree and "child" in tree and "helper" in tree and "init" in tree
    assert "other" not in tree
