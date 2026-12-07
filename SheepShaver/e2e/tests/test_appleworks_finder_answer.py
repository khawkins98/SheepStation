"""Finder's first UIDUMP answer after READY is a bounded polling decision."""

from types import SimpleNamespace

import pytest

import run_appleworks_smoke as smoke
from sse2e import guards, session, uidump


@pytest.fixture
def finder_wait(monkeypatch, tmp_path):
    now = 0.0
    requests = []
    checks = []

    def advance(seconds):
        nonlocal now
        now += seconds

    monkeypatch.setattr(smoke, "time", SimpleNamespace(monotonic=lambda: now, sleep=advance))

    def run(responses, *, lease_error=None):
        replies = iter(responses)

        def verify(*, require_live=True):
            assert require_live
            checks.append(now)
            if lease_error and len(checks) == 2:
                raise lease_error

        def snapshot(path, *, timeout):
            assert path == tmp_path
            requests.append((now, timeout))
            reply = next(replies)
            if isinstance(reply, TimeoutError):
                advance(timeout)
            if isinstance(reply, Exception):
                raise reply
            return reply

        monkeypatch.setattr(uidump, "snapshot", snapshot)
        return smoke._await_finder_answers(SimpleNamespace(dump_dir=tmp_path, verify=verify),
                                           timeout=6.0)

    return run, requests, checks, lambda: now


def test_refusal_then_answer(finder_wait):
    run, requests, checks, now = finder_wait
    reply = uidump.Snapshot({"windows": [], "screen": {"width": 640, "height": 480}})
    assert run([uidump.SnapshotUnavailable("guest-read-refused"), reply]) == now()
    assert len(requests) == len(checks) == 2
    assert 0 < now() < 6.0


def test_refusal_then_silence(finder_wait):
    run, requests, checks, now = finder_wait
    with pytest.raises(RuntimeError, match="guest-read-refused") as failure:
        run([uidump.SnapshotUnavailable("guest-read-refused"), TimeoutError("silent"),
             TimeoutError("silent")])
    assert "silent" in str(failure.value)
    assert len(requests) == len(checks) == 3
    assert now() == 6.0
    assert requests[0][1] == 5.0
    assert sum(requests[-1]) == 6.0


@pytest.mark.parametrize("terminal", ["lease", "guard"])
def test_terminal_refusal_is_immediate(finder_wait, terminal):
    run, requests, checks, now = finder_wait
    exc = (session.LifecycleLeaseError("rolled over") if terminal == "lease" else
           guards.GuardTrippedError([guards.GuardFinding("fixture", "fatal", "FAIL", "system-error", "system error")]))
    with pytest.raises(type(exc)) as failure:
        run([uidump.SnapshotUnavailable("guest-read-refused"), exc],
            lease_error=exc if terminal == "lease" else None)
    assert failure.value is exc
    assert len(checks) == 2
    assert len(requests) == (1 if terminal == "lease" else 2)
    assert now() == checks[-1]
