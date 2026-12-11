"""Live boot admission agrees with the real lock wrappers (#62).

`sse2e.session._shared_boot_admission` gates the outcome-only live lanes
(`e2e-sheepssl-922`, `e2e-net-fetch-922`, app lanes, VM-on Photoshop). Before #62
it read a pre-#42 `token*/owner` layout that no wrapper writes, and its unit tests
fabricated that layout, so every real wrapper was refused while the tests passed.
These tests run the documented wrappers themselves (`ns-boot-lock.sh`,
`ns-host-lease`, `ns_flock.py run`) against a private flock root and call the
check in the wrapped child, so the wrappers and the check are measured together.

What this does not establish: that a guest boots. It boots nothing; the live
lane's own run is the evidence for that.
"""
from __future__ import annotations

import fcntl
import json
import os
import subprocess
import sys
import time
from pathlib import Path

import pytest

E2E = Path(__file__).resolve().parents[1]
TOOLS = E2E.parent / "tools"
sys.path.insert(0, str(TOOLS))
import ns_flock  # noqa: E402

# The child prints the check's verdict for both lane kinds: shared-only
# (VM-on) and allow_exclusive (app / SheepSSL / net-fetch).
PROBE = r"""
import json, sys
sys.path.insert(0, sys.argv[1])
from sse2e import session
out = {}
for allow in (False, True):
    try:
        out[str(allow)] = session._shared_boot_admission(allow_exclusive=allow)
    except session.BootAdmissionError as exc:
        out[str(allow)] = {"refused": str(exc)}
print("PROBE " + json.dumps(out))
"""


def _env(root: Path, *, admitted: str | None = None, alias: bool = False) -> dict[str, str]:
    env = {k: v for k, v in os.environ.items()
           if k not in ("NS_BOOT_ADMITTED", "NS_BOOT_FLOCK_ROOT", "NS_BOOT_SHARED_ROOT")}
    # A private legacy root keeps ns-boot-lock.sh off the host's /tmp/ns-boot-lock.
    env["NS_BOOT_LOCK_ROOT"] = str(root.parent / "no-legacy-boot-lock")
    env["NS_BOOT_SHARED_ROOT" if alias else "NS_BOOT_FLOCK_ROOT"] = str(root)
    env["NS_HOST_WAIT"] = "30"
    if admitted is not None:
        env["NS_BOOT_ADMITTED"] = admitted
    return env


def _probe(prefix: list[str], env: dict[str, str]) -> dict[str, dict]:
    proc = subprocess.run([*prefix, sys.executable, "-c", PROBE, str(E2E)],
                          env=env, capture_output=True, text=True, timeout=60)
    lines = [line for line in proc.stdout.splitlines() if line.startswith("PROBE ")]
    assert proc.returncode == 0 and len(lines) == 1, proc.stdout + proc.stderr
    return json.loads(lines[0][len("PROBE "):])


def _wrappers(root: Path) -> dict[str, tuple[list[str], str]]:
    flock = [sys.executable, str(TOOLS / "ns_flock.py"), "run", "--root", str(root)]
    return {
        # CONTRIBUTING "Host gate lock" / make's NS_E2E_ADMIT / timing runs / golden.
        "ns-boot-lock shared": (["bash", str(TOOLS / "ns-boot-lock.sh"), "shared",
                                 "--purpose", "t", "--"], "shared"),
        "ns-boot-lock exclusive --measurement": (
            ["bash", str(TOOLS / "ns-boot-lock.sh"), "exclusive", "--measurement",
             "--purpose", "t", "--"], "exclusive"),
        "ns-host-lease shared": ([str(TOOLS / "ns-host-lease"), "shared", "--purpose", "t", "--"],
                                 "shared"),
        "ns-host-lease exclusive": ([str(TOOLS / "ns-host-lease"), "exclusive",
                                     "--purpose", "t", "--"], "exclusive"),
        "ns_flock run exclusive --admit-env": (
            [*flock, "--mode", "exclusive", "--admit-env", "NS_BOOT_ADMITTED", "--"], "exclusive"),
        "ns_flock run exclusive --admit-env --legacy-boot-root": (
            [*flock, "--mode", "exclusive", "--admit-env", "NS_BOOT_ADMITTED",
             "--legacy-boot-root", str(root.parent / "legacy"), "--"], "exclusive"),
        # No marker: admission comes from the live holder alone, as in ns_flock's
        # own pass-through (#3696).
        "ns_flock run exclusive (no marker)": ([*flock, "--mode", "exclusive", "--"], "exclusive"),
        "ns_flock run shared (no marker)": ([*flock, "--mode", "shared", "--"], "shared"),
    }


