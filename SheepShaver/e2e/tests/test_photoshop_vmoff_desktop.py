"""Exercise ordinary VM-off navigation with a controlled transport and lease."""
from types import SimpleNamespace

import pytest

import run_photoshop_smoke as smoke


@pytest.fixture
def desktop(monkeypatch, tmp_path):
    clock = [0.0]
    keys = []
    calls = []
    monkeypatch.setattr(smoke.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: clock.__setitem__(0, clock[0] + delay))
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **_: None, log_text=lambda: "")
    def action(callback):
        runner.verify(require_live=True)
        result = callback()
        runner.verify(require_live=True)
        return result

    runner.action = action
    client = SimpleNamespace(key=lambda key: keys.append((key, clock[0])))

    def run(read):
        def snapshot(_, *, timeout):
            calls.append((clock[0], timeout))
            return read(timeout)
        monkeypatch.setattr(smoke.uidump, "snapshot", snapshot)
        return smoke._open_finder_path(runner, client, tmp_path, ())

    return run, runner, clock, keys, calls


def window(title):
    return SimpleNamespace(front_window=lambda: SimpleNamespace(title=title))


def test_refusal_then_folder_closes_once_and_desktop_recovers(desktop):
    run, _, _, keys, calls = desktop

    def read(timeout):
        if len(calls) == 1:
            raise smoke.uidump.SnapshotUnavailable("guest-read-refused")
        return window("Folder" if len(calls) == 2 else "Desktop")

    run(read)
    assert keys == [("super-w", 0)]
    assert calls == [(0, 3), (0, 3), (1, 3)]


def test_refusal_and_terminal_silence_reach_public_error(desktop):
    run, _, clock, keys, calls = desktop

    def read(timeout):
        clock[0] += timeout
        if len(calls) == 1:
            raise smoke.uidump.SnapshotUnavailable("guest-read-refused")
        raise TimeoutError("terminal silence")

    with pytest.raises(RuntimeError, match="answered no UIDUMP request") as error:
        run(read)
    assert "guest-read-refused" in str(error.value)
    assert "terminal silence" in str(error.value)
    assert clock[0] == 60 and keys == []


@pytest.mark.parametrize("event", ["rollover", "deadline"])
def test_verify_after_app_fallback_guards_close(desktop, event):
    run, runner, clock, keys, calls = desktop
    checked_log = []
    runner.log_text = lambda: checked_log.append(True) or ""

    def verify(**_):
        if checked_log:
            if event == "rollover":
                raise smoke.LifecycleLeaseError("generation changed")
            clock[0] = 60

    runner.verify = verify
    expected = smoke.LifecycleLeaseError if event == "rollover" else RuntimeError
    with pytest.raises(expected, match="generation changed|within 60s"):
        run(lambda _: window("Folder"))
    assert not keys and len(calls) == 1


def test_read_verification_can_consume_remaining_deadline(desktop):
    run, runner, clock, keys, calls = desktop
    runner.verify = lambda **_: clock.__setitem__(0, 60)
    with pytest.raises(RuntimeError, match="deadline expired before read"):
        run(lambda _: pytest.fail("late transport read"))
    assert not calls and not keys


def test_component_confirmation_accepts_latest_app_on_transport_silence(monkeypatch, tmp_path):
    keys = []
    runner = SimpleNamespace(
        dump_dir=tmp_path, verify=lambda **_: None,
        log_text=lambda: "[APP] frontApp='Finder' modal=0 win=0x1 title='Folder' ticks=5\n",
    )
    runner.action = lambda callback: callback()
    client = SimpleNamespace(type_text=lambda name, **_: keys.append(name), key=keys.append)

    client.guarded_keyboard = lambda guard: smoke.LeaseBoundClient(guard, client)

    def read(_, *, timeout):
        if not keys:
            return window("Desktop")
        raise TimeoutError("Finder busy")

    monkeypatch.setattr(smoke.uidump, "snapshot", read)
    monkeypatch.setattr(smoke.time, "sleep", lambda _: None)
    monkeypatch.setattr(smoke, "_capture_state", lambda *_: None)
    smoke._open_finder_path(runner, client, tmp_path, ("Folder",))
    assert keys == ["Folder", "super-o"]


