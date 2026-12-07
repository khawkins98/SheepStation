"""Per-run artifact-dir isolation: the invariant that lets writable-volumes /
hle-disk / volume-rust-client gates run in PARALLEL across boot slots.

These gates used to rmtree() a single FIXED artifact dir (e.g.
/tmp/e2e-writable-volumes) at startup, which held both their HFS fixtures and the
per-run `system.dsk` clone. Two runs in two different slots therefore aimed at the
SAME directory: the second run's startup rmtree destroyed the first run's live
system.dsk mid-boot, so agents hand-serialized every gate on that one path. The
boot-slot system already isolates the emulator side (prefs, NVRAM, VNC port, RPC
socket, boot.log); the disk/fixture side was the last thing forcing serialization.

The fix routes each run to its OWN unique dir under a stable parent and cleans it
up afterwards. This test proves the mechanism WITHOUT a live boot: two concurrent
runs get disjoint dirs and independent disk clones (no cross-contamination), and
each run's cleanup reclaims its own multi-GB clone while leaving the other run and
the read-only golden untouched. It also proves the belt-and-suspenders age reaper
that sweeps clones leaked by a crash/kill (we just survived a 487 GB /tmp blowup).
"""
from __future__ import annotations

import os
import shutil
import tempfile
import threading
import time
from pathlib import Path

import pytest

from sse2e import disk


def test_allocate_gives_unique_dirs_under_stable_parent(tmp_path):
    parent = tmp_path / "e2e-gate"
    a = disk.allocate_artifact_dir(parent, "run")
    b = disk.allocate_artifact_dir(parent, "run")
    assert a != b
    assert a.is_dir() and b.is_dir()
    # Both live under the ONE stable parent, so evidence stays discoverable.
    assert a.parent == parent.resolve()
    assert b.parent == parent.resolve()


