"""Offline unit tests for sse2e/waits.py (deadlines, refusals, region settle, & RESTORE)."""
from __future__ import annotations

import json
import urllib.error
from pathlib import Path

import pytest
from PIL import Image, ImageDraw

from sse2e import guards, uidump, waits


class _FakeClock:
    def __init__(self, start: float = 0.0) -> None:
        self.now = start

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += max(0.0, seconds)


class _FakeLeaseError(RuntimeError):
    """Duck-typed LifecycleLeaseError stand-in."""


def _idle_snapshot(title: str = "Desktop") -> uidump.Snapshot:
    return uidump.Snapshot({
        "backend": "A",
        "modalActive": False,
        "frontWindowIsDialogRecord": False,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "title": title,
            "windowClass": "document",
            "isDialog": False,
            "active": True,
            "visible": True,
            "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "items": [],
        }],
    })


def _modal_snapshot() -> uidump.Snapshot:
    return uidump.Snapshot({
        "backend": "A",
        "modalActive": True,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "title": "Alert",
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "contentBounds": {"left": 100, "top": 100, "right": 400, "bottom": 220},
            "structBounds": {"left": 100, "top": 100, "right": 400, "bottom": 220},
            "items": [
                {"index": 1, "type": "staticText", "text": "Unexpected error",
                 "rect": {"left": 120, "top": 120, "right": 380, "bottom": 150}},
                {"index": 2, "type": "button", "text": "OK", "enabled": True, "actionable": True,
                 "rect": {"left": 300, "top": 175, "right": 370, "bottom": 200}},
            ],
        }],
    })


# ---- Outer deadline & transient retry invariants --------------------------

