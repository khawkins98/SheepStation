"""VM-on desktop evidence through the Photoshop navigation entry point."""
from types import SimpleNamespace

import pytest
from PIL import Image

import run_photoshop_smoke as smoke
from sse2e import session, uidump
from sse2e.vnc import Vnc
from test_photoshop_vmon_preselection import desktop


@pytest.mark.parametrize("case", [
    "stable", "streak-gaps", "exhausted", "close", "lookup-rollover",
    "lookup-deadline", "verify-deadline", "read-rollover", "late-render",
])
def test_vm_on_desktop_observations(tmp_path, monkeypatch, case):
    now = [0.0]
    reads, keys, frames, accepted = [], [], [], []
    owned = True
    resolved = False
    refusal = session.LifecycleLeaseError("generation changed")

    def verify(*_, **kwargs):
        if not owned:
            raise refusal
        if resolved and case == "verify-deadline":
            now[0] = 360

    runner = object.__new__(session.SlotRunner)
    runner.dump_dir = tmp_path
    runner.guard = session.LifecycleLeaseGuard(None, 1, 1, tmp_path, "finder")
    runner.log_text = lambda: "restored" if now[0] >= 1 else ""
    monkeypatch.setattr(session, "revalidate_lifecycle_lease", verify)
    monkeypatch.setattr(smoke, "_vmon_restoration_seen", bool)
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))

    def observe(_, *, timeout):
        nonlocal owned
        assert now[0] >= 1 and 0 < timeout <= min(3.0, 360 - now[0])
        reads.append(timeout)
        n = len(reads)
        if (case == "streak-gaps" and n == 3) or (case == "exhausted" and n == 1):
            raise uidump.SnapshotUnavailable("guest-read-refused")
        if case == "exhausted" or (case == "streak-gaps" and n == 6):
            now[0] += timeout
            raise TimeoutError("terminal silence")
        if case == "read-rollover":
            owned = False
        snap = desktop()
        snap.raw.update(nonce=str(n), ticks=n)
        if n == 1 and case in ("close", "lookup-rollover", "lookup-deadline", "verify-deadline"):
            snap.raw["windows"][0].update(title="AppleWorks 6", windowClass="document")
        return uidump.Snapshot(snap.raw)

    class Client:
        @property
        def keyPress(self):
            nonlocal owned, resolved
            resolved = True
            if case == "lookup-rollover":
                owned = False
            if case == "lookup-deadline":
                now[0] = 360
            return keys.append

    wire = object.__new__(Vnc)
    wire._client = Client()

    def capture(path):
        frames.append(len(reads))
        Image.new("RGB", (640, 480)).save(path)

    def label(*_, **kwargs):
        if case == "late-render":
            now[0] = 360
        return "untitled"

    monkeypatch.setattr(smoke.uidump, "snapshot", observe)
    monkeypatch.setattr(wire, "capture", capture)
    monkeypatch.setattr(smoke.ocr, "read", label)

    def run():
        smoke._open_finder_path(runner, wire, tmp_path, (), vm_on=True,
                                on_actionable_desktop=lambda: accepted.append(True))

    if case in ("lookup-rollover", "read-rollover"):
        with pytest.raises(session.LifecycleLeaseError) as error:
            run()
        assert error.value is refusal
    elif case in ("lookup-deadline", "verify-deadline", "exhausted", "late-render"):
        with pytest.raises(smoke.ReadinessUnmeasured) as error:
            run()
        assert now[0] == 360
        if case == "exhausted":
            assert "guest-read-refused" in str(error.value)
            assert "terminal silence" in str(error.value)
    else:
        run()
        assert accepted == [True]
        assert frames == [{"stable": 3, "streak-gaps": 9, "close": 4}[case]]
    assert keys == (["super-w"] if case == "close" else [])
    if case not in ("stable", "streak-gaps", "close"):
        assert not accepted
