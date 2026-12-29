"""Offline cross-runner dispatch controls, independent of post-Open receipts."""
from types import SimpleNamespace

import pytest

import run_appleworks_install as apple
import run_net_vde_922 as vde
import run_newworld_virtual_memory as vm
import run_software_stage as stage
from sse2e import finder, uidump


def test_staged_launch_uses_new_cursor_each_attempt(monkeypatch, tmp_path):
    log = tmp_path / "boot.log"
    log.write_text("stale")
    attempts = []

    def dispatch(_, name, **options):
        assert uidump._foreground_requests.get()
        assert name == "Demo" and options["parent_title"] == "Disc"
        with log.open("a") as out:
            out.write("during selection")
        return options["cursor"]()

    def wait(path, offset, proc, name, timeout):
        attempts.append(offset)
        assert offset == len(log.read_text())
        return name if len(attempts) == 2 else ""

    monkeypatch.setattr(finder, "dispatch_open", dispatch)
    monkeypatch.setattr(stage, "wait_for_app_launch", wait)
    proc = SimpleNamespace(poll=lambda: None)
    assert stage.launch_app_and_wait(None, log, tmp_path, "Disc", proc, "Demo") == "Demo"
    assert attempts[1] > attempts[0]
    assert not uidump._foreground_requests.get()


def test_vde_restored_control_panels_keeps_epoch_and_requires_exact_dialog(monkeypatch, tmp_path):
    panel = SimpleNamespace(title="Control Panels", active=True, visible=True, suspect=False)
    guest = SimpleNamespace(current_log_slice=lambda: "epoch", runner=SimpleNamespace(is_running=lambda: True))
    monkeypatch.setattr(vde, "finder", lambda _: SimpleNamespace(front_window=lambda: panel))
    calls = []

    def dispatch(owner, name, **options):
        assert owner is guest and options["log_fn"]() == "epoch"
        calls.append((name, options["parent_title"]))

    def observe(_, predicate, step):
        panel.title = "AppleTalk"
        panel.items = []
        snap = SimpleNamespace(raw={"frontApp": "AppleTalk"}, modal_active=False, front_window=lambda: panel)
        assert not predicate(snap)
        panel.items.append(SimpleNamespace(text="Connect via:"))
        assert predicate(snap)
        return snap

    monkeypatch.setattr(finder, "dispatch_open", dispatch)
    monkeypatch.setattr(vde, "snapshot", observe)
    vde.panel_open(guest, object(), "System", tmp_path)
    assert calls == [("AppleTalk", "Control Panels")]


def test_vm_wrong_parent_never_reaches_dispatch(monkeypatch, tmp_path):
    monkeypatch.setattr(uidump, "snapshot", lambda *_a, **_kw: SimpleNamespace(
        front_window=lambda: SimpleNamespace(title="System Folder")))
    monkeypatch.setattr(vm, "window_ptr", lambda *_: "0x1")
    monkeypatch.setattr(vm, "finder_authenticated", lambda _: True)
    with pytest.raises(TimeoutError, match="Control Panels"):
        vm.open_memory_panel(None, tmp_path, SimpleNamespace(poll=lambda: None))


def test_appleworks_dispatch_keeps_lease_and_cursor(monkeypatch):
    client = object()
    runner = SimpleNamespace(verify=lambda: None, log_text=lambda: "one\ntwo",
                             guarded_client=lambda _: client)

    def dispatch(owner, name, **options):
        assert owner is runner and options["vnc"] is client
        assert options["parent_title"] == "AppleWorks 6" and name == "AppleWorks 6.app"
        return options["cursor"]()

    monkeypatch.setattr(finder, "dispatch_open", dispatch)
    assert apple._launch(runner, object(), "AppleWorks 6.app", "AppleWorks 6") == 2