def test_wait_until_retries_transient_timeout_without_resetting_deadline(tmp_path):
    clock = _FakeClock()
    seen_remaining: list[float] = []

    def probe(remaining: float):
        seen_remaining.append(remaining)
        clock.now += 1.0
        if len(seen_remaining) < 3:
            raise TimeoutError("transient miss")
        return "ready"

    result = waits.wait_until(
        probe,
        step="open_window",
        timeout=5.0,
        poll=0.5,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert result == "ready"
    # Outer deadline budget shrinks monotonically across transient retries (never resets).
    assert seen_remaining == [5.0, 3.5, 2.0]
    assert not (tmp_path / "failure-bundles").exists()

    # If transient errors consume the outer budget, the next poll stops at deadline.
    clock2 = _FakeClock()
    calls2 = 0

    def always_transient(remaining: float):
        nonlocal calls2
        calls2 += 1
        clock2.now += 2.0
        raise TimeoutError(f"rem={remaining}")

    with pytest.raises(waits.WaitTimeoutError) as caught:
        waits.wait_until(
            always_transient,
            step="outer_budget_exhausted",
            timeout=5.0,
            poll=0.5,
            artifacts_dir=tmp_path,
            clock=clock2,
            sleep=clock2.sleep,
        )
    assert calls2 == 2
    assert caught.value.bundle is not None


def test_wait_for_region_settle_with_rms_threshold_and_session_duck_typing(tmp_path):
    clock = _FakeClock()
    idx = 0

    def capture_img() -> Image.Image:
        nonlocal idx
        idx += 1
        # Frame 1 -> 2 differs a lot; Frame 2 -> 3 differs by <= 2 per channel (within rms_threshold=3.0).
        val = 10 if idx == 1 else (100 if idx == 2 else 101)
        return Image.new("RGB", (40, 40), (val, val, val))

    class FakeSession:
        def __init__(self) -> None:
            self.verified = 0

        def verify_lease(self) -> None:
            self.verified += 1

        def is_running(self) -> bool:
            return True

    sess = FakeSession()
    res = waits.wait_for_region_settle(
        capture_img,
        box=(5, 5, 25, 25),
        consecutive=2,
        rms_threshold=3.0,
        timeout=5.0,
        poll=0.25,
        session=sess,
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.consecutive == 2
    assert res.attempts == 3
    assert res.last_rms <= 3.0
    assert sess.verified == 3


def test_wait_until_rejects_reply_arriving_at_or_after_deadline(tmp_path):
    clock = _FakeClock()

    def slow_probe():
        clock.now += 5.0  # finishes exactly at deadline (5.0s)
        return True

    with pytest.raises(waits.WaitTimeoutError) as caught:
        waits.wait_until(
            slow_probe,
            step="slow_reply",
            timeout=5.0,
            poll=0.5,
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.attempts == 1
    assert caught.value.bundle is not None
    assert caught.value.bundle.bundle_json_path.is_file()


# ---- Immediate refusal propagation (lease loss, exit, guard trip) ---------

def test_wait_refuses_immediately_on_lease_loss_without_spinning_to_deadline(tmp_path):
    clock = _FakeClock()
    predicate_calls = 0

    class FailingLease:
        emu_pid = 777
        start = "1732946400"
        rundir = "/tmp/ss-slot-1/runs/r1"

        def verify(self):
            raise _FakeLeaseError("slot lease rolled over")

    def never_called():
        nonlocal predicate_calls
        predicate_calls += 1
        return False

    with pytest.raises(_FakeLeaseError, match="rolled over"):
        waits.wait_until(
            never_called,
            step="lease_lost",
            timeout=30.0,
            poll=1.0,
            lease=FailingLease(),
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert predicate_calls == 0
    assert clock.now == 0.0
    bundles = list((tmp_path / "failure-bundles").glob("*/bundle.json"))
    assert len(bundles) == 1
    assert json.loads(bundles[0].read_text())["verdict_class"] == "UNMEASURED"


def test_wait_refuses_immediately_on_guest_process_exit(tmp_path):
    clock = _FakeClock()
    predicate_calls = 0

    def never_called():
        nonlocal predicate_calls
        predicate_calls += 1
        return False

    with pytest.raises(waits.GuestExitedError, match="exited"):
        waits.wait_until(
            never_called,
            step="guest_died",
            timeout=30.0,
            poll=1.0,
            alive=lambda: False,
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert predicate_calls == 0
    assert clock.now == 0.0


def test_wait_for_snapshot_aborts_immediately_on_guard_trip_with_bundle(tmp_path):
    clock = _FakeClock()
    snaps = [_idle_snapshot("Desktop"), _modal_snapshot()]

    def next_snap(timeout: float = 5.0):
        assert timeout > 0
        return snaps.pop(0)

    with pytest.raises(guards.GuardTrippedError) as caught:
        waits.wait_for_snapshot(
            next_snap,
            lambda s: bool(s.find(title="Target")),
            step="wait_target",
            timeout=30.0,
            poll=0.5,
            guards_pipeline=guards.default_pipeline(),
            log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.primary.guard == "modal_alert"
    assert caught.value.bundle is not None
    assert (caught.value.bundle.bundle_dir / "snapshot.json").is_file()
    assert clock.now < 1.0  # stopped immediately on poll 2 instead of spinning to 30s


# ---- Positive observable waiters (log cursor, file, HTTP) -----------------

def test_wait_for_log_cursor_ignores_stale_lines_and_trips_on_dserr(tmp_path):
    clock = _FakeClock()
    lines = [
        "[APP] frontApp='Save' modal=0 win=0x1 title='Old' ticks=100",
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=200 (3.3s)",
    ]
    cursor = len(lines)
    poll_count = 0

    def read_log() -> str:
        nonlocal poll_count
        poll_count += 1
        if poll_count == 2:
            lines.append("[APP] frontApp='SimpleText' modal=0 win=0x2 title='Untitled' ticks=250")
        return "\n".join(lines) + "\n"

    match = waits.wait_for_app_event(
        read_log,
        lambda ev: ev.app == "SimpleText",
        cursor=cursor,
        timeout=5.0,
        poll=0.5,
        guards_pipeline=guards.default_pipeline(),
        clock=clock,
        sleep=clock.sleep,
    )
    assert match.value.app == "SimpleText"
    assert match.value.title == "Untitled"
    assert match.next_cursor == 3

    # Nonzero $AF0 line trips immediately.
    with pytest.raises(guards.GuardTrippedError) as caught:
        waits.wait_for_log_cursor(
            lambda: "\n".join(lines) + "\n[UI-AUTH] AF0-LIVE t_ms=999 phase=1 from=0000 to=0002\n",
            lambda _w: False,
            cursor=cursor,
            timeout=10.0,
            guards_pipeline=guards.default_pipeline(),
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.primary.guard == "dserr"


def test_wait_for_file_and_wait_for_http(tmp_path, monkeypatch):
    clock = _FakeClock()
    target = tmp_path / "output.txt"
    calls = 0

    original_is_file = Path.is_file

    def check_clock_step() -> None:
        nonlocal calls
        calls += 1
        if calls == 2:
            target.write_text("done")

    # Drive file creation on poll 2 via predicate hook or pre-check sleep wrapper.
    def sleep_and_write(sec: float) -> None:
        clock.sleep(sec)
        check_clock_step()

    found = waits.wait_for_file(
        target,
        predicate=lambda p: p.read_text() == "done",
        timeout=5.0,
        poll=0.5,
        clock=clock,
        sleep=sleep_and_write,
    )
    assert found == target
    assert original_is_file(target)

    # HTTP wait with mocked urlopen: first URLError, then 200 OK.
    attempts = 0

    class _Resp:
        status = 200

        def __enter__(self):
            return self

        def __exit__(self, *_a):
            return False

        def read(self):
            return b"ok"

    def fake_urlopen(_url: str, timeout: float = 2.0):
        nonlocal attempts
        attempts += 1
        if attempts == 1:
            raise urllib.error.URLError("connection refused")
        return _Resp()

    monkeypatch.setattr(waits.urllib.request, "urlopen", fake_urlopen)
    res = waits.wait_for_http(
        "http://127.0.0.1:9999/health",
        timeout=5.0,
        poll=0.5,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res == {"status": 200, "body": b"ok"}


# ---- Visual-region settle wait --------------------------------------------

def test_wait_for_region_settle_ignores_outside_clock_and_requires_consecutive_frames(tmp_path):
    clock = _FakeClock()
    frame_idx = 0

    def draw_frame(path: str) -> None:
        nonlocal frame_idx
        frame_idx += 1
        img = Image.new("RGB", (200, 100), (240, 240, 240))
        draw = ImageDraw.Draw(img)
        # Menu-bar clock OUTSIDE box (10, 30, 100, 80) changes on every frame!
        draw.rectangle((140, 0, 199, 20), fill=(frame_idx * 40 % 255, 0, 0))
        # Target box changes on frame 1 -> 2, then stabilizes on frames 2 and 3.
        box_color = (10, 20, 30) if frame_idx == 1 else (50, 120, 180)
        draw.rectangle((20, 40, 80, 70), fill=box_color)
        img.save(path)

    res = waits.wait_for_region_settle(
        draw_frame,
        box=(10, 30, 100, 80),
        consecutive=2,
        timeout=5.0,
        poll=0.25,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.consecutive == 2
    assert res.attempts == 3

    # Continuously changing target box times out and saves failure bundle with screenshot.png.
    def noisy_frame(path: str) -> None:
        nonlocal frame_idx
        frame_idx += 1
        Image.new("RGB", (200, 100), ((frame_idx * 50) % 255, 10, 10)).save(path)

    with pytest.raises(waits.WaitTimeoutError) as caught:
        waits.wait_for_region_settle(
            noisy_frame,
            box=(10, 30, 100, 80),
            consecutive=2,
            timeout=1.0,
            poll=0.3,
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.bundle is not None
    assert (caught.value.bundle.bundle_dir / "screenshot.png").is_file()


def test_wait_for_region_settle_validates_arguments():
    with pytest.raises(ValueError, match="consecutive"):
        waits.wait_for_region_settle(lambda _p: None, (0, 0, 10, 10), consecutive=1)
    with pytest.raises(ValueError, match="non-empty"):
        waits.wait_for_region_settle(lambda _p: None, (10, 10, 10, 20), consecutive=2)


# ---- Explicit RESTORE boundary (READINESS-WAITS.md §5) --------------------

def test_restore_settle_honors_bounded_wait_and_propagates_guard_refusals(tmp_path):
    clock = _FakeClock()
    receipt = waits.restore_settle(
        2.0,
        reason="Finder spatial restore after READY (READINESS-WAITS.md §5)",
        poll=0.5,
        guards_pipeline=guards.default_pipeline(),
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
        clock=clock,
        sleep=clock.sleep,
    )
    assert receipt.elapsed_s == 2.0
    assert receipt.checks == 5

    # Missing reason or non-positive bound is refused.
    with pytest.raises(waits.RestoreBoundaryError):
        waits.restore_settle(1.0, reason="   ")
    with pytest.raises(waits.RestoreBoundaryError):
        waits.restore_settle(0.0, reason="Finder restore")

    # Fatal $AF0 during restore_settle aborts on the first check without waiting 10 s.
    bad_clock = _FakeClock()
    with pytest.raises(guards.GuardTrippedError):
        waits.restore_settle(
            10.0,
            reason="Finder restore",
            poll=1.0,
            guards_pipeline=guards.default_pipeline(),
            log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=000a\n",
            artifacts_dir=tmp_path,
            clock=bad_clock,
            sleep=bad_clock.sleep,
        )
    assert bad_clock.now == 0.0


def test_wait_for_snapshot_runs_guards_on_timeout_error_poll_1(tmp_path):
    clock = _FakeClock()
    snap_calls = 0

    def slow_timeout_snap(timeout: float = 5.0):
        nonlocal snap_calls
        snap_calls += 1
        clock.now += min(timeout, 1.0)
        raise TimeoutError("UIDUMP timed out")

    with pytest.raises(guards.GuardTrippedError) as caught:
        waits.wait_for_snapshot(
            slow_timeout_snap,
            lambda _s: False,
            step="dserr_during_timeout",
            timeout=10.0,
            poll=0.5,
            snapshot_timeout=5.0,
            guards_pipeline=guards.default_pipeline(),
            log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=000a\n",
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.primary.guard == "dserr"
    assert caught.value.primary.code == "dserr-nonzero"
    assert snap_calls == 1
    assert clock.now == 1.0  # tripped on poll 1 without spinning to 10s deadline


def test_wait_for_region_settle_runs_guards_on_timeout_error_poll_1(tmp_path):
    clock = _FakeClock()
    cap_calls = 0

    def timeout_capture():
        nonlocal cap_calls
        cap_calls += 1
        clock.now += 1.0
        raise TimeoutError("VNC timed out")

    with pytest.raises(guards.GuardTrippedError) as caught:
        waits.wait_for_region_settle(
            timeout_capture,
            box=(0, 0, 10, 10),
            timeout=10.0,
            poll=0.5,
            guards_pipeline=guards.default_pipeline(),
            log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=000b\n",
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.primary.guard == "dserr"
    assert cap_calls == 1
    assert clock.now == 1.0


def test_wait_for_snapshot_with_default_pipeline_tolerates_transient_empty_windows():
    clock = _FakeClock()
    empty_snap = uidump.Snapshot({"backend": "A", "windows": []})
    target_snap = _idle_snapshot("Target")
    snaps = [empty_snap, target_snap]

    result = waits.wait_for_snapshot(
        lambda timeout=5.0: snaps.pop(0),
        lambda s: bool(s.find(title="Target")),
        step="wait_target_after_empty",
        timeout=5.0,
        poll=0.25,
        guards_pipeline=guards.default_pipeline(),
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
        clock=clock,
        sleep=clock.sleep,
    )
    assert result is target_snap
    assert snaps == []


def test_wait_for_snapshot_passes_session_vnc_and_dump_dir_to_guards(tmp_path, monkeypatch):
    from types import SimpleNamespace
    from sse2e import modal_alert

    clock = _FakeClock()
    rule = modal_alert.KnownModal(
        name="alert-ok",
        button="OK",
        text_contains=("Unexpected error",),
    )
    snaps = [_modal_snapshot(), _idle_snapshot("Target")]
    session = SimpleNamespace(vnc=object(), dump_dir=tmp_path)
    seen = []

    def fake_dismiss(vnc, dump_dir, rules, snap=None):
        seen.append((vnc, dump_dir, rules))
        return modal_alert.Dismissal(rule, modal_alert.classify(snap), (335, 187), 2)

    monkeypatch.setattr(modal_alert, "dismiss_known", fake_dismiss)
    result = waits.wait_for_snapshot(
        lambda timeout=5.0: snaps.pop(0),
        lambda s: bool(s.find(title="Target")),
        step="dismiss_known_via_session",
        timeout=5.0,
        poll=0.25,
        guards_pipeline=guards.default_pipeline(
            known_modals=(rule,),
            dismiss_known_modals=True,
        ),
        session=session,
        clock=clock,
        sleep=clock.sleep,
    )
    assert result.find(title="Target")
    assert len(seen) == 1
    assert seen[0][0] is session.vnc
    assert seen[0][1] == tmp_path


def test_wait_for_snapshot_retries_transient_snapshot_unavailable_within_deadline(tmp_path):
    clock = _FakeClock()
    seen_timeouts: list[float] = []
    target = _idle_snapshot("Internet Explorer 5")

    def flaky_snap(timeout: float = 5.0):
        seen_timeouts.append(timeout)
        clock.now += 1.0
        if len(seen_timeouts) < 3:
            raise uidump.SnapshotUnavailable(
                "guest-read-refused",
                raw={"snapshotStatus": "UNAVAILABLE", "snapshotReason": "guest-read-refused"},
            )
        return target

    result = waits.wait_for_snapshot(
        flaky_snap,
        lambda s: bool(s.find(title="Internet Explorer 5")),
        step="ie_folder_focus_precheck",
        timeout=6.0,
        poll=0.5,
        snapshot_timeout=5.0,
        guards_pipeline=guards.default_pipeline(),
        log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
        artifacts_dir=tmp_path,
        clock=clock,
        sleep=clock.sleep,
    )
    assert result is target
    # Single outer deadline: 6.0 -> 4.5 -> 3.0 (never resets on SnapshotUnavailable).
    assert seen_timeouts == [5.0, 4.5, 3.0]
    assert not (tmp_path / "failure-bundles").exists()


def test_wait_for_snapshot_fails_closed_on_persistent_snapshot_unavailable(tmp_path):
    clock = _FakeClock()
    calls = 0

    def always_unavailable(timeout: float = 5.0):
        nonlocal calls
        calls += 1
        clock.now += min(timeout, 1.5)
        raise uidump.SnapshotUnavailable("guest-read-refused")

    with pytest.raises(waits.WaitTimeoutError) as caught:
        waits.wait_for_snapshot(
            always_unavailable,
            lambda _s: True,
            step="persistent_unavail",
            timeout=4.0,
            poll=0.5,
            snapshot_timeout=5.0,
            guards_pipeline=guards.default_pipeline(),
            log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000\n",
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert calls == 2
    assert "guest-read-refused" in str(caught.value)
    assert caught.value.bundle is not None
    assert caught.value.bundle.bundle_json_path.is_file()


def test_wait_for_snapshot_trips_immediately_on_dserr_or_lease_loss_during_unavailable(tmp_path):
    clock = _FakeClock()
    calls = 0

    def unavail(timeout: float = 5.0):
        nonlocal calls
        calls += 1
        clock.now += min(timeout, 1.0)
        raise uidump.SnapshotUnavailable("guest-read-refused")

    with pytest.raises(guards.GuardTrippedError) as caught:
        waits.wait_for_snapshot(
            unavail,
            lambda _s: True,
            step="dserr_during_unavail",
            timeout=15.0,
            poll=0.5,
            guards_pipeline=guards.default_pipeline(),
            log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=000a\n",
            artifacts_dir=tmp_path,
            clock=clock,
            sleep=clock.sleep,
        )
    assert caught.value.primary.guard == "dserr"
    assert calls == 1
    assert clock.now == 1.0

    clock2 = _FakeClock()
    calls2 = 0

    class FailingLease:
        emu_pid = 999
        start = "1732946400"
        rundir = "/tmp/ss-slot-1/runs/r1"

        def verify(self):
            raise _FakeLeaseError("lease revoked")

    def should_not_poll(timeout: float = 5.0):
        nonlocal calls2
        calls2 += 1
        raise uidump.SnapshotUnavailable("guest-read-refused")

    with pytest.raises(_FakeLeaseError, match="lease revoked"):
        waits.wait_for_snapshot(
            should_not_poll,
            lambda _s: True,
            step="lease_lost_unavail",
            timeout=15.0,
            poll=0.5,
            lease=FailingLease(),
            artifacts_dir=tmp_path,
            clock=clock2,
            sleep=clock2.sleep,
        )
    assert calls2 == 0
    assert clock2.now == 0.0
