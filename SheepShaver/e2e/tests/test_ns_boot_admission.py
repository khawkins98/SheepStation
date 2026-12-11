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
import run_net_fetch_922 as lane
out = {}
checks = {"False": lambda: session._shared_boot_admission(allow_exclusive=False),
          "True": lambda: session._shared_boot_admission(allow_exclusive=True),
          # The helper e2e-sheepssl-922, e2e-net-fetch-922 and e2e-printer-922 call.
          "lane": lane._shared_boot_admission}
for key, check in checks.items():
    try:
        out[key] = check()
    except session.BootAdmissionError as exc:
        out[key] = {"refused": str(exc)}
print("PROBE " + json.dumps(out))
"""


ROOT_VARS = ("NS_BOOT_FLOCK_ROOT", "NS_BOOT_SHARED_ROOT", "NS_HOST_EXCLUSIVE_ROOT")


def _env(root: Path, *, admitted: str | None = None,
         roots: dict[str, Path] | None = None) -> dict[str, str]:
    env = {k: v for k, v in os.environ.items() if k not in ("NS_BOOT_ADMITTED", *ROOT_VARS)}
    # A private legacy root keeps ns-boot-lock.sh off the host's /tmp/ns-boot-lock.
    env["NS_BOOT_LOCK_ROOT"] = str(root.parent / "no-legacy-boot-lock")
    for key, value in (roots or {"NS_BOOT_FLOCK_ROOT": root}).items():
        env[key] = str(value)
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


def _live_holder_names(root: Path) -> list[str]:
    """holders/<pid> entries that are kernel-flocked right now, by any process."""
    holders = root / "holders"
    if not holders.is_dir():
        return []
    fd = os.open(holders, os.O_RDONLY)
    try:
        return [n for n in os.listdir(holders) if ns_flock.holder_entry_live(fd, n) is not None]
    finally:
        os.close(fd)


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
    # The lane helper (SheepSSL, net-fetch, printer) admits every wrapper, including
    # an exclusive holder with no marker.
    assert verdict["lane"] == app, verdict
    if mode == "shared":
        assert verdict["False"] == app
    else:
        # Exclusive never satisfies a shared-only (VM-on) lane: unchanged refusal.
        assert "requires outer ns-boot-lock.sh admission" in verdict["False"]["refused"]
    # The admission above required that holder to be flocked while the child ran;
    # once the wrapper exits no holder in the pool, from any process, stays live.
    assert _live_holder_names(root) == []


ROOT_COMBOS = [
    ("NS_BOOT_FLOCK_ROOT",),
    ("NS_BOOT_SHARED_ROOT",),
    ("NS_HOST_EXCLUSIVE_ROOT",),
    ("NS_BOOT_SHARED_ROOT", "NS_HOST_EXCLUSIVE_ROOT"),
    ROOT_VARS,
]


@pytest.mark.parametrize("names", ROOT_COMBOS, ids=["+".join(c) for c in ROOT_COMBOS])
def test_root_chain_matches_ns_boot_lock(names, tmp_path):
    # Each variable gets a DIFFERENT directory, so the pool ns-boot-lock.sh writes
    # to and the pool the check reads must be picked by the same precedence.
    roots = {name: tmp_path / name.lower() for name in names}
    expected = ns_flock.boot_flock_root({k: str(v) for k, v in roots.items()})
    assert expected == roots[next(v for v in ROOT_VARS if v in roots)]
    verdict = _probe(_wrappers(expected)["ns-boot-lock shared"][0],
                     _env(tmp_path / "unused", roots=roots))
    assert Path(verdict["False"]["token"]).parent == expected / "holders", verdict
    assert ns_flock.boot_flock_root({}) == Path("/tmp/ns-boot-flock")


def test_marker_mode_must_match_the_holder(tmp_path):
    # An ancestor holds SHARED but the marker claims exclusive: refused, so no lane
    # records a false exclusive admission in its result.json.
    root = tmp_path / "boot-flock"
    shared = _wrappers(root)["ns-boot-lock shared"][0]
    verdict = _probe([*shared, "env", "NS_BOOT_ADMITTED=exclusive"], _env(root))
    assert "ancestor-owned exclusive" in verdict["True"]["refused"], verdict
    assert "ancestor-owned exclusive" in verdict["lane"]["refused"], verdict
    assert "requires outer ns-boot-lock.sh admission" in verdict["False"]["refused"]


def test_planted_pid1_holder_admits_nobody(tmp_path):
    # launchd (pid 1) is every process's ancestor; a flocked holders/1 must not count.
    root = tmp_path / "boot-flock"
    root_fd = ns_flock.open_trusted_root(root, create=True, shared_sticky=True)
    os.close(ns_flock.open_sub_dir(root_fd, "holders", create=True, shared_sticky=True))
    os.close(root_fd)
    planted = root / "holders" / "1"
    planted.write_text("pid=1\nmode=exclusive\npurpose=planted\n")
    fd = os.open(planted, os.O_RDONLY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        assert _live_holder_names(root) == ["1"]
        assert ns_flock.live_ancestor_holders(root) == []
        assert ns_flock._ancestor_holder_mode(root) is None
        verdict = _probe([], _env(root))
        assert all("refused" in v for v in verdict.values()), verdict
    finally:
        os.close(fd)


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