WRAPPERS = list(_wrappers(Path("/unused")))


@pytest.mark.parametrize("name", WRAPPERS)
def test_documented_wrapper_admits_its_child(name, tmp_path):
    root = tmp_path / "boot-flock"
    prefix, mode = _wrappers(root)[name]
    verdict = _probe(prefix, _env(root))
    app = verdict["True"]
    assert app.get("mode") == mode, verdict
    holder = Path(app["token"])
    assert holder.parent == root / "holders" and holder.name == str(app["owner_pid"])
    if mode == "shared":
        assert verdict["False"] == app
    else:
        # Exclusive never satisfies a shared-only (VM-on) lane: unchanged refusal.
        assert "requires outer ns-boot-lock.sh admission" in verdict["False"]["refused"]
    # The holder is released with the wrapper; nothing of it stays live.
    assert ns_flock.live_ancestor_holders(root) == []


def test_shared_root_alias_matches_ns_boot_lock(tmp_path):
    # ns-boot-lock.sh honours NS_BOOT_SHARED_ROOT when NS_BOOT_FLOCK_ROOT is unset;
    # the check must resolve the same root or it looks in the wrong pool.
    root = tmp_path / "boot-flock"
    assert ns_flock.boot_flock_root({"NS_BOOT_SHARED_ROOT": str(root)}) == root
    assert ns_flock.boot_flock_root({}) == Path("/tmp/ns-boot-flock")
    verdict = _probe(_wrappers(root)["ns-boot-lock shared"][0], _env(root, alias=True))
    assert verdict["False"]["mode"] == "shared", verdict


@pytest.mark.parametrize("admitted", ["shared", "exclusive", None])
def test_forged_marker_without_lock_is_refused(admitted, tmp_path):
    root = tmp_path / "boot-flock"
    verdict = _probe([], _env(root, admitted=admitted))
    assert all("refused" in v for v in verdict.values()), verdict


def test_foreign_live_holder_is_refused(tmp_path):
    # A real holder that is NOT an ancestor (another session's boot) admits nobody else.
    root = tmp_path / "boot-flock"
    env = _env(root)
    other = subprocess.Popen(
        ["bash", str(TOOLS / "ns-boot-lock.sh"), "shared", "--purpose", "other", "--",
         sys.executable, "-c", "import time; time.sleep(60)"],
        env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        deadline = time.monotonic() + 20
        while not (root / "holders" / str(other.pid)).exists():
            assert other.poll() is None and time.monotonic() < deadline, "holder never published"
            time.sleep(0.05)
        verdict = _probe([], _env(root, admitted="shared"))
        assert "ancestor-owned shared" in verdict["False"]["refused"], verdict
    finally:
        other.terminate()
        other.wait(timeout=20)


def test_dead_ancestor_residue_is_refused_and_live_flock_admits(tmp_path):
    # Paired control on the same ancestor pid and record: only the kernel flock differs.
    # The probe's parent is this pytest process, so holders/<our pid> names an ancestor.
    root = tmp_path / "boot-flock"
    root_fd = ns_flock.open_trusted_root(root, create=True, shared_sticky=True)
    os.close(ns_flock.open_sub_dir(root_fd, "holders", create=True, shared_sticky=True))
    os.close(root_fd)
    holder = root / "holders" / str(os.getpid())
    holder.write_text(f"pid={os.getpid()}\nmode=shared\npurpose=residue\n")
    env = _env(root, admitted="shared")
    # Residue: an ancestor's record left behind (SIGKILL or PID reuse), no flock held.
    assert "ancestor-owned shared" in _probe([], env)["False"]["refused"]
    fd = os.open(holder, os.O_RDONLY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        live = _probe([], env)["False"]
        assert live["owner_pid"] == os.getpid() and live["purpose"] == "residue", live
    finally:
        os.close(fd)
    assert "ancestor-owned shared" in _probe([], env)["False"]["refused"]
    assert holder.exists(), "the check must never remove another holder's file"
