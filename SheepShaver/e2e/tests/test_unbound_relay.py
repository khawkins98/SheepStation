"""#2316: an unbound relay is our own child; stop it with SIGTERM so its traps release the lease."""
from __future__ import annotations

import subprocess
import time

import run_newworld


def _relay(tmp_path, script: str) -> subprocess.Popen[str]:
    proc = subprocess.Popen(["bash", "-c", script], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    deadline = time.monotonic() + 5
    while not (tmp_path / "ready").exists() and time.monotonic() < deadline:
        time.sleep(0.02)
    return proc


def test_term_reaches_the_wrapper_trap_and_releases(tmp_path):
    # Mirrors ss-slot-boot.sh: `trap 'release_host_exclusive; exit 130' INT TERM`.
    proc = _relay(tmp_path, f"trap 'echo released > {tmp_path}/released; exit 130' TERM; "
                            f"touch {tmp_path}/ready; while :; do sleep 0.1; done")
    outcome = run_newworld.stop_unbound_relay(proc, None, timeout=5)
    assert outcome.startswith(f"terminated own unbound relay pid {proc.pid}")
    assert (tmp_path / "released").read_text().strip() == "released"
    assert proc.returncode == 130


def test_already_exited_relay_is_not_signalled(tmp_path):
    proc = subprocess.Popen(["bash", "-c", "exit 3"], stdout=subprocess.PIPE, text=True)
    proc.wait()
    assert run_newworld.stop_unbound_relay(proc, None) == "relay had already exited (rc=3)"
    proc.stdout.close()


def test_a_relay_that_ignores_term_is_reported_not_killed(tmp_path):
    proc = _relay(tmp_path, f"trap '' TERM; touch {tmp_path}/ready; while :; do sleep 0.1; done")
    try:
        outcome = run_newworld.stop_unbound_relay(proc, None, timeout=0.5)
        assert "still running after" in outcome
        assert proc.poll() is None          # deliberately no SIGKILL: it would skip the traps
    finally:
        proc.kill()
        proc.wait()
        proc.stdout.close()