@pytest.mark.parametrize("event", [
    "lookup-rollover", "lookup-deadline", "verification-deadline",
    "inside-budget", "post-dispatch-rollover",
])
def test_close_dispatch_admission(monkeypatch, tmp_path, event):
    clock = [0.0]
    keys = []
    owned = True
    resolved = False
    failure = smoke.LifecycleLeaseError("generation changed")

    def verify(**_):
        if not owned:
            raise failure
        if resolved and event == "verification-deadline":
            clock[0] = 60.0

    def action(callback):
        verify()
        result = callback()
        verify()
        return result

    class RawClient:
        @property
        def key(self):
            nonlocal owned, resolved
            resolved = True
            if event == "lookup-rollover":
                owned = False
            elif event == "lookup-deadline":
                clock[0] = 60.0
            elif event == "inside-budget":
                clock[0] = 58.0
            return self.send

        def send(self, key):
            nonlocal owned
            keys.append((key, clock[0]))
            if event == "post-dispatch-rollover":
                owned = False

    runner = SimpleNamespace(verify=verify, action=action, dump_dir=tmp_path, log_text=lambda: "")
    monkeypatch.setattr(smoke.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: clock.__setitem__(0, clock[0] + delay))
    monkeypatch.setattr(smoke.uidump, "snapshot",
                        lambda *_, **kw: window("Desktop" if keys else "Folder"))

    def run():
        smoke._open_finder_path(runner, RawClient(), tmp_path, ())

    if event.endswith("rollover"):
        with pytest.raises(smoke.LifecycleLeaseError) as caught:
            run()
        assert caught.value is failure
    elif event.endswith("deadline"):
        with pytest.raises(RuntimeError, match="within 60s"):
            run()
    else:
        run()
    expected = {"inside-budget": [("super-w", 58.0)],
                "post-dispatch-rollover": [("super-w", 0.0)]}
    assert keys == expected.get(event, [])


@pytest.mark.parametrize("case", [
    "recovery", "parent-silence", "three-attempts", "parent-rollover",
    "type-lookup-rollover", "key-lookup-rollover", "stale-app", "parent-recovery",
])
def test_component_retry_observations(monkeypatch, tmp_path, case):
    now = [0.0]
    keys = []
    opened = []
    captures = []
    reads = []
    parent_reads = []
    owned = True
    rollover = smoke.LifecycleLeaseError("generation changed")

    def verify(**_):
        if not owned:
            raise rollover

    def action(callback):
        verify()
        result = callback()
        verify()
        return result

    class Client:
        def guarded_keyboard(self, guard):
            return smoke.LeaseBoundClient(guard, self)

        @property
        def type_text(self):
            nonlocal owned
            if captures and case == "type-lookup-rollover":
                owned = False
            return lambda text, **_: keys.append(text)

        @property
        def key(self):
            nonlocal owned
            if captures and case == "key-lookup-rollover":
                owned = False
            return lambda key: opened.append(key)

    def read(_, *, timeout):
        nonlocal owned
        if not opened:
            return window("Desktop")
        reads.append((now[0], timeout))
        assert 0 < timeout <= 2
        if len(reads) == 1:
            raise smoke.uidump.SnapshotUnavailable("guest-read-refused")
        if case == "recovery" or (case == "parent-recovery" and len(opened) == 2):
            return window("Folder")
        if captures and len(captures) == len(opened):
            parent_reads.append(timeout)
            if case == "parent-recovery" and len(parent_reads) == 1:
                raise smoke.uidump.SnapshotUnavailable("parent read refused")
            if case == "parent-rollover":
                owned = False
            if case not in ("parent-silence", "stale-app"):
                return window("Desktop")
        now[0] += timeout
        raise TimeoutError("terminal silence")

    def log():
        if case == "stale-app":
            return ("[APP] frontApp='Finder' modal=0 win=0x1 title='Folder' ticks=5\n"
                    "[APP] frontApp='Other' modal=0 win=0x2 title='Folder' ticks=6\n")
        return ""

    runner = SimpleNamespace(verify=verify, action=action, dump_dir=tmp_path, log_text=log)
    monkeypatch.setattr(smoke.uidump, "snapshot", read)
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    monkeypatch.setattr(smoke, "_capture_state", lambda *_: captures.append(now[0]))

    def run():
        smoke._open_finder_path(runner, Client(), tmp_path, ("Folder",))

    if case == "recovery":
        run()
        assert len(reads) == 2
    elif case == "parent-recovery":
        run()
        assert len(parent_reads) == 2
    elif case.endswith("rollover"):
        with pytest.raises(smoke.LifecycleLeaseError) as error:
            run()
        assert error.value is rollover
    else:
        with pytest.raises(RuntimeError) as error:
            run()
        assert "guest-read-refused" in str(error.value)
        assert "terminal silence" in str(error.value)
        if case == "three-attempts":
            assert "did not open path component" in str(error.value)
            assert now[0] == pytest.approx(37.0)
        else:
            assert "left parent" in str(error.value)
            assert now[0] == pytest.approx(17.5)
    attempts = {"three-attempts": 3, "parent-recovery": 2}.get(case, 1)
    assert opened == ["super-o"] * attempts
    assert keys == ["Folder"] * (attempts + (case == "key-lookup-rollover"))


