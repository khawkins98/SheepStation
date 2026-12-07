"""The offline e2e suite refuses real guest launches (sse2e/offline_guard.py)."""
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

import pytest

from sse2e import offline_guard
from sse2e.makefile_text import read_makefile_text

E2E = Path(__file__).resolve().parents[1]
SHEEPSHAVER = E2E.parent
TOOLS = SHEEPSHAVER / "tools"


def _stub(tmp_path: Path, name: str) -> Path:
    path = tmp_path / name
    path.write_text("#!/bin/sh\necho stub-ran\n")
    path.chmod(0o755)
    return path


def test_the_suite_runs_with_the_guard_armed():
    assert os.environ.get(offline_guard.ENV) == "1"
    assert offline_guard.installed()


@pytest.mark.parametrize("argv", [
    [str(TOOLS / "ss-slot-boot.sh"), "--timeout", "0"],
    ["bash", str(TOOLS / "ss-slot-boot.sh"), "--profile", "heavy-finder"],
    [str(TOOLS / "ss-reap.sh"), "--all"],
    [sys.executable, str(TOOLS / "sheep"), "boot"],
    [str(TOOLS / "sheep"), "reap"],
    ["make", "-C", str(SHEEPSHAVER), "e2e"],
    ["make", "e2e-newworld-photoshop"],
])
def test_real_launches_are_refused_before_spawning(argv):
    with pytest.raises(offline_guard.OfflineLaunchRefused, match=offline_guard.REFUSAL_PREFIX):
        subprocess.run(argv, capture_output=True, timeout=5)


def test_a_real_emulator_binary_is_refused(tmp_path):
    # Real path outside a temp dir (the repo), even when the build has not produced it yet
    # the guard must not depend on that: a nonexistent program cannot run, so it is allowed.
    real = SHEEPSHAVER / "src" / "Unix" / "SheepShaver"
    reason = offline_guard.real_launch_reason([str(real)])
    if real.exists():
        assert reason and "SheepShaver" in reason
    else:
        assert reason is None
    fake_repo_binary = tmp_path.parent / "not-temp-check"
    assert offline_guard._is_stub(str(fake_repo_binary), None, None)  # nonexistent: harmless


def test_shell_strings_are_scanned():
    slot_boot = shlex.quote(str(TOOLS / "ss-slot-boot.sh"))
    with pytest.raises(offline_guard.OfflineLaunchRefused):
        subprocess.run(f"cd /tmp && {slot_boot} --timeout 0", shell=True,
                       capture_output=True, timeout=5)


def test_stubs_and_ordinary_tools_still_run(tmp_path):
    for name in ("SheepShaver", "silicon-sheep", "ss-slot-boot.sh", "sheep"):
        stub = _stub(tmp_path, name)
        out = subprocess.run([str(stub), "boot"], capture_output=True, text=True, timeout=5)
        assert out.stdout.strip() == "stub-ran"
    assert subprocess.run(["git", "--version"], capture_output=True, timeout=5).returncode == 0
    assert offline_guard.real_launch_reason([str(TOOLS / "sheep"), "doctor"]) is None
    assert offline_guard.real_launch_reason(["make", "e2e-test"]) is None


def test_real_slot_wrapper_with_a_stub_binary_is_allowed(tmp_path):
    # The slot-protocol tests drive the production wrapper with a private stub emulator.
    stub = _stub(tmp_path, "SheepShaver")
    wrapper = str(TOOLS / "ss-slot-boot.sh")
    assert offline_guard.real_launch_reason([wrapper, "--binary", str(stub)]) is None
    assert offline_guard.real_launch_reason([wrapper, f"--binary={stub}"]) is None
    assert offline_guard.real_launch_reason(
        [wrapper], env={"NS_SLOT_BINARY": str(stub), "PATH": os.environ["PATH"]}) is None
    assert offline_guard.real_launch_reason([wrapper]) is not None
    # Non-launching render modes of the real wrapper.
    assert offline_guard.real_launch_reason([wrapper, "--print-resolved", "--profile", "x"]) is None
    assert offline_guard.real_launch_reason([wrapper, "--dry-run=/tmp/x", "--profile", "x"]) is None


def test_a_re_executed_runner_child_inherits_the_guard(tmp_path):
    # The incident class: a child process sheds the parent's monkeypatches. The child imports
    # sse2e with NS_E2E_OFFLINE=1 inherited, so its own spawn is refused in the child.
    code = ("import subprocess, sse2e\n"
            f"subprocess.run([{str(TOOLS / 'ss-slot-boot.sh')!r}, '--timeout', '0'])\n")
    out = subprocess.run([sys.executable, "-c", code], cwd=E2E, capture_output=True,
                         text=True, timeout=30)
    assert out.returncode != 0
    assert offline_guard.REFUSAL_PREFIX in out.stderr


def test_the_guard_is_inert_without_the_switch(monkeypatch):
    # A harmless argv that merely names a real slot tool: refused while armed...
    reap = shlex.quote(str(TOOLS / "ss-reap.sh"))
    argv = ["bash", "-c", f"exit 0; {reap} --all"]
    with pytest.raises(offline_guard.OfflineLaunchRefused):
        subprocess.run(argv, timeout=10)
    monkeypatch.delenv(offline_guard.ENV)
    # ...and not checked once the switch is off (live lanes never set it).
    assert subprocess.run(argv, timeout=10).returncode == 0
    offline_guard.refuse_if_offline([str(TOOLS / "ss-slot-boot.sh")])  # no raise


