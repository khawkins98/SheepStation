"""Real ordinary-TCP regression for the production VNC batch helper (no guest)."""
from pathlib import Path
import os
import shlex
import shutil
import subprocess

import pytest


@pytest.mark.host_integration
def test_production_vnc_scheduler_real_library(tmp_path):
    if not shutil.which("pkg-config") or not shutil.which("c++"):
        pytest.skip("UNMEASURED: VNC scheduler fixture needs pkg-config and c++")
    flags = subprocess.run(
        ["pkg-config", "--cflags", "--libs", "libvncserver"],
        capture_output=True, text=True, timeout=30)
    if flags.returncode:
        pytest.skip("UNMEASURED: real LibVNCServer development library absent")
    repo = Path(__file__).resolve().parents[3]
    if os.environ.get("NS_MEASUREMENT_LEASE_WAITED") != "1":
        subprocess.run([str(repo / "SheepShaver/tools/ns-measurement-lease.sh"), "wait"],
                       check=True, timeout=7200)
    binary = tmp_path / "vnc_scheduler_fixture"
    source = Path(__file__).with_name("vnc_scheduler_fixture.cpp")
    command = ["c++", "-std=c++11", "-Wall", "-Wextra", "-pthread", str(source),
               "-o", str(binary), *shlex.split(flags.stdout)]
    if os.uname().sysname != "Darwin":
        command.append("-ldl")
    subprocess.run(command, check=True, capture_output=True, text=True, timeout=120)
    result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=90)
    print(result.stdout)
    assert result.returncode == 0, result.stdout + result.stderr
    assert "PASS VNC scheduler real-library regression" in result.stdout