@pytest.mark.parametrize("event", ["stable", "after-F", "lookup-F", "lookup-o", "lookup-Open",
                                    "parent-deadline", "guard-error"])
def test_finder_selection_wire_lease(monkeypatch, tmp_path, event):
    from sse2e import session
    from sse2e.vnc import Vnc

    now = [0.0]
    sent = []
    owned = True
    refusal = session.LifecycleLeaseError("generation changed")
    guard_error = RuntimeError("guard interrupted")

    def verify(*args, **kwargs):
        if event == "guard-error" and sent:
            raise guard_error
        if not owned:
            raise refusal

    class RecordingClient:
        @property
        def keyPress(self):
            nonlocal owned
            boundary = {0: "lookup-F", 1: "lookup-o", 6: "lookup-Open"}
            if boundary.get(len(sent)) == event:
                owned = False
            return self.press

        def press(self, key):
            nonlocal owned
            sent.append((key, now[0]))
            if event == "after-F":
                owned = False

    runner = object.__new__(session.SlotRunner)
    runner.dump_dir = tmp_path
    runner.guard = session.LifecycleLeaseGuard(None, 1, 1, tmp_path, "finder")
    monkeypatch.setattr(session, "revalidate_lifecycle_lease", verify)
    wire = object.__new__(Vnc)
    wire._client = RecordingClient()
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    captured = []
    def read(_, *, timeout):
        if not sent:
            return window("Desktop")
        if event == "parent-deadline":
            if captured and now[0] + timeout >= captured[0] + 5.5:
                now[0] = captured[0] + 5.5
                return window("Desktop")
            now[0] += timeout
            raise TimeoutError("silence")
        return window("Folder")

    runner.log_text = lambda: ""
    monkeypatch.setattr(smoke.uidump, "snapshot", read)
    monkeypatch.setattr(smoke, "_capture_state", lambda *_: captured.append(now[0]))

    def run():
        smoke._open_finder_path(runner, wire, tmp_path, ("Folder",))

    keys = ["shift-f", *"older", "super-o"]
    if event == "stable":
        run()
        assert [at for _, at in sent] == pytest.approx([0, .06, .12, .18, .24, .30, 2.36])
    elif event == "parent-deadline":
        with pytest.raises(RuntimeError, match="left parent"):
            run()
        assert now[0] == pytest.approx(17.86)
    elif event == "guard-error":
        with pytest.raises(RuntimeError) as exc:
            run()
        assert exc.value is guard_error
        keys = keys[:1]
    else:
        with pytest.raises(session.LifecycleLeaseError) as exc:
            run()
        assert exc.value is refusal
        keys = keys[:{"after-F": 1, "lookup-F": 0, "lookup-o": 1, "lookup-Open": 6}[event]]
    assert [key for key, _ in sent] == keys
