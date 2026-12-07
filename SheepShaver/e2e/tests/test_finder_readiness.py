"""Bounded scene readiness uses the real, immutable pixel oracle."""
import shutil
from argparse import Namespace
from pathlib import Path

import pytest
from PIL import Image

import run_newworld as lifecycle


class Clock:
    now = 0.0

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


class Guard:
    failure = None

    def verify(self):
        if self.failure:
            raise lifecycle.LifecycleLeaseError(self.failure)

    def action(self, callback):
        self.verify()
        value = callback()
        self.verify()
        return value


@pytest.fixture
def scene(tmp_path, monkeypatch):
    clock = Clock()
    monkeypatch.setattr(lifecycle.time, "monotonic", clock.monotonic)
    monkeypatch.setattr(lifecycle.time, "sleep", clock.sleep)
    good = lifecycle.HERE / "testdata/finder-presentation/canonical-finder.png"
    bad = tmp_path / "blank.png"
    Image.new("RGB", (640, 480)).save(bad)
    return clock, Guard(), good, bad


class Captures:
    def __init__(self, frames, after=lambda: None):
        self.frames = iter(frames)
        self.after = after

    def capture(self, path):
        shutil.copyfile(next(self.frames), path)
        self.after()


def test_delayed_scene_retains_every_attempt_and_selects_consecutive_pair(scene, tmp_path):
    clock, guard, good, bad = scene
    receipt = {}
    first, second = lifecycle.capture_finder_scene(
        Captures([bad, good, bad, good, good]), tmp_path, 8, guard, receipt)
    assert receipt["status"] == "PASS"
    assert len(receipt["attempts"]) == 5
    assert clock.now == 4
    assert first.read_bytes() == second.read_bytes() == good.read_bytes()
    assert all(Path(row["path"]).is_file() for row in receipt["attempts"])
    assert [row["presentation"]["ok"] for row in receipt["attempts"]] == [False, True, False, True, True]


def test_never_complete_scene_fails_existing_deadline(scene, tmp_path):
    clock, guard, good, bad = scene
    receipt = {}
    with pytest.raises(TimeoutError, match="boot deadline"):
        lifecycle.capture_finder_scene(Captures([bad] * 3), tmp_path, 3, guard, receipt)
    assert clock.now == 3
    assert receipt["status"] == "FAIL"
    assert len(receipt["attempts"]) == 3
    assert not (tmp_path / "01-finder.png").exists()


def test_late_capture_cannot_pass(scene, tmp_path):
    clock, guard, good, bad = scene
    receipt = {}
    with pytest.raises(TimeoutError):
        lifecycle.capture_finder_scene(
            Captures([good, good], lambda: clock.sleep(2)), tmp_path, 4, guard, receipt)
    assert receipt["attempts"][-1]["within_boot_deadline"] is False
    assert receipt["status"] == "FAIL"


@pytest.mark.parametrize("failure", ["lease rolled over", "emulator exited"])
def test_capture_identity_loss_is_not_a_pixel_verdict(scene, tmp_path, failure):
    clock, guard, good, bad = scene
    receipt = {"status": "INCONCLUSIVE"}
    with pytest.raises(lifecycle.LifecycleLeaseError, match=failure):
        lifecycle.capture_finder_scene(
            Captures([good], lambda: setattr(guard, "failure", failure)),
            tmp_path, 5, guard, receipt)
    assert receipt["status"] == "INCONCLUSIVE"
    assert receipt["attempts"] == []
    assert (tmp_path / "finder-readiness-001.png").exists()


def test_unstable_qualifying_pair_waits_for_a_new_pair(scene, tmp_path, monkeypatch):
    clock, guard, good, bad = scene
    distances = iter([13, 0])
    monkeypatch.setattr(lifecycle.newworld, "stable_frame_distance", lambda *_: next(distances))
    receipt = {}
    lifecycle.capture_finder_scene(Captures([good] * 3), tmp_path, 5, guard, receipt)
    assert len(receipt["attempts"]) == 3
    assert receipt["status"] == "PASS"


def test_child_preserves_scene_and_backend_qualification(tmp_path):
    args = Namespace(profile="newworld-e2e", boot_timeout=120, shutdown_timeout=90,
                     wait_finder_scene=True, qualify_finder_presentation=True,
                     skip_mouse_capture_rpc=True)
    command = lifecycle.child_run_command(args, "media.iso", tmp_path, [])
    for flag in ("--wait-finder-scene", "--qualify-finder-presentation", "--skip-mouse-capture-rpc"):
        assert command.count(flag) == 1


@pytest.mark.parametrize("flag", ["--wait-finder-scene", "--qualify-finder-presentation"])
@pytest.mark.parametrize("mode", ["timing", "observer"])
def test_scene_wait_is_not_performance_evidence(flag, mode, capsys):
    with pytest.raises(SystemExit) as exc:
        lifecycle.main([flag, "--measurement-kind", mode])
    assert exc.value.code == 2
    assert "functional-only" in capsys.readouterr().err


@pytest.mark.parametrize("timeout", ["nan", "inf", "0", "-1"])
def test_scene_wait_rejects_unbounded_or_empty_budget(timeout, capsys):
    with pytest.raises(SystemExit) as exc:
        lifecycle.main(["--wait-finder-scene", "--boot-timeout", timeout])
    assert exc.value.code == 2
    assert "finite positive" in capsys.readouterr().err