def test_concurrent_runs_get_independent_disks_no_cross_contamination(tmp_path):
    """The headline invariant: N runs at once, each writing to its own clone.

    Uses the writable-volumes gate's OWN clone_system_disk() helper, so the test
    exercises the exact code path the gate takes to make its per-run system.dsk,
    not a near-duplicate.
    """
    from run_writable_volumes import clone_system_disk

    parent = tmp_path / "e2e-gate"
    golden = tmp_path / "golden-system.dsk"
    golden.write_bytes(b"PRISTINE-GOLDEN" + b"\0" * 4096)
    golden_before = golden.read_bytes()

    n = 6
    barrier = threading.Barrier(n)
    results: dict[int, dict[str, object]] = {}
    errors: list[BaseException] = []

    def worker(i: int) -> None:
        try:
            barrier.wait()                         # allocate at the same instant
            run_dir = disk.allocate_artifact_dir(parent, "run")
            clone = clone_system_disk(golden, run_dir)
            payload = f"RUN-{i}-OWNS-THIS-DISK".encode()
            clone.write_bytes(payload)             # each run dirties ONLY its own copy
            time.sleep(0.01)
            results[i] = {"dir": run_dir, "clone": clone,
                          "readback": clone.read_bytes()}
        except BaseException as exc:               # noqa: BLE001 - surface in assert
            errors.append(exc)

    threads = [threading.Thread(target=worker, args=(i,)) for i in range(n)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()

    assert not errors, f"worker(s) raised: {errors}"
    dirs = {str(r["dir"]) for r in results.values()}
    assert len(dirs) == n, f"runs shared a directory: {sorted(dirs)}"
    # No run saw another run's bytes.
    for i, r in results.items():
        assert r["readback"] == f"RUN-{i}-OWNS-THIS-DISK".encode(), \
            f"run {i} disk was contaminated: {r['readback']!r}"
    # The read-only golden was never written by any run.
    assert golden.read_bytes() == golden_before


def test_cleanup_removes_only_its_own_run(tmp_path):
    parent = tmp_path / "e2e-gate"
    a = disk.allocate_artifact_dir(parent, "run")
    b = disk.allocate_artifact_dir(parent, "run")
    (a / "system.dsk").write_bytes(b"A-disk")
    (b / "system.dsk").write_bytes(b"B-disk")

    removed = disk.cleanup_artifact_dir(a, parent)
    assert removed is True
    assert not a.exists()
    # The sibling run is untouched — cleanup is strictly per-run.
    assert b.exists()
    assert (b / "system.dsk").read_bytes() == b"B-disk"


def test_cleanup_keep_preserves_evidence(tmp_path):
    parent = tmp_path / "e2e-gate"
    a = disk.allocate_artifact_dir(parent, "run")
    (a / "result.json").write_text("{}")
    removed = disk.cleanup_artifact_dir(a, parent, keep=True)
    assert removed is False
    assert a.exists()                              # a FAILED run keeps its evidence


def test_cleanup_refuses_paths_outside_parent(tmp_path):
    parent = tmp_path / "e2e-gate"
    parent.mkdir()
    outsider = tmp_path / "not-a-run"
    outsider.mkdir()
    (outsider / "precious.txt").write_text("do not delete me")
    with pytest.raises(ValueError):
        disk.cleanup_artifact_dir(outsider, parent)
    assert outsider.exists()                       # guard held
    # And it must never delete the shared parent itself.
    with pytest.raises(ValueError):
        disk.cleanup_artifact_dir(parent, parent)
    assert parent.exists()


def test_cleanup_refuses_unowned_child_inside_parent(tmp_path):
    parent = tmp_path / "e2e-gate"
    outsider = parent / "not-ours"
    outsider.mkdir(parents=True)
    (outsider / "precious.txt").write_text("do not delete me")
    with pytest.raises(ValueError):
        disk.cleanup_artifact_dir(outsider, parent)
    assert (outsider / "precious.txt").read_text() == "do not delete me"


def test_keep_artifacts_env_flag(monkeypatch):
    monkeypatch.delenv("NS_E2E_KEEP_ARTIFACTS", raising=False)
    assert disk.keep_artifacts_requested() is False
    for truthy in ("1", "true", "TRUE", "yes"):
        monkeypatch.setenv("NS_E2E_KEEP_ARTIFACTS", truthy)
        assert disk.keep_artifacts_requested() is True
    for falsy in ("0", "false", "no", ""):
        monkeypatch.setenv("NS_E2E_KEEP_ARTIFACTS", falsy)
        assert disk.keep_artifacts_requested() is False


def test_prune_reaps_orphaned_runs_older_than_window(tmp_path):
    """Belt-and-suspenders: a crash/kill leaks a run dir (and its multi-GB clone);
    the age reaper sweeps ones older than the window and keeps recent ones."""
    parent = tmp_path / "e2e-gate"
    old = disk.allocate_artifact_dir(parent, "run")
    (old / "system.dsk").write_bytes(b"leaked-by-a-crash")
    fresh = disk.allocate_artifact_dir(parent, "run")
    (fresh / "system.dsk").write_bytes(b"still-running")

    # Age `old` past the window by backdating its mtime three hours.
    three_hours_ago = time.time() - 3 * 3600
    os.utime(old, (three_hours_ago, three_hours_ago))

    pruned = disk.prune_orphan_artifact_dirs(parent, max_age_hours=2)
    assert pruned == 1
    assert not old.exists()
    assert fresh.exists()                          # a live/recent run is never touched


def test_prune_keeps_old_unowned_directories(tmp_path):
    parent = tmp_path / "e2e-gate"
    unowned = parent / "not-a-newsheep-run"
    unowned.mkdir(parents=True)
    (unowned / "precious.txt").write_text("do not delete me")
    three_hours_ago = time.time() - 3 * 3600
    os.utime(unowned, (three_hours_ago, three_hours_ago))

    assert disk.prune_orphan_artifact_dirs(parent, max_age_hours=2) == 0
    assert (unowned / "precious.txt").read_text() == "do not delete me"


def test_prune_is_a_noop_on_missing_parent(tmp_path):
    # Never created, or already cleaned — pruning must not raise.
    assert disk.prune_orphan_artifact_dirs(tmp_path / "nope", max_age_hours=1) == 0


def test_reset_pinned_dir_creates_nonexistent_and_claims_it(tmp_path):
    pinned = tmp_path / "sub" / "e2e-pinned"          # does not exist yet
    out = disk.reset_pinned_dir(pinned)
    assert out == pinned.resolve()
    assert out.is_dir()
    assert (out / disk.ARTIFACT_SENTINEL).is_file()   # claimed as ours


def test_reset_pinned_dir_wipes_an_empty_dir(tmp_path):
    pinned = tmp_path / "empty-pinned"
    pinned.mkdir()
    out = disk.reset_pinned_dir(pinned)               # empty -> allowed
    assert out.is_dir()
    assert (out / disk.ARTIFACT_SENTINEL).is_file()


def test_reset_pinned_dir_rewipes_a_sentinel_dir(tmp_path):
    # The legit CI flow: a prior run left our sentinel; a later run may wipe it.
    pinned = tmp_path / "e2e-pinned"
    pinned.mkdir()
    (pinned / disk.ARTIFACT_SENTINEL).write_text("ours")
    (pinned / "stale.dsk").write_bytes(b"old run")
    out = disk.reset_pinned_dir(pinned)
    assert out.is_dir()
    assert not (out / "stale.dsk").exists()           # prior contents cleared
    assert (out / disk.ARTIFACT_SENTINEL).is_file()   # sentinel re-established


def test_reset_pinned_dir_refuses_nonempty_dir_without_sentinel(tmp_path):
    # Stands in for ~/Documents, /Users/<other>, /Volumes/<vol>/* — a non-empty dir
    # we did not create is real data and must never be wiped.
    real = tmp_path / "someones-data"
    real.mkdir()
    (real / "important.txt").write_text("do not delete me")
    with pytest.raises(ValueError):
        disk.reset_pinned_dir(real)
    assert (real / "important.txt").read_text() == "do not delete me"   # intact


def test_reset_pinned_dir_refuses_real_home_descendant_with_data(tmp_path):
    # The exact ~/Documents vector, exercised SAFELY on a home-descendant we make
    # ourselves under ~/.cache (never the user's real ~/Documents). A bug here can
    # only touch this throwaway dir.
    base = Path.home() / ".cache"
    base.mkdir(parents=True, exist_ok=True)
    victim = Path(tempfile.mkdtemp(prefix="ns-e2e-guardtest-", dir=str(base)))
    try:
        (victim / "secret").write_text("real user data")
        with pytest.raises(ValueError):
            disk.reset_pinned_dir(victim)
        assert (victim / "secret").read_text() == "real user data"      # intact
    finally:
        shutil.rmtree(victim, ignore_errors=True)


def test_reset_pinned_dir_refuses_symlinked_sentinel(tmp_path):
    # A precious dir seeded with a SYMLINK named like our sentinel must NOT be
    # mistaken for ours: the check lstat's the marker, so a symlink never qualifies.
    real = tmp_path / "someones-data"
    real.mkdir()
    (real / "important.txt").write_text("do not delete me")
    decoy_target = tmp_path / "decoy-target"
    decoy_target.write_text("anything")
    (real / disk.ARTIFACT_SENTINEL).symlink_to(decoy_target)   # symlinked marker
    with pytest.raises(ValueError):
        disk.reset_pinned_dir(real)
    assert (real / "important.txt").read_text() == "do not delete me"   # intact


def test_reset_pinned_dir_refuses_roots_and_home(tmp_path):
    # Roots and $HOME itself are refused outright, contents notwithstanding.
    for bad in (Path("/"), Path.home(), Path(Path.cwd().anchor)):
        with pytest.raises(ValueError):
            disk.reset_pinned_dir(bad)
        assert bad.exists()                          # untouched


def test_reset_pinned_dir_refuses_wrong_case_home(tmp_path):
    # On the case-insensitive mac FS, an upper-cased spelling of $HOME must not
    # evade the root check. Refused whether resolve() canonicalises the case or not.
    home = Path.home()
    shouty = Path(str(home).upper())
    with pytest.raises(ValueError):
        disk.reset_pinned_dir(shouty)
    assert home.exists()