def test_no_live_make_target_sets_the_offline_switch():
    makefile = read_makefile_text(SHEEPSHAVER / "Makefile")
    assert offline_guard.ENV not in makefile
    for workflow in (SHEEPSHAVER.parent / ".github" / "workflows").glob("*.yml"):
        assert offline_guard.ENV not in workflow.read_text(), workflow.name
    # Only the unit-test conftest arms it.
    setters = [p for p in E2E.rglob("*.py")
               if ".venv" not in p.parts
               and p.name not in ("offline_guard.py", "test_offline_guard.py", "__init__.py")
               and re.search(r"NS_E2E_OFFLINE|offline_guard\.ENV", p.read_text(errors="replace"))]
    assert setters == [E2E / "tests" / "conftest.py"]


@pytest.fixture
def built_tree(tmp_path, monkeypatch):
    """A built-tree-like fixture: a real executable named SheepShaver that the guard treats
    as NOT a stub (no temp roots). CI checkouts are unbuilt, so without this the #2777
    regression (refusing `otool -L <built SheepShaver>`) only showed in built trees."""
    unix = tmp_path / "src" / "Unix"
    unix.mkdir(parents=True)
    binary = unix / "SheepShaver"
    binary.write_text("#!/bin/sh\necho REAL-GUEST-STARTED\n")
    binary.chmod(0o755)
    monkeypatch.setattr(offline_guard, "_temp_roots", lambda: [])
    return binary


def test_inspecting_a_real_binary_is_not_a_launch(built_tree):
    quoted = shlex.quote(str(built_tree))
    for argv in (["otool", "-L", str(built_tree)], ["file", str(built_tree)],
                 ["codesign", "-dv", str(built_tree)], ["shasum", "-a", "256", str(built_tree)],
                 ["nm", str(built_tree)], ["strings", str(built_tree)],
                 ["lipo", "-info", str(built_tree)], ["git", "log", "--", str(built_tree)],
                 [sys.executable, "-c", "pass", str(built_tree)],
                 ["bash", "-c", f"shasum {quoted} && otool -L {quoted}"]):
        assert offline_guard.real_launch_reason(argv) is None, argv


def test_executing_a_real_binary_is_refused_however_it_is_wrapped(built_tree):
    quoted = shlex.quote(str(built_tree))
    for argv in ([str(built_tree)], [str(built_tree), "--help"],
                 ["env", "A=1", str(built_tree)], ["nohup", str(built_tree)],
                 ["caffeinate", "-i", str(built_tree)], ["timeout", "5", str(built_tree)],
                 ["bash", "-c", f"cd /tmp && {quoted}"],
                 ["bash", "-c", f"echo hi | {quoted}"],
                 ["bash", str(TOOLS / "ns-boot-lock.sh"), "shared", "--", str(built_tree)]):
        assert offline_guard.real_launch_reason(argv), argv
    assert offline_guard.real_launch_reason(f"exec {quoted}", shell=True)
    assert offline_guard.real_launch_reason(["x"], executable=str(built_tree))


def test_readiness_link_check_runs_against_a_built_binary(built_tree):
    # The exact producer that failed in built trees: sheeplib.readiness.check_dylibs runs
    # `otool -L <binary>`. On Linux CI otool is absent and it reports a WARN; either way the
    # guard must not refuse it, which is what this pins on every runner.
    if str(TOOLS) not in sys.path:
        sys.path.insert(0, str(TOOLS))
    from sheeplib import readiness
    checks = readiness.check_dylibs(built_tree)
    assert checks and all(offline_guard.REFUSAL_PREFIX not in c.detail for c in checks)


def test_checkout_under_temp_is_not_a_stub(tmp_path):
    # This is a pure classifier test: never execute either named file.
    root = tmp_path / "checkout"
    (root / ".git").mkdir(parents=True)
    (root / "SheepShaver/src").mkdir(parents=True)
    tools = root / "SheepShaver/tools"
    tools.mkdir(parents=True)
    (root / "SheepShaver/src/rsrc_patches.cpp").touch()
    (tools / "sheep").touch()
    wrapper = tools / "ss-reap.sh"
    wrapper.touch()
    assert not offline_guard._is_stub(str(wrapper), None, None)
    assert offline_guard.real_launch_reason([str(wrapper), "--all"])
    stub = tmp_path / "ss-reap.sh"
    stub.touch()
    assert offline_guard._is_stub(str(stub), None, None)


def test_spaced_checkout_and_binary_shell_strings_are_scanned(tmp_path):
    root = tmp_path / "Application Support" / "checkout"
    (root / ".git").mkdir(parents=True)
    unix = root / "SheepShaver" / "src" / "Unix"
    unix.mkdir(parents=True)
    tools = root / "SheepShaver" / "tools"
    tools.mkdir(parents=True)
    (root / "SheepShaver" / "src" / "rsrc_patches.cpp").touch()
    (tools / "sheep").touch()
    slot_boot = tools / "ss-slot-boot.sh"
    slot_boot.touch()
    binary = unix / "SheepShaver"
    binary.write_text("#!/bin/sh\necho REAL-GUEST-STARTED\n")
    binary.chmod(0o755)

    quoted_boot = shlex.quote(str(slot_boot))
    quoted_bin = shlex.quote(str(binary))
    assert offline_guard.real_launch_reason(
        f"cd /tmp && {quoted_boot} --timeout 0", shell=True)
    assert offline_guard.real_launch_reason(
        ["bash", "-c", f"exit 0; {quoted_boot} --timeout 0"])
    assert offline_guard.real_launch_reason(f"exec {quoted_bin}", shell=True)
    assert offline_guard.real_launch_reason(
        ["bash", "-c", f"shasum {quoted_bin} && otool -L {quoted_bin}"]) is None
