from types import SimpleNamespace

import pytest

import run_photoshop_smoke as smoke
from sse2e import session, uidump
from sse2e.vnc import Vnc


@pytest.mark.parametrize("case", [
    "recovery", "silence", "app-first", "app-after-refusal", "repeat",
    "lookup-rollover", "repeat-lookup-rollover", "lookup-deadline",
    "verify-deadline", "app-before-dispatch", "unknown", "send-error",
])
def test_launch_dialog_wait(tmp_path, monkeypatch, case):
    start = 10.0
    now = [start]
    reads, keys = [], []
    owned = True
    resolved = False
    ready = case == "app-first"
    lost = session.LifecycleLeaseError("generation changed")
    send_error = TimeoutError("wire completion unknown")

    def verify(*_, **kwargs):
        if not owned:
            raise lost
        if resolved and case == "verify-deadline":
            now[0] = start + 60

    runner = object.__new__(session.SlotRunner)
    runner.guard = session.LifecycleLeaseGuard(None, 1, 1, tmp_path, "launch")
    runner.dump_dir = tmp_path
    runner.is_running = lambda: True
    runner.log_text = lambda: (
        f"[APP] frontApp='Adobe Photoshop 7.0' modal={int(not ready)} win=0x1 title='' ticks=1")
    monkeypatch.setattr(session, "revalidate_lifecycle_lease", verify)
    monkeypatch.setattr(smoke.scenario, "_await_since", lambda *_: 1)
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))

    def capture(*_):
        nonlocal ready
        if case == "app-before-dispatch":
            ready = True

    monkeypatch.setattr(smoke, "_capture_state", capture)

    def read(_, *, timeout):
        nonlocal ready
        assert 0 < timeout <= min(5, start + 60 - now[0])
        reads.append(now[0])
        if case in ("silence", "recovery", "app-after-refusal") and len(reads) == 1:
            ready = case == "app-after-refusal"
            raise uidump.SnapshotUnavailable("guest-read-refused")
        if case == "silence":
            now[0] += timeout
            raise TimeoutError("terminal silence")
        if case == "send-error" and keys:
            pytest.fail("uncertain input retried")
        button = "Unknown" if case == "unknown" else "No"
        return SimpleNamespace(front_dialog=lambda: SimpleNamespace(
            title="Settings", items=[SimpleNamespace(text=button, type="button")]))

    monkeypatch.setattr(uidump, "snapshot", read)
    monkeypatch.setattr(smoke.file_dialog, "find_button",
                        lambda dialog, name, **_: next((i for i in dialog.items if i.text == name), None))

    class Client:
        @property
        def keyPress(self):
            nonlocal owned, resolved
            resolved = True
            if case == "lookup-rollover" or (case == "repeat-lookup-rollover" and keys):
                owned = False
            if case == "lookup-deadline":
                now[0] = start + 60
            return self.send

        def send(self, key):
            nonlocal ready
            keys.append((key, now[0]))
            if case == "send-error":
                raise send_error
            ready = case not in ("repeat", "repeat-lookup-rollover") or len(keys) == 2

    wire = object.__new__(Vnc)
    wire._client = Client()
    def run():
        return smoke._dismiss_default_color_dialog(runner, wire, tmp_path, 0)

    if "rollover" in case:
        with pytest.raises(session.LifecycleLeaseError) as error:
            run()
        assert error.value is lost
    elif case in ("lookup-deadline", "verify-deadline", "silence"):
        with pytest.raises(RuntimeError, match="bounded launch-dialog sequence") as error:
            run()
        assert now[0] == start + 60
        if case == "silence":
            assert "guest-read-refused" in str(error.value)
            assert "terminal silence" in str(error.value)
    elif case == "send-error":
        with pytest.raises(TimeoutError) as error:
            run()
        assert error.value is send_error
    elif case == "unknown":
        with pytest.raises(RuntimeError, match="unexpected Photoshop launch dialog"):
            run()
    else:
        result = run()
        assert result["launch_dialog_actions"] == len(keys)
    expected = {"recovery": 1, "repeat": 2, "repeat-lookup-rollover": 1, "send-error": 1}
    assert [key for key, _ in keys] == ["enter"] * expected.get(case, 0)
    if case == "repeat":
        assert keys[1][1] - keys[0][1] == pytest.approx(.75)
    if case in ("app-first", "app-after-refusal"):
        assert len(reads) == int(case == "app-after-refusal")
