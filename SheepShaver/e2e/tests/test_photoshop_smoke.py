import itertools
import json
import time
from pathlib import Path
from types import SimpleNamespace

import pytest
from runner_fixture import stub_runner_constructor
from test_vm_policy import PINNED

from run_photoshop_smoke import (
    DEFAULT_DISK,
    UNSHARP_ATTEMPTS,
    UNSHARP_SAMPLE_FRAMES,
    _configure_unsharp_settings,
    _finder_front_is,
    _parse_unsharp_settings,
)
from sse2e.makefile_text import read_makefile_text
from sse2e.uidump import Snapshot


class LaunchEvidenceClock:
    def __init__(self):
        self.now = 0.0
        self.on_sleep = lambda: None

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds
        self.on_sleep()


def _launch_evidence_rig(tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke

    clock = LaunchEvidenceClock()
    monkeypatch.setattr(smoke.time, "monotonic", clock.monotonic)
    monkeypatch.setattr(smoke.time, "sleep", clock.sleep)
    monkeypatch.setattr(smoke, "VMON_LAUNCH_EVIDENCE_INTERVAL", 1.0)
    dump_dir = tmp_path / "ui"
    dump_dir.mkdir()
    lines = []
    runner = SimpleNamespace(dump_dir=dump_dir, is_running=lambda: True,
                             verify=lambda **_kwargs: None,
                             log_text=lambda: "\n".join(lines) + ("\n" if lines else ""))
    return smoke, clock, runner, FakeVnc(), lines


def test_vm_on_first_modal_keeps_one_unserviced_request_and_final_frame(tmp_path, monkeypatch):
    smoke, clock, runner, vnc, lines = _launch_evidence_rig(tmp_path, monkeypatch)
    monkeypatch.setattr(smoke, "VMON_LAUNCH_EVIDENCE_LIMIT", 2)
    # An old APP modal before the launch cursor cannot satisfy the wait.
    lines.append("[APP] frontApp='Adobe Photoshop 7.0' modal=1 win=0x1 title='' ticks=1")
    nonces = set()

    def remember_request():
        path = runner.dump_dir / "ns_ui.req"
        if path.exists():
            nonces.add(json.loads(path.read_text())["nonce"])

    clock.on_sleep = remember_request
    evidence = {}
    assert smoke._wait_vmon_first_modal(
        runner, vnc, tmp_path, 1, 4.0, 0.0, evidence) is None
    assert clock.now == 4.0  # Repeated observations never extend the deadline.
    assert len(nonces) == len(evidence["requests"]) == 1
    assert evidence["ui_service"] == "UI_REQUEST_UNSERVICED"
    assert evidence["outcome"] == "FIRST_MODAL_TIMEOUT"
    assert not (runner.dump_dir / "ns_ui.req").exists()
    frames = [Path(event[1]).name for event in vnc.events]
    assert frames == ["02-first-modal-wait-01.png", "02-first-modal-wait-02.png",
                      "02-first-modal-timeout.png"]
    assert json.loads((tmp_path / "02-first-modal-evidence.json").read_text()) == evidence


def test_vm_on_first_modal_rejects_stale_payload_then_archives_late_reply(tmp_path, monkeypatch):
    smoke, clock, runner, vnc, _lines = _launch_evidence_rig(tmp_path, monkeypatch)
    # Stop new periodic requests so the test covers one late reply end to end.
    monkeypatch.setattr(smoke, "VMON_LAUNCH_EVIDENCE_LIMIT", 1)
    observed_stale = []

    def reply():
        request = json.loads((runner.dump_dir / "ns_ui.req").read_text())
        nonce = request["nonce"]
        (runner.dump_dir / "ns_ui.done").write_text(json.dumps({"nonce": nonce}))
        payload_nonce = "previous-snapshot" if clock.now < 1.0 else nonce
        (runner.dump_dir / "ns_ui.A.json").write_text(json.dumps({
            "nonce": payload_nonce, "ticks": 99,
            # A visible dialog still cannot replace the required APP event.
            "windows": [{"title": "Photoshop", "visible": True, "isDialog": True}],
        }))
        if clock.now == 0.75:
            observed_stale.append(not (tmp_path / "02-first-modal-ui-01.json").exists())

    clock.on_sleep = reply
    evidence = {}
    assert smoke._wait_vmon_first_modal(
        runner, vnc, tmp_path, 0, 2.0, 0.0, evidence) is None
    assert observed_stale == [True]
    request = evidence["requests"][0]
    assert request["status"] == "SERVICED" and request["completed_elapsed_s"] == 1.0
    assert evidence["outcome"] == "FIRST_MODAL_TIMEOUT"
    assert evidence["ui_service"] == "SERVICED"
    payload = json.loads((tmp_path / "02-first-modal-ui-01.json").read_text())
    done = json.loads((tmp_path / "02-first-modal-ui-01.done.json").read_text())
    assert payload["nonce"] == done["nonce"] == request["nonce"]
    assert (tmp_path / "02-first-modal-reply-01.png").exists()
    assert (tmp_path / "02-first-modal-timeout.png").exists()


def test_vm_on_first_modal_app_acceptance_does_not_wait_for_uidump(tmp_path, monkeypatch):
    smoke, clock, runner, _vnc, lines = _launch_evidence_rig(tmp_path, monkeypatch)
    witness = "[APP] frontApp='Adobe Photoshop 7.0' modal=1 win=0x1 title='' ticks=5"
    clock.on_sleep = lambda: lines.append(witness)
    evidence = {}
    elapsed = smoke._wait_vmon_first_modal(
        runner, _vnc, tmp_path, 0, 4.0, 0.0, evidence)
    assert elapsed == 0.25
    assert evidence["app_witness"] == witness
    assert evidence["outcome"] == "APP_FIRST_MODAL_OBSERVED"
    assert evidence["ui_service"] == "UI_REQUEST_UNSERVICED"
    assert not (runner.dump_dir / "ns_ui.req").exists()
    assert not (tmp_path / "02-first-modal-timeout.png").exists()


def test_vm_on_observer_waits_for_complete_app_line(tmp_path, monkeypatch):
    smoke, clock, runner, vnc, _lines = _launch_evidence_rig(tmp_path, monkeypatch)
    witness = "[APP] frontApp='Adobe Photoshop 7.0' modal=1 win=0x1 title='' ticks=5"
    runner.log_text = lambda: witness if clock.now < 0.5 else witness + "\n"
    evidence = {}
    assert smoke._wait_vmon_first_modal(
        runner, vnc, tmp_path, 0, 4.0, 0.0, evidence) == 0.5
    assert evidence["app_witness"] == witness


def test_vm_on_first_modal_lease_refusal_is_not_an_observation(tmp_path, monkeypatch):
    smoke, _clock, runner, vnc, _lines = _launch_evidence_rig(tmp_path, monkeypatch)

    def refuse(_path):
        raise smoke.LifecycleLeaseError("replaced lease")

    vnc.capture = refuse
    evidence = {}
    with pytest.raises(smoke.LifecycleLeaseError, match="replaced lease"):
        smoke._wait_vmon_first_modal(runner, vnc, tmp_path, 0, 4.0, 0.0, evidence)
    assert evidence["outcome"] == "OBSERVATION_ABORTED"
    assert not evidence["requests"]


def test_vm_off_first_modal_preserves_existing_wait_without_evidence(tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke

    calls = []
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT", "3")
    monkeypatch.setattr(smoke.scenario, "_await_since", lambda *args: calls.append(args))
    monkeypatch.setattr(smoke, "_wait_vmon_first_modal",
                        lambda *_args: pytest.fail("VM-off enabled VM-on evidence"))
    with pytest.raises(RuntimeError, match="default-color dialog"):
        smoke._dismiss_default_color_dialog(None, None, tmp_path, 7, phase_started=0.0)
    assert len(calls) == 1 and calls[0][1] == 7 and calls[0][3] == 3.0
    assert not list(tmp_path.iterdir())


@pytest.mark.parametrize("with_reply", [False, True])
def test_vm_on_quit_sends_once_and_sparse_finder_cannot_prove_exit(
        tmp_path, monkeypatch, with_reply):
    smoke, clock, runner, vnc, lines = _launch_evidence_rig(tmp_path, monkeypatch)
    monkeypatch.setattr(smoke, "VMON_QUIT_OBSERVATION_TIMEOUT", 3.0)
    monkeypatch.setattr(smoke, "VMON_LAUNCH_EVIDENCE_LIMIT", 1)
    original_key = vnc.key

    def quit_once(key):
        original_key(key)
        lines.append("[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=2")

    vnc.key = quit_once
    nonces = set()

    def reply():
        path = runner.dump_dir / "ns_ui.req"
        if not path.exists():
            return
        request = json.loads(path.read_text())
        nonce = request["nonce"]
        nonces.add(nonce)
        if with_reply:
            path.unlink()  # The real idle service consumes the request first.
            (runner.dump_dir / "ns_ui.done").write_text(json.dumps({"nonce": nonce}))
            (runner.dump_dir / "ns_ui.A.json").write_text(json.dumps({
                "nonce": nonce, "ticks": 10,
                "windows": [{"title": "Desktop", "visible": True, "active": True}],
            }))

    clock.on_sleep = reply
    evidence = {}
    with pytest.raises(smoke.QuitCompletionUnmeasured, match="process-exit witness"):
        smoke._quit_photoshop(runner, vnc, vm_on=True, artifacts=tmp_path, evidence=evidence)
    assert [e for e in vnc.events if e[0] == "key"] == [("key", "super-q")]
    assert vnc.events[0] == ("capture", str(tmp_path / "05-quit-before.png"))
    assert clock.now == 3.0
    assert len(nonces) == len(evidence["requests"]) == 1
    assert evidence["action"]["status"] == "TRANSPORT_RETURNED"
    assert evidence["action"]["guest_consumption"] == "UNMEASURED"
    assert evidence["finder_context_events"] == evidence["app_events_total"] == 1
    assert evidence["process_exit"] == "UNMEASURED"
    assert evidence["shutdown"] == "NOT_ATTEMPTED"
    assert evidence["outcome"] == "QUIT_COMPLETION_UNMEASURED"
    assert evidence["ui_service"] == ("SERVICED" if with_reply else "UI_REQUEST_UNSERVICED")
    assert (tmp_path / "05-quit-final.png").exists()
    assert json.loads((tmp_path / "05-quit-evidence.json").read_text()) == evidence


def test_vm_on_quit_records_modal_without_sending_confirmation(tmp_path, monkeypatch):
    smoke, clock, runner, vnc, lines = _launch_evidence_rig(tmp_path, monkeypatch)
    monkeypatch.setattr(smoke, "VMON_QUIT_OBSERVATION_TIMEOUT", 1.0)
    added = False

    def modal_after_action():
        nonlocal added
        if not added:
            lines.append("[APP] frontApp='Adobe Photoshop 7.0' modal=1 win=0x1 title='Save' ticks=2")
            added = True

    clock.on_sleep = modal_after_action
    evidence = {}
    with pytest.raises(smoke.QuitCompletionUnmeasured):
        smoke._quit_photoshop(runner, vnc, vm_on=True, artifacts=tmp_path, evidence=evidence)
    assert [e for e in vnc.events if e[0] == "key"] == [("key", "super-q")]
    assert evidence["photoshop_modal_events"] == 1
    assert evidence["outcome"] == "QUIT_COMPLETION_UNMEASURED"


def test_vm_on_quit_requires_pre_action_capture(tmp_path, monkeypatch):
    smoke, _clock, runner, vnc, _lines = _launch_evidence_rig(tmp_path, monkeypatch)

    def unavailable(_path):
        raise TimeoutError("no current frame")

    vnc.capture = unavailable
    with pytest.raises(TimeoutError, match="no current frame"):
        smoke._quit_photoshop(runner, vnc, vm_on=True, artifacts=tmp_path, evidence={})
    assert not vnc.events


def test_vm_off_quit_keeps_existing_event_rule_and_sends_no_observations(tmp_path, monkeypatch):
    smoke, _clock, runner, vnc, lines = _launch_evidence_rig(tmp_path, monkeypatch)
    original_key = vnc.key

    def quit(key):
        original_key(key)
        lines.extend(f"[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop {i}' ticks={i}"
                     for i in range(1, 5))

    vnc.key = quit
    assert smoke._quit_photoshop(runner, vnc) == 0.2
    assert vnc.events == [("key", "super-q")]
    assert list(tmp_path.iterdir()) == [runner.dump_dir]


def test_vm_on_finder_waits_for_restored_visible_desktop(tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke

    waits = []
    desktop = object()
    monkeypatch.setattr(smoke, "_vmon_wait_actionable_desktop",
                        lambda *args: waits.append(args) or desktop)
    runner = SimpleNamespace(dump_dir=tmp_path)
    vnc = SimpleNamespace(key=lambda *_args: None)
    smoke._open_finder_path(runner, vnc, tmp_path, (), vm_on=True)
    assert len(waits) == 1 and waits[0][:3] == (runner, vnc, tmp_path)



def _vm_off_settle_rig(tmp_path, monkeypatch, replies):
    """VM-off Desktop settle with a fake clock: each snapshot call consumes its timeout."""
    import run_photoshop_smoke as smoke

    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))
    calls, keys, verified = [], [], []

    def snapshot(_dump_dir, *, timeout):
        calls.append(timeout)
        reply = replies(len(calls))
        if reply is None:
            now[0] += timeout
            raise TimeoutError("Finder did not service this request")
        now[0] += 0.1
        return reply

    monkeypatch.setattr(smoke.uidump, "snapshot", snapshot)
    monkeypatch.setattr(smoke, "_finder_front_is",
                        lambda _runner, title, snap: snap.front == title)
    runner = SimpleNamespace(dump_dir=tmp_path,
                             verify=lambda **kw: verified.append(kw))
    def action(callback):
        runner.verify(require_live=True)
        result = callback()
        runner.verify(require_live=True)
        return result

    runner.action = action
    vnc = SimpleNamespace(key=keys.append)
    return smoke, runner, vnc, calls, keys, verified


def test_vm_off_settle_waits_through_a_busy_finder_without_resending_input(
        tmp_path, monkeypatch):
    # #2883: Finder busy for ~15 s after Cmd-W must not fail the lane or get a second Cmd-W.
    folder, desktop = SimpleNamespace(front="AppleWorks 6"), SimpleNamespace(front="Desktop")
    smoke, runner, vnc, calls, keys, verified = _vm_off_settle_rig(
        tmp_path, monkeypatch, lambda n: folder if n == 1 else (None if n < 7 else desktop))
    smoke._open_finder_path(runner, vnc, tmp_path, (), vm_on=False)
    assert keys == ["super-w"]
    assert len(calls) == 7 and max(calls) <= 3.0
    assert verified and all(kw == {"require_live": True} for kw in verified)


def test_vm_off_settle_reports_an_unanswering_finder_after_the_bounded_window(
        tmp_path, monkeypatch):
    smoke, runner, vnc, calls, keys, _verified = _vm_off_settle_rig(
        tmp_path, monkeypatch, lambda _n: None)
    with pytest.raises(RuntimeError, match="answered no UIDUMP request"):
        smoke._open_finder_path(runner, vnc, tmp_path, (), vm_on=False)
    assert keys == []
    assert 15 <= len(calls) <= 25      # ~60 s of 3 s requests: bounded, not one 10 s shot


@pytest.mark.parametrize("events,accepted", [
    (["FBC", "Desktop", "AppleWorks 6"], True),
    (["Desktop", "AppleWorks 6", "FBC", "AppleWorks 6"], True),
    (["Desktop", "FBC", "AppleWorks 6"], True),
    (["Desktop", "AppleWorks 6", "FBC"], False),
    (["FBC", "AppleWorks 6"], False),
    (["Desktop", "AppleWorks 6"], False),
    (["FBC", "Desktop"], False),
])
def test_vm_on_restoration_requires_fresh_return_after_both_witnesses(events, accepted):
    import run_photoshop_smoke as smoke

    log = "[READY] desktop settled frontApp='Finder' ticks=1\n"
    for tick, title in enumerate(events, 2):
        app = "FBC Indexing Scheduler" if title == "FBC" else "Finder"
        log += f"[APP] frontApp='{app}' modal=0 win=0x1 title='{title}' ticks={tick}\n"
    assert smoke._vmon_restoration_seen(log) is accepted
    # A new READY boundary cannot borrow witnesses from a previous startup.
    assert not smoke._vmon_restoration_seen(log + "[READY] desktop settled ticks=9\n")


def test_vm_on_restoration_does_not_borrow_other_apps_or_pre_ready_events():
    import run_photoshop_smoke as smoke

    log = ("[APP] frontApp='FBC Indexing Scheduler' modal=0 win=0x1 title='' ticks=1\n"
           "[APP] frontApp='Finder' modal=0 win=0x2 title='Desktop' ticks=2\n"
           "[READY] desktop settled frontApp='Finder' ticks=3\n"
           "[APP] frontApp='Finder' modal=0 win=0x3 title='AppleWorks 6' ticks=4\n")
    assert not smoke._vmon_restoration_seen(log)
    log += ("[APP] frontApp='FBC Indexing Scheduler' modal=0 win=0x1 title='' ticks=5\n"
            "[APP] frontApp='Finder' modal=0 win=0x2 title='Desktop' ticks=6\n"
            "[APP] frontApp='Control Strip Extension' modal=0 win=0x3 title='AppleWorks 6' ticks=7\n")
    assert not smoke._vmon_restoration_seen(log)


def test_vm_on_requires_post_ready_restoration_and_selected_open(tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke

    events = [
        "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=1",
        "[READY] desktop settled frontApp='Finder' ticks=2",
        "[APP] frontApp='FBC Indexing Scheduler' modal=0 win=0x2 title='Index' ticks=3",
        "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=4",
    ]
    assert not smoke._vmon_restoration_seen("\n".join(events))
    events.append("[APP] frontApp='Finder' modal=0 win=0x3 title='AppleWorks 6' ticks=5")
    assert smoke._vmon_restoration_seen("\n".join(events))

    before = SimpleNamespace(raw={"windows": [{"ptr": "0x1"}]}, front_index=0)
    monkeypatch.setattr(smoke, "_vmon_finder_front", lambda *_args: True)
    monkeypatch.setattr(smoke, "_vmon_file_open_enabled", lambda *_args: False)
    ticks = itertools.count(0.0, 2.0)
    monkeypatch.setattr(smoke.time, "monotonic", lambda: next(ticks))
    monkeypatch.setattr(smoke.uidump, "snapshot", lambda *_args, **_kwargs: before)
    keys = []
    vnc = SimpleNamespace(capture=lambda *_args: None,
                          type_text=lambda *_args, **_kwargs: None,
                          key=lambda key: keys.append(key))
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **_kwargs: None)
    with pytest.raises(RuntimeError, match="did not enable File/Open"):
        smoke._vmon_open_boot_volume(runner, vnc, tmp_path, "untitled", before)
    assert "super-o" not in keys


def test_vm_on_disk_open_timeout_keeps_last_guest_and_screen_receipts(
        tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke

    snap = SimpleNamespace(raw={"nonce": "fresh", "ticks": 20,
                                "windows": [{"ptr": "0x1", "title": "Desktop"}]},
                           front_index=0)
    monkeypatch.setattr(smoke, "_vmon_finder_front",
                        lambda _snap, title: title == "Desktop")
    monkeypatch.setattr(smoke, "_vmon_file_open_enabled", lambda _snap: True)
    monkeypatch.setattr(smoke, "_vmon_disk_label_selected", lambda _path: True)
    monkeypatch.setattr(smoke.uidump, "snapshot", lambda *_args, **_kwargs: snap)
    monkeypatch.setattr(smoke, "VMON_FINDER_OPEN_TIMEOUT", 1.0)
    ticks = itertools.count(0.0, 0.2)
    monkeypatch.setattr(smoke.time, "monotonic", lambda: next(ticks))
    keys = []
    captures = []
    def capture(path):
        captures.append(Path(path).name)
        Path(path).write_bytes(b"frame")
    vnc = SimpleNamespace(capture=capture, key=keys.append)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **_kwargs: None)

    with pytest.raises(RuntimeError, match="did not open within 60s"):
        smoke._vmon_open_boot_volume(runner, vnc, tmp_path, "untitled", snap)

    evidence = json.loads((tmp_path / "00-vmon-disk-open-timeout.json").read_text())
    assert keys == ["super-o"]
    assert evidence["status"] == "OPEN_NOT_AUTHENTICATED"
    assert evidence["last_ui_reply"]["nonce"] == "fresh"
    assert evidence["frame_status"] == "CAPTURED"
    assert captures[-1] == "00-vmon-disk-open-timeout.png"


def test_shared_vm_on_admission_requires_ancestor_owned_token(tmp_path, monkeypatch):
    import os
    import run_photoshop_smoke as smoke
    from sse2e.session import ns_flock

    # #62: real ns_flock holders (the layout the boot wrappers write), held by this
    # process on behalf of pretend pids; only 202 is an ancestor.
    monkeypatch.setenv("NS_BOOT_ADMITTED", "shared")
    monkeypatch.setenv("NS_BOOT_FLOCK_ROOT", str(tmp_path))
    monkeypatch.setattr(smoke, "_ancestor_pids", lambda: {os.getpid(), 101, 202})

    def hold(pid):
        pool = ns_flock.FlockPool(tmp_path, mode="shared", cap=8, owner_pid=pid, purpose="W11")
        assert pool.acquire(wait_s=5)
        return pool

    foreign = hold(303)
    try:
        with pytest.raises(RuntimeError, match="ancestor-owned"):
            smoke._shared_boot_admission()
        ours = hold(202)
        try:
            assert smoke._shared_boot_admission() == {
                "mode": "shared", "token": str(tmp_path / "holders" / "202"),
                "owner_pid": 202, "purpose": "W11"}
            # A legacy bare "1" is read as shared, as ns-boot-lock.sh itself does.
            monkeypatch.setenv("NS_BOOT_ADMITTED", "1")
            assert smoke._shared_boot_admission()["owner_pid"] == 202
            # Exclusive admission is not a shared holder; this arm still refuses it.
            monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
            with pytest.raises(RuntimeError, match="outer ns-boot-lock"):
                smoke._shared_boot_admission()
        finally:
            ours.release()
        # Released: the ancestor's holder is gone, so the marker alone is refused.
        monkeypatch.setenv("NS_BOOT_ADMITTED", "shared")
        with pytest.raises(RuntimeError, match="ancestor-owned"):
            smoke._shared_boot_admission()
        monkeypatch.delenv("NS_BOOT_ADMITTED")
        with pytest.raises(RuntimeError, match="outer ns-boot-lock"):
            smoke._shared_boot_admission()
    finally:
        foreign.release()


def test_slot_runner_keeps_default_exclusive_and_allows_opt_in_shared(tmp_path, monkeypatch):
    from run_newworld_benchmark import SlotRunner
    import run_newworld_benchmark as benchmark

    class Captured(Exception):
        pass

    def capture(command, **_kwargs):
        raise Captured(command)

    monkeypatch.setattr(benchmark.subprocess, "Popen", capture)
    monkeypatch.delenv("NS_E2E_TREATMENT_ENV", raising=False)
    monkeypatch.delenv("NS_E2E_TREATMENT_VALUE", raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_VMON", raising=False)
    with pytest.raises(ValueError, match="opt-in Photoshop VM-on"):
        SlotRunner(tmp_path / "private.dsk", tmp_path / "ui", 7,
                   slot_exclusive=False)
    for shared in (False, True):
        if shared:
            monkeypatch.setenv("NS_E2E_PHOTOSHOP_VMON", "1")
        runner = SlotRunner(tmp_path / "private.dsk", tmp_path / "ui", 7,
                            slot_exclusive=not shared)
        with pytest.raises(Captured) as caught:
            runner.start()
        command = caught.value.args[0]
        assert ("--exclusive" in command) is not shared


def test_default_disk_is_normalized_v2_master():
    assert DEFAULT_DISK == Path(
        "/Users/Shared/macemu/photoshop701-clean-benchmark-v2.dsk")


def test_optional_relaunch_has_distinct_exact_ledger_artifact():
    from sse2e import photoshop_workload
    text = (
        Path(__import__("run_photoshop_smoke").__file__).read_text()
        + "\n"
        + Path(photoshop_workload.__file__).read_text()
    )
    assert "NS_E2E_PHOTOSHOP_RELAUNCH" in text
    assert "jit-phase-relaunch.json" in text
    assert "same-boot-first-nonmodal-ui" in text


def test_finder_navigation_reconciles_latest_app_log_before_retrying():
    class FakeRunner:
        def __init__(self, lines):
            self.lines = lines

        def log_text(self):
            return "\n".join(self.lines)

    stale = Snapshot({
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0, "title": "", "windowClass": "document",
            "isDialog": False, "active": True, "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 0, "top": 0, "right": 0, "bottom": 0},
            "structBounds": {"left": 0, "top": 0, "right": 0, "bottom": 0},
            "items": [],
        }],
    })
    target = "[APP] frontApp='Finder' modal=0 win=0x1 title='Applications (Mac OS 9)' ticks=1"
    assert _finder_front_is(FakeRunner([target]), "Applications (Mac OS 9)", stale)

    newer_wrong_app = (
        "[APP] frontApp='Graphing Calculator' modal=0 win=0x2 title='Untitled' ticks=2")
    assert not _finder_front_is(
        FakeRunner([target, newer_wrong_app]), "Applications (Mac OS 9)", stale)


def test_native_map_can_attribute_filter_boundary_sample():
    text = Path(__import__("run_photoshop_smoke").__file__).read_text()
    assert 'artifacts / "host-filter-sample.txt"' in text
    assert 'artifacts / "jit-filter-native-attribution.json"' in text
    assert "filter_result[\"jit_native_attribution\"]" not in text
    assert 'owner["jit_native_attribution"] = attribution' in text


def test_filter_profile_has_an_exact_distinct_artifact():
    from sse2e import photoshop_workload
    text = (
        Path(__import__("run_photoshop_smoke").__file__).read_text()
        + "\n"
        + Path(photoshop_workload.__file__).read_text()
    )
    assert "NS_E2E_PHOTOSHOP_FILTER_PROFILE" in text
    assert "NS_E2E_PHOTOSHOP_FILTER_TIMEOUT" in text
    assert 'artifacts / "jit-filter-phase-profile.json"' in text
    assert '"semantic_boundary": "unsharp-progress-complete"' in text


def test_launch_profile_timeout_is_an_explicit_diagnostic_override():
    text = Path(__import__("run_photoshop_smoke").__file__).read_text()
    assert "NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT" in text
    assert '"75"' in text


def test_declared_treatment_has_only_slot_runner_as_overlay_owner():
    child = Path(__import__("run_photoshop_smoke").__file__).read_text()
    runner = Path(__import__("sse2e.session", fromlist=["SlotRunner"]).__file__).read_text()
    assert "extra_env[treatment_name] = treatment_value" not in child
    assert "treatment = treatment_from_environment()" in runner


def test_photoshop_quit_answers_modal_before_reissuing_command_q():
    from sse2e import photoshop_workload
    text = (
        Path(__import__("run_photoshop_smoke").__file__).read_text()
        + "\n"
        + Path(photoshop_workload.__file__).read_text()
    )
    assert "photoshop_modal = any(" in text
    assert 'vnc.key("enter")' in text
    assert "elif not photoshop_modal and now >= next_quit" in text


def test_parse_unsharp_settings_rejects_persisted_radius_drift():
    assert _parse_unsharp_settings(
        "Amount: [50 %\nRadius: [1.0 pixels\nThreshold: [0 levels") == {
        "amount": "50", "radius": "1.0", "threshold": "0",
    }
    assert _parse_unsharp_settings(
        "Amount: [50 %\nRadius: [21474] pixels\nThreshold: [0 levels") == {
        "amount": "50", "radius": "21474", "threshold": "0",
    }


class FakeVnc:
    def __init__(self):
        self.events = []
        self._client = SimpleNamespace(protocol=SimpleNamespace(width=640, height=480))
        self._guest_geometry = None

    def canvas_point(self, x, y):
        return x, y

    def move(self, x, y, *, settle=0.2):
        self.events.append(("move", x, y, settle))

    def held_drag(self, start_x, start_y, end_x, end_y, **kwargs):
        self.events.append(("drag", start_x, start_y, end_x, end_y, kwargs))

    def key(self, value):
        self.events.append(("key", value))

    def type_text(self, value, **kwargs):
        self.events.append(("type", value, kwargs))

    def capture(self, path):
        from PIL import Image
        self.events.append(("capture", path))
        Image.new("RGB", (640, 480)).save(path)


def _unsharp_snapshot() -> Snapshot:
    return Snapshot({
        "screen": {"width": 640, "height": 480},
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0, "title": "Unsharp Mask", "visible": True, "active": True,
            "contentBounds": {"left": 158, "top": 58, "right": 480, "bottom": 451},
            "structBounds": {"left": 152, "top": 31, "right": 487, "bottom": 458},
        }],
    })


def _ocr_text(amount: str = "50", radius: str = "1.0", threshold: str = "0") -> str:
    return (f"Amount: [{amount} %\nRadius: [{radius} pixels\n"
            f"Threshold: [{threshold} levels")


def _drive_unsharp(monkeypatch, tmp_path, frames):
    """Run the settings guard against a fixed sequence of OCR reads."""
    remaining = list(frames)

    def fake_run(*args, **kwargs):
        text = remaining.pop(0) if remaining else frames[-1]
        return type("Result", (), {"returncode": 0, "stdout": text, "stderr": ""})()

    monkeypatch.setattr("sse2e.ocr.subprocess.run", fake_run)
    monkeypatch.setattr("sse2e.ocr.shutil.which", lambda _name: "/usr/bin/tesseract")
    monkeypatch.setattr("run_photoshop_smoke.time.sleep", lambda _seconds: None)
    vnc = FakeVnc()
    return vnc, lambda: _configure_unsharp_settings(vnc, _unsharp_snapshot(), tmp_path)


def _drags(vnc):
    return [event[1:5] for event in vnc.events if event[0] == "drag"]


def _captures(vnc):
    return [event for event in vnc.events if event[0] == "capture"]


def test_configure_unsharp_uses_dialog_relative_fields(tmp_path, monkeypatch):
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text()])

    assert configure() == {"amount": "50", "radius": "1.0", "threshold": "0"}
    assert _drags(vnc) == [
        (274, 322, 242, 322),
        (274, 367, 242, 367),
        (274, 413, 242, 413),
    ]
    assert [event[5] for event in vnc.events if event[0] == "drag"] == [{}, {}, {}]
    assert [event[1] for event in vnc.events if event[0] == "type"] == ["50", "1.0", "0"]
    assert len(_captures(vnc)) == 1


def test_configure_unsharp_waits_out_the_caret_blink_without_retyping(
        tmp_path, monkeypatch):
    """#779: a caret-obscured zero must not trigger a retype on the next frame.

    Retyping between observations re-synchronised the sampler to the caret
    phase that reads blank, which is why six byte-identical blank reads were
    possible while every retained frame showed the value.
    """
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [
        _ocr_text(threshold=""),
        _ocr_text(threshold=""),
        _ocr_text(),
    ])

    assert configure() == {"amount": "50", "radius": "1.0", "threshold": "0"}
    # Three drags: the initial field entry only. No recovery input was sent
    # while the caret was still being sampled.
    assert len(_drags(vnc)) == 3
    assert len(_captures(vnc)) == 3


def test_configure_unsharp_retypes_only_after_a_whole_blank_window(
        tmp_path, monkeypatch):
    blank_window = [_ocr_text(threshold="")] * UNSHARP_SAMPLE_FRAMES
    vnc, configure = _drive_unsharp(
        monkeypatch, tmp_path, blank_window + [_ocr_text()])

    assert configure() == {"amount": "50", "radius": "1.0", "threshold": "0"}
    # One recovery retype, and only of the field that read blank.
    assert _drags(vnc) == [
        (274, 322, 242, 322),
        (274, 367, 242, 367),
        (274, 413, 242, 413),
        (274, 413, 242, 413),
    ]
    assert len(_captures(vnc)) == UNSHARP_SAMPLE_FRAMES + 1


def test_configure_unsharp_still_fails_closed_on_a_wrong_value(tmp_path, monkeypatch):
    """A reading that never matches never passes, but it is OCR's word against the frame,
    so it is unmeasured (INCONCLUSIVE), not a guest FAIL (sse2e/ocr.py)."""
    from sse2e import ocr
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text(threshold="5")])

    with pytest.raises(ocr.OcrUnmeasured, match="did not normalize"):
        configure()
    assert len(_captures(vnc)) == UNSHARP_ATTEMPTS * UNSHARP_SAMPLE_FRAMES


def test_configure_unsharp_retypes_the_field_that_read_wrong(tmp_path, monkeypatch):
    from sse2e import ocr
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text(radius="21474")])

    with pytest.raises(ocr.OcrUnmeasured, match="did not normalize"):
        configure()
    # Recovery targets Radius, not the focused Threshold field.
    assert _drags(vnc)[3:] == [(274, 367, 242, 367)] * (UNSHARP_ATTEMPTS - 1)


def test_unsharp_sample_delays_are_irregular():
    """A constant delay lets the sampler beat against the caret blink.

    Measured on run newworld-photoshop701-20260804-001447: six consecutive
    samples at a fixed 0.30 s all read the field blank while the retained
    pixels show the caret moving between them. Keep the schedule aperiodic.
    """
    from run_photoshop_smoke import UNSHARP_SAMPLE_DELAYS

    assert len(set(UNSHARP_SAMPLE_DELAYS)) == len(UNSHARP_SAMPLE_DELAYS)
    # No delay may be a multiple of another, or the two can still share a phase.
    for first, second in itertools.combinations(sorted(UNSHARP_SAMPLE_DELAYS), 2):
        assert abs(second % first) > 1e-9, (first, second)


def test_configure_unsharp_retains_sampling_evidence(tmp_path, monkeypatch):
    _vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [
        _ocr_text(threshold=""),
        _ocr_text(),
    ])
    configure()

    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    assert evidence["expected"]["threshold"] == "0"
    assert evidence["frames_per_attempt"] == UNSHARP_SAMPLE_FRAMES
    assert [entry["observed"]["threshold"] for entry in evidence["samples"]] == ["", "0"]
    # The matching frame is named, so the caret-phase claim is checkable from
    # the artifact without re-reading OCR text by hand.
    assert evidence["matched"]["sample"] == 2
    assert evidence["matched"]["frame"] == "08-unsharp-configured-attempt-1-sample-2.png"


def _run_main_with_runner(monkeypatch, tmp_path, runner_class, env=None, *, forbid_clone=False):
    """Drive main() with only the slot runner (and its I/O edges) substituted."""
    import run_photoshop_smoke as smoke

    source = tmp_path / "source.dsk"
    source.write_bytes(b"disk")
    artifacts = tmp_path / "artifacts"
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(source))
    for name in ("NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT", "NS_E2E_PHOTOSHOP_FILTER",
                 "NS_E2E_PHOTOSHOP_PROFILE", "NS_E2E_PHOTOSHOP_FILTER_PROFILE",
                 "NS_E2E_PHOTOSHOP_LEDGER", "NS_E2E_JIT_NATIVE_MAP",
                 "NS_E2E_PHOTOSHOP_ACE_TRACE"):
        monkeypatch.delenv(name, raising=False)
    for name, value in (env or {}).items():
        monkeypatch.setenv(name, value)

    def artifact_dir():
        artifacts.mkdir()
        return artifacts
    monkeypatch.setattr(smoke, "_artifact_dir", artifact_dir)
    def clone(_source, output):
        if forbid_clone:
            pytest.fail("invalid overlays cloned media")
        Path(output).write_bytes(b"clone")
    monkeypatch.setattr(smoke, "_clone_disk", clone)
    stub_runner_constructor(monkeypatch, smoke, runner_class)
    code = smoke.main()
    return code, json.loads((artifacts / "result.json").read_text()), artifacts


def test_quit_observation_refusal_is_unmeasured_not_guest_failure(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke
    from run_newworld_benchmark import SlotRunner

    class Unmeasured(SlotRunner):
        def start(self):
            raise smoke.QuitCompletionUnmeasured("UNMEASURED: process-exit witness unavailable")

        def report_log(self, result, *, refresh=False):
            return ""

        def request_shutdown(self):
            pytest.fail("unmeasured Quit must not proceed to shutdown")

        def terminate(self):
            pass

    code, result, _artifacts = _run_main_with_runner(monkeypatch, tmp_path, Unmeasured)
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert result["quit_completion"] == "UNMEASURED"
    assert result["shutdown"] == "NOT_ATTEMPTED"
    assert "clean_shutdown" not in result


def test_ocr_unmeasured_is_inconclusive_not_a_guest_fail(monkeypatch, tmp_path):
    """sse2e/ocr.py: OCR may confirm, never refute. Its refusal scores INCONCLUSIVE (exit 4)."""
    from run_newworld_benchmark import SlotRunner
    from sse2e import ocr

    class OcrBlind(SlotRunner):
        def start(self):
            raise ocr.OcrUnmeasured("Unsharp Mask settings did not normalize")

        def report_log(self, result, *, refresh=False):
            return ""

        def terminate(self):
            pass

    code, result, _artifacts = _run_main_with_runner(monkeypatch, tmp_path, OcrBlind)
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert "did not normalize" in result["ocr_unmeasured"]


def test_guest_exit_first_records_fail_with_slot_exit(monkeypatch, tmp_path):
    """#1876: a measured guest exit is a FAIL carrying EXIT=, not a traceback."""
    from run_newworld_benchmark import LifecycleLeaseError, SlotRunner

    class GuestExited(SlotRunner):
        def start(self):
            # What a live VNC action raises once the emulator has gone.
            raise LifecycleLeaseError("slot lease names an exited wrapper or emulator")

        def log_text(self):
            return "[EXIT] skipping SDL teardown: exiting from a non-main thread\n"

        def slot_outcome(self):
            return {"exit": 70, "timed_out": False, "relay_exit": 70,
                    "lease_exit_status": "70"}

        def terminate(self):
            pass

    code, result, artifacts = _run_main_with_runner(monkeypatch, tmp_path, GuestExited)
    assert code == 1
    assert result["verdict"] == "FAIL"
    assert result["slot_outcome"]["exit"] == 70
    assert result["slot_outcome"]["timed_out"] is False
    assert result["sigsegv"] is False
    assert result["guest_fetch_fault"] is None
    assert "non-main thread" in (artifacts / "emulator.log").read_text()


def test_failure_log_records_named_guest_fetch_fault(tmp_path):
    """#1884: the #1882 wild-branch shape is recorded as an attributed guest fetch fault."""
    import run_photoshop_smoke as smoke

    log = (
        "SIGSEGV\n"
        "  pc 0x100c32948\n"
        "  ea 0x4000291928f8\n"
        "[GUEST-FETCH-FAULT] FATAL interpreter instruction fetch of guest pc=0x291928f8 "
        "hit an unreadable host page: region=outside-RAM-DRcache-arena lr=0x291928f8 "
        "ctr=0x00000000 msr=0x0000d032 vm_shadow=0 ram=[0x00000000,+0x10000000) "
        "(guest control transfer to a PC the flat fetch cannot read; exit stays 70)\n"
    )
    result: dict[str, object] = {}
    smoke._record_failure_log(tmp_path, result, log)
    assert result["sigsegv"] is True
    assert result["guest_fetch_fault"] == {
        "pc": "0x291928f8", "region": "outside-RAM-DRcache-arena", "lr": "0x291928f8",
        "ctr": "0x00000000", "msr": "0x0000d032", "vm_shadow": False,
    }


def test_failure_path_lease_refusal_is_inconclusive_not_traceback(monkeypatch, tmp_path):
    """#1876: the report path's own refusal is a typed verdict with result.json."""
    from run_newworld_benchmark import LifecycleLeaseError, SlotRunner

    class NeverSettles(SlotRunner):
        def start(self):
            raise RuntimeError("Photoshop did not reach its default-color dialog")

        def log_text(self):
            raise LifecycleLeaseError(
                "slot wrapper did not exit within 30s after its emulator exited")

        def terminate(self):
            pass

    code, result, artifacts = _run_main_with_runner(monkeypatch, tmp_path, NeverSettles)
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert "did not exit within" in result["lease_refusal"]
    assert result["error"] == "Photoshop did not reach its default-color dialog"
    # Nothing unowned was published as this run's log.
    assert not (artifacts / "emulator.log").exists()


class _PassingRunner:
    """Shared fake for PASS-path tests; slot_outcome is the wrapper's receipt."""
    run_dir = None

    def read_scored_boot_log(self):
        return self.log_text()

    def scored_publication(self, artifacts, _result):
        from contextlib import nullcontext
        return nullcontext(artifacts)

    def vnc_port(self):
        return 5903

    def request_shutdown(self):
        pass

    def wait(self, _timeout):
        return 0

    def log_text(self):
        return PINNED + "\nclean shutdown\n"

    def slot_outcome(self):
        return {"exit": 0, "timed_out": False, "relay_exit": 0, "lease_exit_status": "0"}

    def terminate(self):
        pass


def test_record_pass_writes_uniform_verdict_and_outcome():
    """#1876 follow-up: PASS carries the same keys as the failure paths."""
    from run_photoshop_smoke import _record_pass

    result = {}
    _record_pass(_PassingRunner(), result)
    assert result == {"verdict": "PASS", "slot_outcome": {
        "exit": 0, "timed_out": False, "relay_exit": 0, "lease_exit_status": "0"}}

    class NoOutcome(_PassingRunner):
        def slot_outcome(self):
            return None   # unmeasured: omitted, never inferred

    result = {}
    _record_pass(NoOutcome(), result)
    assert result == {"verdict": "PASS"}


def test_clean_disk_pass_path_writes_verdict(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke
    from run_newworld_benchmark import SlotRunner

    class Passing(_PassingRunner, SlotRunner):
        def __init__(self, *args, **kwargs):
            SlotRunner.__init__(self, *args, **kwargs)
            self.run_dir = None

        def start(self):
            pass

        def attach_console(self, timeout=15.0, *, guarded=True):
            return FakeVnc(self.vnc_port())

    class FakeVnc:
        def __init__(self, port):
            self.port = port

        def close(self):
            pass

    monkeypatch.setattr(smoke, "wait_for_port", lambda _port: True)
    monkeypatch.setattr(smoke, "Vnc", FakeVnc)
    monkeypatch.setattr(smoke, "_capture_state", lambda *args, **kwargs: None)
    monkeypatch.setattr(smoke.drive, "_await_ready", lambda *args, **kwargs: True)
    monkeypatch.setattr(smoke.drive, "clean_shutdown", lambda _code, _log: True)
    clean = tmp_path / "clean.dsk"
    code, result, _artifacts = _run_main_with_runner(
        monkeypatch, tmp_path, Passing,
        env={"NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT": str(clean)})
    assert code == 0
    assert result["verdict"] == "PASS"
    assert result["slot_outcome"]["exit"] == 0
    assert result["clean_disk_output"] == str(clean)


def test_main_pass_path_records_pass_before_result_json():
    # The full first-launch PASS path needs a guest; pin that it uses the
    # same recorder immediately before its result.json write.
    text = Path(__import__("run_photoshop_smoke").__file__).read_text()
    marker = 'print(f"PASS: Photoshop 7.0.1 first launch'
    pass_block = text[:text.index(marker)]
    last_write = pass_block.rindex("_write_result(stage, result)")
    assert pass_block.rindex("_record_pass(runner, result)") > pass_block.rindex(
        'result["full_cache_flushes"] = log.count(')
    assert pass_block.rindex("_record_pass(runner, result)") < last_write


# --- #1898: the run is EXPECTED TO FAIL, announced without changing the verdict ---

_TRACKER = "#1898"


def _guest_exit_runner():
    """A runner whose guest has already exited: the measured FAIL of #1876."""
    from run_newworld_benchmark import LifecycleLeaseError, SlotRunner

    class GuestExited(SlotRunner):
        def start(self):
            raise LifecycleLeaseError("slot lease names an exited wrapper or emulator")

        def log_text(self):
            return "SIGSEGV\n"

        def slot_outcome(self):
            return {"exit": 70, "timed_out": False, "relay_exit": 70,
                    "lease_exit_status": "70"}

        def terminate(self):
            pass

    return GuestExited


def test_expected_failure_registry_names_tracker_and_blockers():
    from run_photoshop_smoke import EXPECTED_FAILURE

    assert EXPECTED_FAILURE == {
        "tracker": _TRACKER,
        "blockers": ["#1882", "#1897"],
        "since": "2026-09-23",
    }


def test_fail_is_still_fail_exit_1_between_expected_failure_banners(
        monkeypatch, tmp_path, capsys):
    """The banner is additive: verdict FAIL and exit 1 are exactly as measured."""
    code, result, _artifacts = _run_main_with_runner(
        monkeypatch, tmp_path, _guest_exit_runner())
    out = capsys.readouterr().out

    assert code == 1
    assert result["verdict"] == "FAIL"
    assert result["slot_outcome"]["exit"] == 70
    assert result["expected_failure"] == {
        "tracker": _TRACKER, "blockers": ["#1882", "#1897"],
        "since": "2026-09-23", "outcome": "xfail",
    }
    start = out.index("EXPECTED TO FAIL: make e2e-newworld-photoshop-vmoff")
    verdict_line = out.index("FAIL: Photoshop 7.0.1 first launch")
    end = out.index("EXPECTED FAILURE (xfail): verdict=FAIL exit=1")
    assert start < verdict_line < end
    assert "until #1882 and #1897 land" in out[:verdict_line]
    assert f"Tracker: {_TRACKER}" in out
    assert "github.com/khawkins98/NewSheep" not in out
    assert "UNEXPECTED PASS" not in out


def test_unexpected_pass_is_loud_and_still_exits_0(monkeypatch, capsys):
    import run_photoshop_smoke as smoke

    def passing(run):
        run["result"] = {"verdict": "PASS"}
        return 0

    monkeypatch.delenv("NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT", raising=False)
    monkeypatch.setattr(smoke, "_run_smoke", passing)
    assert smoke.main() == 0
    out = capsys.readouterr().out
    assert out.index("EXPECTED TO FAIL") < out.index(
        "UNEXPECTED PASS (xpass): verdict=PASS exit=0. Check #1898's exit criteria.")
    assert "EXPECTED FAILURE (xfail)" not in out


def test_pass_result_json_is_stamped_xpass_with_verdict_unchanged(tmp_path):
    from run_photoshop_smoke import EXPECTED_FAILURE, _write_result

    result = {"verdict": "PASS", "expected_failure": dict(EXPECTED_FAILURE)}
    _write_result(tmp_path, result)
    written = json.loads((tmp_path / "result.json").read_text())
    assert written["verdict"] == "PASS"
    assert written["expected_failure"]["outcome"] == "xpass"


def test_inconclusive_is_not_counted_as_the_expected_failure(
        monkeypatch, tmp_path, capsys):
    from run_newworld_benchmark import LifecycleLeaseError, SlotRunner

    class NeverSettles(SlotRunner):
        def start(self):
            raise RuntimeError("Photoshop did not reach its default-color dialog")

        def log_text(self):
            raise LifecycleLeaseError("slot wrapper did not exit within 30s")

        def terminate(self):
            pass

    code, result, _artifacts = _run_main_with_runner(monkeypatch, tmp_path, NeverSettles)
    out = capsys.readouterr().out
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert result["expected_failure"]["outcome"] == "inconclusive"
    assert "NO PREDICTION CHECKED (inconclusive): verdict=INCONCLUSIVE exit=4" in out
    assert "EXPECTED FAILURE (xfail)" not in out


def test_setup_refusal_before_the_guest_is_not_an_expected_failure(
        monkeypatch, tmp_path, capsys):
    import run_photoshop_smoke as smoke

    monkeypatch.delenv("NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT", raising=False)
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(tmp_path / "absent.dsk"))
    assert smoke.main() == 1
    out = capsys.readouterr().out
    assert "FAIL: Photoshop source disk is absent" in out
    assert "NO PREDICTION CHECKED (no-verdict): verdict=None exit=1" in out
    assert "EXPECTED FAILURE (xfail)" not in out


def test_clean_disk_preparation_carries_no_expected_failure(monkeypatch, tmp_path, capsys):
    """Disk prep never launches Photoshop, so the first-launch prediction does not apply."""
    import run_photoshop_smoke as smoke
    from run_newworld_benchmark import SlotRunner

    class Passing(_PassingRunner, SlotRunner):
        def __init__(self, *args, **kwargs):
            SlotRunner.__init__(self, *args, **kwargs)
            self.run_dir = None

        def start(self):
            pass

        def attach_console(self, timeout=15.0, *, guarded=True):
            return FakeVnc(self.vnc_port())

    class FakeVnc:
        def __init__(self, port):
            self.port = port

        def close(self):
            pass

    monkeypatch.setattr(smoke, "wait_for_port", lambda _port: True)
    monkeypatch.setattr(smoke, "Vnc", FakeVnc)
    monkeypatch.setattr(smoke, "_capture_state", lambda *args, **kwargs: None)
    monkeypatch.setattr(smoke.drive, "_await_ready", lambda *args, **kwargs: True)
    monkeypatch.setattr(smoke.drive, "clean_shutdown", lambda _code, _log: True)
    code, result, _artifacts = _run_main_with_runner(
        monkeypatch, tmp_path, Passing,
        env={"NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT": str(tmp_path / "clean.dsk")})
    assert code == 0
    assert result["verdict"] == "PASS"
    assert "expected_failure" not in result
    assert "EXPECTED TO FAIL" not in capsys.readouterr().out


def test_retiring_the_registry_entry_removes_banner_and_field_only(
        monkeypatch, tmp_path, capsys):
    """Setting EXPECTED_FAILURE = None is the whole removal; the FAIL is unchanged."""
    import run_photoshop_smoke as smoke

    monkeypatch.setattr(smoke, "EXPECTED_FAILURE", None)
    code, result, _artifacts = _run_main_with_runner(
        monkeypatch, tmp_path, _guest_exit_runner())
    out = capsys.readouterr().out
    assert code == 1
    assert result["verdict"] == "FAIL"
    assert "expected_failure" not in result
    assert "EXPECTED" not in out
    assert "#1898" not in out


def _make_recipe(makefile: str, target: str) -> str:
    lines = makefile.splitlines()
    start = lines.index(next(l for l in lines if l.startswith(f"{target}:")))
    body = []
    for line in lines[start + 1:]:
        if not line.startswith("\t"):
            break
        body.append(line)
    return "\n".join(body)


def test_default_make_target_is_coherent_vmon_lifecycle_under_shared_admission():
    """Use the supported VM-on route with its creator and shared boot admission."""
    import run_photoshop_smoke as smoke
    makefile = read_makefile_text(smoke.HERE.parent / "Makefile")
    default = _make_recipe(makefile, "e2e-newworld-photoshop")
    assert "run_photoshop_smoke.py --coherent-vmon --native-nvram $(NATIVE_NVRAM)" in default
    assert "NS_E2E_PHOTOSHOP_VMON" not in default
    assert "NS_E2E_PHOTOSHOP_PROCESS_CENSUS" not in default
    assert "NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT" not in default
    prereqs = next(line for line in makefile.splitlines() if line.startswith("e2e-newworld-photoshop:"))
    assert "$(NS_NVRAM_CREATOR_PREREQ)" in prereqs
    assert "$(NS_E2E_ADMIT)" in default  # the shared-admission macro (#2302)
    assert "ns-boot-lock.sh shared" in makefile.split("NS_E2E_ADMIT =", 1)[1].splitlines()[0]
    vmoff = _make_recipe(makefile, "e2e-newworld-photoshop-vmoff")
    assert "NS_E2E_PHOTOSHOP_VMON=0" in vmoff
    assert "ns-boot-lock.sh" not in vmoff and "NS_E2E_ADMIT" not in vmoff
    # The benchmark A/B targets keep their VM-off baselines.
    for target in ("e2e-newworld-photoshop-aa", "e2e-newworld-photoshop-ab"):
        recipe = _make_recipe(makefile, target)
        assert "NS_E2E_PHOTOSHOP_VMON" not in recipe
        assert "--coherent-vmon" not in recipe


def test_post_ready_dserr_reads_only_real_errors_after_ready():
    import run_photoshop_smoke as smoke
    pre = "[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=0002\n"
    ready = "[READY] desktop settled frontApp='Finder' (200.0s)\n"
    init = "[UI-AUTH] AF0-LIVE t_ms=192503 phase=1 from=ffff to=0000\n"
    err = "[UI-AUTH] AF0-LIVE t_ms=271153 phase=1 from=0000 to=0002\n"
    assert smoke._post_ready_dserr(pre + ready + init) is None   # pre-READY error ignored
    assert smoke._post_ready_dserr(ready + init + err) == "0002"
    assert smoke._post_ready_dserr(init) is None                  # no READY yet


def test_restoration_timeout_is_inconclusive_unless_the_log_shows_a_guest_error(monkeypatch):
    """#2314: an expired readiness bound with a clean guest record is censored."""
    import run_photoshop_smoke as smoke
    ready = "[READY] desktop settled frontApp='Finder' (393.1s)\n"

    class Runner:
        log = ready

        def log_text(self):
            return self.log

        def verify(self, **_kwargs):
            pass

    runner = Runner()
    with pytest.raises(smoke.ReadinessUnmeasured, match="restoration not observed"):
        smoke._vmon_wait_actionable_desktop(runner, None, Path("."), time.monotonic() - 1)
    runner.log = ready + "[UI-AUTH] AF0-LIVE t_ms=300000 phase=1 from=0000 to=000a\n"
    with pytest.raises(RuntimeError, match="DSErrCode changed") as caught:
        smoke._vmon_wait_actionable_desktop(runner, None, Path("."), time.monotonic() - 1)
    assert not isinstance(caught.value, smoke.ReadinessUnmeasured)


def test_readiness_timeout_scores_inconclusive_exit_4(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke
    from run_newworld_benchmark import SlotRunner

    class SlowDesktop(SlotRunner):
        def start(self):
            raise smoke.ReadinessUnmeasured("rendered Finder desktop did not stabilize within 360s")

        def log_text(self):
            return ""

        def terminate(self):
            pass

    code, result, _artifacts = _run_main_with_runner(monkeypatch, tmp_path, SlowDesktop)
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert "did not stabilize" in result["readiness_timeout"]


def _indexing_progress_snapshot():
    bounds = {"left": 10, "top": 50, "right": 286, "bottom": 166}
    return {
        "sysVersion": "9.2.2", "modalActive": False, "frontWindowIndex": 0,
        "dserrCode": {"status": "readable", "valueHex": "0000"},
        "menuBar": {"menus": [{"title": "Apple", "role": "apple",
                               "items": [{"index": 1, "text": "About Find by Content Indexing"}]}]},
        "windows": [{"index": 0, "title": "Indexing Progress", "windowClass": "dialog",
                     "visible": True, "active": True, "isDialog": True, "wdefVariant": 0,
                     "contentBounds": bounds, "structBounds": bounds,
                     "items": [{"index": 1, "type": "button", "text": "Cancel", "rect": bounds},
                               {"index": 2, "type": "control", "text": "Progress bar", "rect": bounds}]}],
    }


def test_indexing_progress_wait_requires_observed_identity_and_shape():
    import copy
    import run_photoshop_smoke as smoke
    data = _indexing_progress_snapshot()
    assert smoke._vmon_indexing_progress(Snapshot(data))
    for mutate in (
        lambda d: d.update(sysVersion="8.6"),
        lambda d: d.update(modalActive=True),
        lambda d: d["menuBar"]["menus"][0]["items"][0].update(text="About Finder"),
        lambda d: d["windows"][0].update(title="Unexpected alert"),
        lambda d: d["windows"][0].update(active=False),
        lambda d: d["windows"][0].update(suspect=True),
        lambda d: d["windows"][0].update(wdefVariant=1),
        lambda d: d["windows"][0]["items"].pop(),
        lambda d: d["windows"].append({**d["windows"][0], "index": 1}),
    ):
        changed = copy.deepcopy(data)
        mutate(changed)
        assert not smoke._vmon_indexing_progress(Snapshot(changed))


def test_indexing_progress_wait_keeps_deadline_and_guest_error_gate(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke
    clock = LaunchEvidenceClock()
    monkeypatch.setattr(smoke.time, "monotonic", clock.monotonic)
    monkeypatch.setattr(smoke.time, "sleep", clock.sleep)
    monkeypatch.setattr(smoke, "_vmon_restoration_seen", lambda _log: True)
    data = _indexing_progress_snapshot()
    monkeypatch.setattr(smoke.uidump, "snapshot", lambda *_args, **_kwargs: Snapshot(data))
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **_kwargs: None,
                             log_text=lambda: "[READY]\n")
    vnc = FakeVnc()
    with pytest.raises(smoke.ReadinessUnmeasured):
        smoke._vmon_wait_actionable_desktop(runner, vnc, tmp_path, 1.0)
    assert clock.now == 1.0
    assert not vnc.events  # Passive waiting does not click Cancel or send Cmd-W.
    assert json.loads((tmp_path / "00-vmon-startup-indexing.json").read_text()) == data
    data["dserrCode"]["valueHex"] = "0002"
    with pytest.raises(RuntimeError, match="DSErrCode changed"):
        smoke._vmon_wait_actionable_desktop(runner, vnc, tmp_path, 2.0)
    assert clock.now == 1.0
    data["dserrCode"]["valueHex"] = "0000"
    data["windows"][0]["title"] = "Unexpected alert"
    with pytest.raises(RuntimeError, match="dialog blocked"):
        smoke._vmon_wait_actionable_desktop(runner, vnc, tmp_path, 2.0)
    assert not vnc.events


@pytest.mark.parametrize("entries", [
    [],
    ["NS_M18_NK_WINDOW_GUARD=1"],
    ["NS_M18_NK_WINDOW_GUARD=1", "NS_EXIT_RAMDUMP=/private/ram.bin",
     "NS_M18_2337_SHUTDOWN_HISTORY=1"],
])
def test_witness_main_constructs_real_slot_command_and_records_applied(
        tmp_path, monkeypatch, entries):
    import run_newworld_benchmark as benchmark

    commands = []

    class Captured(Exception):
        pass

    def capture(command, **_kwargs):
        commands.append(command)
        raise Captured()

    class NoGuest(benchmark.SlotRunner):
        def start(self):
            try:
                super().start()
            except Captured:
                pass

        def launch_metadata(self):
            command = commands[-1]
            return {"profile": self.profile, "env": " ".join(
                command[index + 1] for index, arg in enumerate(command) if arg == "--env")}

        def vnc_port(self):
            return 0  # Stop before guest/VNC work; command construction was real.

        def attach_console(self, *_args, **_kwargs):
            raise RuntimeError("emulator did not expose VNC during boot")

        def report_log(self, *_args, **_kwargs):
            return None

        def terminate(self):
            pass

    monkeypatch.setattr(benchmark.subprocess, "Popen", capture)
    monkeypatch.setenv("NS_M18_2337_SHUTDOWN_HISTORY", "ambient-must-not-forward")
    code, result, _ = _run_main_with_runner(monkeypatch, tmp_path, NoGuest, {
        "NS_E2E_PHOTOSHOP_VMON": "0",
        "NS_E2E_WITNESS_ENVS": json.dumps(entries),
        "NS_E2E_TREATMENT_ENV": "NS_JIT_NO_CHAIN",
        "NS_E2E_TREATMENT_VALUE": "1",
    })
    assert code == 1 and result["error"] == "emulator did not expose VNC during boot"
    command = commands[0]
    overlays = [command[index + 1] for index, arg in enumerate(command) if arg == "--env"]
    assert overlays.count("NS_JIT_NO_CHAIN=1") == 1
    assert "NS_M18_2337_SHUTDOWN_HISTORY=ambient-must-not-forward" not in overlays
    for entry in entries:
        assert overlays.count(entry) == 1
    assert result["treatment"] == {"name": "NS_JIT_NO_CHAIN", "value": "1"}
    requested = [dict(zip(("name", "value"), entry.split("=", 1))) for entry in entries]
    assert result["witnesses_requested"] == requested
    if entries:
        provenance = result["witness_provenance"]
        assert provenance["applied"] == requested
        assert provenance["launch_env"].split() == overlays
    else:
        assert "witness_provenance" not in result


@pytest.mark.parametrize("raw", [
    "not-json", '{}', '"NS_EXIT_RAMDUMP=x"', '[1]', '["NS_EXIT_RAMDUMP"]',
    '["BAD-NAME=1"]', '["NS_EXIT_RAMDUMP="]', '["NS_EXIT_RAMDUMP=a b"]',
    '["NS_EXIT_RAMDUMP=a;b NS_USE_JIT=0"]', '["NS_EXIT_RAMDUMP=\\u0000"]',
    '["NS_EXIT_RAMDUMP=__UNSET__"]',
    '["NS_EXIT_RAMDUMP=x", "NS_EXIT_RAMDUMP=x"]',
    '["NS_EXIT_RAMDUMP=x", "NS_EXIT_RAMDUMP=y"]',
    '["NS_EXIT_RAMDUMP=x", "NS_EXIT_RAMDUMP=y", "NS_EXIT_RAMDUMP=z", "NS_EXIT_RAMDUMP=w"]',
    '["NS_E2E_TREATMENT_ENV=NS_USE_JIT"]', '["NS_M18_GUEST_VM_OFF=1"]',
    '["NS_UI_DUMP_DIR=x"]', '["NS_SLOT_BINARY=x"]', '["NS_TIME_SCALE=2"]',
    '["NS_M18_ATA_IMAGE=x"]', '["NS_JIT_NO_CHAIN=1"]',
])
def test_invalid_witness_main_refuses_before_clone_or_slot(tmp_path, monkeypatch, raw):
    class NeverStarted:
        def __init__(self, *_args, **_kwargs):
            pytest.fail("invalid witnesses reached SlotRunner")

    code, result, _ = _run_main_with_runner(monkeypatch, tmp_path, NeverStarted, {
        "NS_E2E_PHOTOSHOP_VMON": "0", "NS_E2E_WITNESS_ENVS": raw,
        "NS_E2E_TREATMENT_ENV": "", "NS_E2E_TREATMENT_VALUE": "",
    }, forbid_clone=True)
    assert code == 1
    assert "witness" in result["error"]
    assert "witness_provenance" not in result


@pytest.mark.parametrize("treatment_value", ["1", "0", "__UNSET__"])
def test_witness_cannot_own_treatment_even_when_values_agree(monkeypatch, treatment_value):
    import run_photoshop_smoke as smoke
    monkeypatch.setenv("NS_E2E_WITNESS_ENVS", '["NS_M18_NK_WINDOW_GUARD=1"]')
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_M18_NK_WINDOW_GUARD")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", treatment_value)
    with pytest.raises(RuntimeError, match="conflicting or duplicate owner"):
        smoke._witness_overlays({})


def test_witness_cannot_overwrite_runner_overlay(monkeypatch):
    import run_photoshop_smoke as smoke
    monkeypatch.setenv("NS_E2E_WITNESS_ENVS", '["NS_EXIT_RAMDUMP=x"]')
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "")
    with pytest.raises(RuntimeError, match="conflicting or duplicate owner"):
        smoke._witness_overlays({"NS_EXIT_RAMDUMP": "existing"})


@pytest.mark.parametrize("launch_env", [
    "", "NS_EXIT_RAMDUMP=wrong", "NS_EXIT_RAMDUMP=x NS_EXIT_RAMDUMP=x",
    "NS_EXIT_RAMDUMP=x NS_JIT_NO_CHAIN=wrong",
])
def test_witness_provenance_refuses_omitted_changed_or_duplicate_launch(monkeypatch, launch_env):
    import run_photoshop_smoke as smoke
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_JIT_NO_CHAIN")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "1")
    result = {}
    runner = SimpleNamespace(launch_metadata=lambda: {"env": launch_env})
    with pytest.raises(RuntimeError, match="witness|treatment"):
        smoke._record_witness_provenance(runner, {"NS_EXIT_RAMDUMP": "x"}, result)
    assert "witness_provenance" not in result


@pytest.mark.parametrize("raw", ["", "[]"])
def test_empty_witness_compatibility(monkeypatch, raw):
    import run_photoshop_smoke as smoke
    monkeypatch.setenv("NS_E2E_WITNESS_ENVS", raw)
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "")
    assert smoke._witness_overlays({}) == {}


def test_treatment_collision_main_refuses_before_clone_or_slot(tmp_path, monkeypatch):
    import run_newworld_benchmark as benchmark

    def never_launch(*_args, **_kwargs):
        pytest.fail("conflicting overlay reached process launch")

    monkeypatch.setattr(benchmark.subprocess, "Popen", never_launch)
    code, result, _ = _run_main_with_runner(monkeypatch, tmp_path, benchmark.SlotRunner, {
        "NS_E2E_PHOTOSHOP_VMON": "0",
        "NS_E2E_WITNESS_ENVS": '["NS_EXIT_RAMDUMP=x"]',
        "NS_E2E_TREATMENT_ENV": "NS_EXIT_RAMDUMP", "NS_E2E_TREATMENT_VALUE": "x",
    }, forbid_clone=True)
    assert code == 1 and "conflicting or duplicate owner" in result["error"]
    assert "witness_provenance" not in result


@pytest.mark.parametrize("raw", ['["NS_EXIT_RAMDUMP=x"]', '[]'])
def test_witness_preserves_observer_free_scored_child_contract(monkeypatch, raw):
    import run_photoshop_smoke as smoke
    monkeypatch.setenv(smoke.WITNESS_ENV, raw)
    monkeypatch.setenv(smoke.REQUIRE_HEARTBEAT_QUIET_ENV, "1")
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "")
    if raw == '[]':
        assert smoke._witness_overlays({}) == {}
    else:
        with pytest.raises(RuntimeError, match="scored heartbeat-quiet"):
            smoke._witness_overlays({})


def test_filter_fixture_path_is_neutral_and_overridable(monkeypatch):
    """#2527: no maintainer-specific default; the guest walk follows whatever path is configured."""
    import generate_photoshop_filter_fixture as fixture

    monkeypatch.delenv(fixture.FIXTURE_ENV, raising=False)
    default = fixture.fixture_path()
    assert default == fixture.NEUTRAL_DEFAULT
    assert str(default).startswith("/Users/Shared/")
    assert fixture.guest_walk(default) == (
        "Unix", "Users", "Shared", "NewSheep", "Photoshop Bench", "NewSheep Filter Bench.tif")

    monkeypatch.setenv(fixture.FIXTURE_ENV, "/Volumes/Bench/ps.tif")
    assert fixture.guest_walk(fixture.fixture_path()) == ("Unix", "Volumes", "Bench", "ps.tif")
    monkeypatch.setenv(fixture.FIXTURE_ENV, "relative.tif")
    with pytest.raises(ValueError):
        fixture.fixture_path()
    with pytest.raises(ValueError):
        fixture.guest_walk(Path("/Users/me/.hidden/x.tif"))


@pytest.mark.parametrize("phase", ["input-drag", "input-type", "pointer-park", "capture", "ocr"])
def test_unsharp_interruption_retains_active_phase_and_original_exception(
        tmp_path, monkeypatch, phase):
    import run_photoshop_smoke as smoke
    vnc, configure = _drive_unsharp(
        monkeypatch, tmp_path, [_ocr_text(threshold=""), _ocr_text()])
    failure = TimeoutError(f"interrupted {phase}")
    observations = 0

    def fail(*_args, **_kwargs):
        checkpoint = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
        assert checkpoint["diagnostics"]["operations"][-1]["phase"] == phase
        assert checkpoint["diagnostics"]["operations"][-1]["status"] == "IN_PROGRESS"
        raise failure

    if phase == "input-drag":
        monkeypatch.setattr(vnc, "held_drag", fail)
    elif phase == "input-type":
        monkeypatch.setattr(vnc, "type_text", fail)
    elif phase == "pointer-park":
        monkeypatch.setattr(vnc, "move", fail)
    elif phase == "capture":
        monkeypatch.setattr(vnc, "capture", fail)
    else:
        def read(*args, **kwargs):
            nonlocal observations
            observations += 1
            return _ocr_text(threshold="") if observations == 1 else fail()
        monkeypatch.setattr(smoke.ocr, "read", read)

    with pytest.raises(TimeoutError) as caught:
        configure()
    assert caught.value is failure
    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    diagnostic = evidence["diagnostics"]
    assert evidence["matched"] is None
    assert len(evidence["samples"]) == (1 if phase == "ocr" else 0)
    assert diagnostic["status"] == "INTERRUPTED"
    assert diagnostic["error"] == f"TimeoutError: interrupted {phase}"
    assert diagnostic["operations"][-1]["phase"] == phase
    assert diagnostic["operations"][-1]["status"] == "INTERRUPTED"
    assert diagnostic["operations"][-1]["elapsed_s"] >= 0
    assert diagnostic["elapsed_s"] >= 0
    assert diagnostic["remaining_slot_s"] == "UNMEASURED"
    assert not (tmp_path / "08-unsharp-configured.png").exists()


def test_unsharp_inconsistent_geometry_refuses_before_input(tmp_path, monkeypatch):
    from PIL import Image
    from sse2e import ocr
    vnc, _configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text()])
    vnc._client = SimpleNamespace(protocol=SimpleNamespace(width=800, height=600))
    vnc._guest_geometry = (640, 480)
    from sse2e.vnc import map_display_axis
    vnc.canvas_point = lambda x, y: (
        map_display_axis(x, 640, 800), map_display_axis(y, 480, 600))
    original_capture = vnc.capture

    def capture(path):
        original_capture(path)
        Image.new("RGB", (640, 480)).save(path)
    monkeypatch.setattr(vnc, "capture", capture)
    snap = _unsharp_snapshot()
    snap.raw["screen"] = {"width": 640, "height": 480}
    verified = []
    guard = SimpleNamespace(
        verify=lambda: verified.append(True),
        identity=SimpleNamespace(to_dict=lambda: {"lease": "fixture", "start": 123}))
    runner = SimpleNamespace(guard=guard, timeout=360)
    with pytest.raises(ocr.OcrUnmeasured, match="matching unscaled"):
        _configure_unsharp_settings(vnc, snap, tmp_path, runner=runner)
    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    diagnostic = evidence["diagnostics"]
    assert diagnostic["status"] == "INTERRUPTED"
    assert diagnostic["configured_slot_timeout_s"] == 360
    assert diagnostic["slot_deadline"].startswith("UNMEASURED:")
    assert diagnostic["lease"]["status"] == "AUTHENTICATED_AT_SETTINGS_ENTRY"
    assert verified == [True]
    assert diagnostic["guest_screen"] == {"width": 640, "height": 480}
    assert diagnostic["operations"] == []
    assert vnc.events == []


def test_unsharp_lossless_dialog_crop_is_bound_to_its_full_frame(tmp_path, monkeypatch):
    from PIL import Image
    import run_photoshop_smoke as smoke
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text()])
    source = Image.new("RGB", (640, 480), (23, 41, 67))
    source.putpixel((158, 58), (1, 2, 3))
    source.putpixel((479, 450), (251, 252, 253))
    captured_bytes = {}

    def capture(path):
        vnc.events.append(("capture", path))
        source.save(path)
        captured_bytes[Path(path).name] = Path(path).read_bytes()

    reads = []
    def read(path, *, psm):
        reads.append((Path(path), psm))
        assert Path(path).name.endswith("-dialog.png")
        with Image.open(path) as cropped:
            assert cropped.size == (322, 393)
            assert cropped.tobytes() == source.crop((158, 58, 480, 451)).tobytes()
        return _ocr_text()

    monkeypatch.setattr(vnc, "capture", capture)
    monkeypatch.setattr(smoke.ocr, "read", read)
    assert configure() == {"amount": "50", "radius": "1.0", "threshold": "0"}
    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    sample = evidence["matched"]
    assert sample["crop_bounds"] == [158, 58, 480, 451]
    assert sample["crop"] == reads[0][0].name
    assert reads[0][1] == 11
    assert (tmp_path / sample["frame"]).read_bytes() == captured_bytes[sample["frame"]]
    assert (tmp_path / "08-unsharp-configured.png").read_bytes() == captured_bytes[sample["frame"]]


def test_unsharp_parks_once_after_edits_and_keeps_sample_windows_input_free(tmp_path, monkeypatch):
    blank = [_ocr_text(threshold="")] * (UNSHARP_SAMPLE_FRAMES * 2)
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, blank + [_ocr_text()])
    configure()
    parks = [index for index, event in enumerate(vnc.events) if event[0] == "move"]
    assert len(parks) == UNSHARP_ATTEMPTS
    for attempt, index in enumerate(parks):
        assert vnc.events[index] == ("move", 472, 443, 3.0)
        assert vnc.events[index - 1][0:2] == ("type", "0")
        end = parks[attempt + 1] if attempt + 1 < len(parks) else len(vnc.events)
        sampling = vnc.events[index + 1:end]
        captures = [i for i, event in enumerate(sampling) if event[0] == "capture"]
        assert len(captures) == (UNSHARP_SAMPLE_FRAMES if attempt < 2 else 1)
        assert all(event[0] == "capture" for event in sampling[:captures[-1] + 1])


@pytest.mark.parametrize("bad", ["missing-screen", "null-screen", "list-screen", "bool-width", "zero-height", "outside-dialog",
                                      "parking-on-threshold",
                                      "fields-outside", "missing-protocol", "declared-mismatch",
                                      "nonidentity-parking"])
def test_unsharp_geometry_refuses_before_any_input(tmp_path, monkeypatch, bad):
    from sse2e import ocr
    vnc, _configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text()])
    snap = _unsharp_snapshot()
    if bad == "missing-screen":
        del snap.raw["screen"]
    elif bad == "null-screen":
        snap.raw["screen"] = None
    elif bad == "list-screen":
        snap.raw["screen"] = [640, 480]
    elif bad == "bool-width":
        snap.raw["screen"]["width"] = True
    elif bad == "zero-height":
        snap.raw["screen"]["height"] = 0
    elif bad == "outside-dialog":
        snap.windows[0].content_bounds.right = 641
    elif bad == "parking-on-threshold":
        snap.windows[0].content_bounds.right = 278
        snap.windows[0].content_bounds.bottom = 421
    elif bad == "fields-outside":
        snap.windows[0].content_bounds.bottom = 350
    elif bad == "missing-protocol":
        vnc._client.protocol.width = None
    elif bad == "declared-mismatch":
        vnc._guest_geometry = (800, 600)
    else:
        vnc.canvas_point = lambda x, y: (x + 1, y)
    with pytest.raises(ocr.OcrUnmeasured):
        _configure_unsharp_settings(vnc, snap, tmp_path)
    assert vnc.events == []


def test_unsharp_qualified_layout_allows_translation(tmp_path, monkeypatch):
    vnc, _configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text()])
    raw = _unsharp_snapshot().raw
    raw["windows"][0]["contentBounds"] = {"left": 10, "top": 20, "right": 332, "bottom": 413}
    assert _configure_unsharp_settings(vnc, Snapshot(raw), tmp_path) == {
        "amount": "50", "radius": "1.0", "threshold": "0"}
    assert _drags(vnc) == [(126, 284, 94, 284), (126, 329, 94, 329), (126, 375, 94, 375)]
    assert [event for event in vnc.events if event[0] == "move"] == [("move", 324, 405, 3.0)]
    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    assert evidence["matched"]["crop_bounds"] == [10, 20, 332, 413]


def test_unsharp_mismatched_capture_never_reaches_crop_or_ocr(tmp_path, monkeypatch):
    from PIL import Image
    import run_photoshop_smoke as smoke
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text()])
    def capture(path):
        vnc.events.append(("capture", path))
        Image.new("RGB", (800, 600)).save(path)
    monkeypatch.setattr(vnc, "capture", capture)
    monkeypatch.setattr(smoke.ocr, "read", lambda *_args, **_kwargs: pytest.fail("OCR on mismatched frame"))
    with pytest.raises(smoke.ocr.OcrUnmeasured, match="captured frame disagreed"):
        configure()
    assert len(_captures(vnc)) == 1
    assert not list(tmp_path.glob("*-dialog.png"))
    assert not (tmp_path / "08-unsharp-configured.png").exists()


def test_unsharp_partial_write_failure_does_not_mask_input_error(tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text()])
    failure = TimeoutError("input failed")
    def fail_input(*_args):
        raise failure
    def fail_write(*_args, **_kwargs):
        raise OSError("diagnostic disk full")
    monkeypatch.setattr(vnc, "held_drag", fail_input)
    monkeypatch.setattr(smoke, "_write_unsharp_sampling_evidence", fail_write)
    with pytest.raises(TimeoutError) as caught:
        configure()
    assert caught.value is failure


def test_unsharp_unverified_lease_stays_unmeasured(tmp_path, monkeypatch):
    vnc, _configure = _drive_unsharp(monkeypatch, tmp_path, [_ocr_text()])
    def refuse():
        raise RuntimeError("lease no longer matches")
    runner = SimpleNamespace(timeout=360, guard=SimpleNamespace(verify=refuse))
    assert _configure_unsharp_settings(vnc, _unsharp_snapshot(), tmp_path, runner=runner)
    diagnostic = json.loads(
        (tmp_path / "08-unsharp-settings-sampling.json").read_text())["diagnostics"]
    assert diagnostic["lease"] == "UNMEASURED: RuntimeError: lease no longer matches"
    assert diagnostic["remaining_slot_s"] == "UNMEASURED"


def test_unsharp_cross_frame_partial_matches_still_do_not_pass(tmp_path, monkeypatch):
    from sse2e import ocr
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [
        _ocr_text(threshold=""), _ocr_text(amount="")])
    with pytest.raises(ocr.OcrUnmeasured, match="did not normalize"):
        configure()
    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    assert evidence["matched"] is None
    assert len(evidence["samples"]) == UNSHARP_ATTEMPTS * UNSHARP_SAMPLE_FRAMES
    assert len(evidence["diagnostics"]["operations"]) <= 113
    assert not (tmp_path / "08-unsharp-configured.png").exists()


def test_unsharp_removing_interruption_persistence_is_detected(tmp_path, monkeypatch):
    import inspect
    import run_photoshop_smoke as smoke
    source = inspect.getsource(smoke._configure_unsharp_settings)
    before = "persist_partial()  # Also keep partials when settings never finish."
    assert source.count(before) == 1
    namespace = {}
    exec(compile(source.replace(before, "pass  # persistence-removal mutant"),
                 "<unsharp-persistence-mutant>", "exec"), smoke.__dict__, namespace)
    vnc = FakeVnc()
    def fail(*_args):
        raise TimeoutError("fixture interruption")
    monkeypatch.setattr(vnc, "held_drag", fail)
    with pytest.raises(TimeoutError):
        namespace["_configure_unsharp_settings"](vnc, _unsharp_snapshot(), tmp_path)
    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    # The real interruption oracle above requires the terminal interrupted state;
    # dropping finally leaves an earlier checkpoint, so that assertion fails.
    with pytest.raises(AssertionError):
        assert evidence["diagnostics"]["status"] == "INTERRUPTED"


def test_unsharp_checkpoint_write_interruption_preserves_previous_json(tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke
    smoke._write_unsharp_sampling_evidence(
        tmp_path, {"threshold": "0"}, [{"observed": {"threshold": ""}}], None)
    destination = tmp_path / "08-unsharp-settings-sampling.json"
    previous = destination.read_bytes()
    write_text = Path.write_text
    failure = OSError("interrupted checkpoint write")
    def torn_write(path, text, *args, **kwargs):
        if path.name.endswith(".json.partial"):
            write_text(path, '{"incomplete":')
            raise failure
        return write_text(path, text, *args, **kwargs)
    monkeypatch.setattr(Path, "write_text", torn_write)
    with pytest.raises(OSError) as caught:
        smoke._write_unsharp_sampling_evidence(
            tmp_path, {"threshold": "0"}, [{"observed": {"threshold": "0"}}], None)
    assert caught.value is failure
    assert destination.read_bytes() == previous
    assert json.loads(previous)["samples"][0]["observed"]["threshold"] == ""


@pytest.fixture
def private_tiff_request(tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke
    root = tmp_path / "private tiff"
    fixture = root / "NewSheep Filter Bench.tif"
    monkeypatch.setenv(smoke.PRIVATE_TIFF_ROOT_ENV, str(root))
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_FIXTURE", str(fixture))
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_FILTER", "1")
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_USE", "1")
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT", raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_FILTER_INSPECT", raising=False)
    monkeypatch.setattr(smoke, "PROFILE", "newworld-native-product-v0228")
    monkeypatch.setattr(smoke, "FILTER_FIXTURE_HOST", fixture)
    return smoke, root, fixture


def test_private_tiff_owned_root_seal_and_relative_walk(private_tiff_request):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    assert root.stat().st_mode & 0o777 == 0o700
    assert record["status"] == "REQUESTED"
    payload = b"unchanged generated TIFF stand-in"
    fixture.write_bytes(payload)
    smoke._seal_private_tiff(record)
    assert fixture.read_bytes() == payload
    assert record["fixture_sha256"] == smoke.file_sha256(fixture)
    assert record["fixture_bytes"] == len(payload)
    assert smoke._private_tiff_engine_args(record) == ("--extfs", str(root))
    assert smoke._private_tiff_walk(record) == ("Unix", fixture.name)
    assert record["post_run_clone"].startswith("UNMEASURED:")


@pytest.mark.parametrize("bad", ["existing", "relative", "symlink-root", "symlink-parent",
                               "outside", "basename", "vm-on", "profile", "not-filter",
                               "clean-prep", "inspect"])
def test_private_tiff_rejects_unowned_or_wrong_arm_before_launch(
        private_tiff_request, tmp_path, monkeypatch, bad):
    smoke, root, fixture = private_tiff_request
    if bad == "existing":
        root.mkdir()
    elif bad == "relative":
        monkeypatch.setenv(smoke.PRIVATE_TIFF_ROOT_ENV, "relative")
    elif bad == "symlink-root":
        actual = tmp_path / "other"
        actual.mkdir()
        root.symlink_to(actual, target_is_directory=True)
    elif bad == "symlink-parent":
        actual = tmp_path / "other"
        actual.mkdir()
        link = tmp_path / "alias"
        link.symlink_to(actual, target_is_directory=True)
        monkeypatch.setenv(smoke.PRIVATE_TIFF_ROOT_ENV, str(link / "new"))
    elif bad == "outside":
        monkeypatch.setattr(smoke, "FILTER_FIXTURE_HOST", tmp_path / fixture.name)
    elif bad == "basename":
        monkeypatch.setattr(smoke, "FILTER_FIXTURE_HOST", root / "Other.tif")
    elif bad == "profile":
        monkeypatch.setattr(smoke, "PROFILE", "newworld-e2e-v0228")
    elif bad == "not-filter":
        monkeypatch.setenv("NS_E2E_PHOTOSHOP_FILTER", "0")
    elif bad == "clean-prep":
        monkeypatch.setenv("NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT", str(tmp_path / "clean.dsk"))
    elif bad == "inspect":
        monkeypatch.setenv("NS_E2E_PHOTOSHOP_FILTER_INSPECT", "1")
    with pytest.raises(RuntimeError):
        smoke._prepare_private_tiff_root(vmon=bad == "vm-on")
    if bad not in ("existing", "symlink-root"):
        assert not root.exists()


@pytest.mark.parametrize("bad", ["fixture-symlink", "root-replaced", "extra-file",
                               "too-big", "hardlink"])
def test_private_tiff_seal_rejects_changed_ownership(private_tiff_request, tmp_path, bad):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    if bad == "root-replaced":
        root.rename(tmp_path / "original")
        root.mkdir(mode=0o700)
    if bad == "fixture-symlink":
        target = tmp_path / "foreign"
        target.write_bytes(b"must stay unchanged")
        fixture.symlink_to(target)
    else:
        fixture.write_bytes(b"generated")
    if bad == "extra-file":
        (root / "other").touch()
    elif bad == "too-big":
        with fixture.open("r+b") as handle:
            handle.truncate(smoke.PRIVATE_TIFF_MAX_BYTES + 1)
    elif bad == "hardlink":
        (tmp_path / "second-link").hardlink_to(fixture)
    with pytest.raises(RuntimeError, match="ownership/containment/size"):
        smoke._seal_private_tiff(record)


def _private_tiff_launch_fixture(smoke, record, monkeypatch):
    import shlex
    launch = {"profile": "newworld-native-product-v0228", "timeout": "360",
              "env": "NS_UI_FOREGROUND_SNAPSHOT=1 NS_UI_DIALOG_TEXT=1",
              "args": shlex.join(["--mousebus", "adb", "--noclipboard", "true",
                                  "--extfs", record["root"]])}
    monkeypatch.setattr(smoke, "_validate_provenance",
                        lambda _runner: (Path("/fixture/engine"), {"binary_sha256": "seal"}, launch))
    return launch


@pytest.mark.parametrize("bad", [None, "wrong-root", "duplicate-root", "profile", "timeout",
                                      "missing-foreground", "disabled-foreground", "duplicate-foreground",
    "missing-dialog-text", "disabled-dialog-text", "duplicate-dialog-text"])
def test_private_tiff_binds_exact_real_launch_argv(private_tiff_request, monkeypatch, bad):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    launch = _private_tiff_launch_fixture(smoke, record, monkeypatch)
    if bad == "wrong-root":
        launch["args"] = "--mousebus adb --noclipboard true --extfs /"
    elif bad == "duplicate-root":
        launch["args"] += " --extfs /"
    elif bad == "profile":
        launch["profile"] = "newworld-e2e-v0228"
    elif bad == "timeout":
        launch["timeout"] = "361"
    elif bad == "missing-foreground":
        launch["env"] = ""
    elif bad == "disabled-foreground":
        launch["env"] = "NS_UI_FOREGROUND_SNAPSHOT=0"
    elif bad == "duplicate-foreground":
        launch["env"] += " NS_UI_FOREGROUND_SNAPSHOT=1"
    elif bad == "missing-dialog-text":
        launch["env"] = launch["env"].replace(" NS_UI_DIALOG_TEXT=1", "")
    elif bad == "disabled-dialog-text":
        launch["env"] = launch["env"].replace("NS_UI_DIALOG_TEXT=1", "NS_UI_DIALOG_TEXT=0")
    elif bad == "duplicate-dialog-text":
        launch["env"] += " NS_UI_DIALOG_TEXT=1"
    if bad is None:
        smoke._bind_private_tiff_launch(object(), record)
        assert record["status"] == "LAUNCH_BOUND"
        assert record["launch_provenance"]["launch"] == launch
    else:
        with pytest.raises(RuntimeError, match="exact supported"):
            smoke._bind_private_tiff_launch(object(), record)
        assert record["status"] == "REQUESTED"


def _transport_window(title, *, active=True, visible=True, kind="document"):
    return Snapshot({"nonce": "fresh-fixture", "frontWindowIndex": 0, "windows": [{
        "index": 0, "title": title, "active": active, "visible": visible,
        "windowClass": kind, "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
        "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480}}]})


@pytest.mark.parametrize("bad", [None, "request-only", "missing-mount", "wrong-window", "inactive"])
def test_private_tiff_requires_actual_unix_mount_and_window(
        private_tiff_request, tmp_path, monkeypatch, bad):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    record["status"] = "REQUESTED" if bad == "request-only" else "LAUNCH_BOUND"
    navigation = []
    monkeypatch.setattr(smoke, "_open_finder_path",
                        lambda *_args, **_kwargs: navigation.append(_args[3]))
    from test_photoshop_private_navigation import snapshot as qualified_snapshot
    snap = qualified_snapshot("Desktop" if bad == "wrong-window" else "Unix",
                              active=bad != "inactive")
    monkeypatch.setattr(smoke.uidump, "snapshot", lambda *_args, **_kwargs: snap)
    runner = SimpleNamespace(dump_dir=tmp_path, action=lambda callback: callback(),
                             log_text=lambda: "" if bad == "missing-mount"
                             else "[EXTFS-NEWWORLD] install mounted\n")
    artifacts = tmp_path / "evidence"
    artifacts.mkdir()
    if bad is None:
        smoke._witness_private_tiff_unix(runner, FakeVnc(), artifacts, record)
        assert record["status"] == "UNIX_OBSERVED"
        assert navigation == [("Unix",)]
        assert Path(record["unix_window"]["snapshot"]).is_file()
    else:
        with pytest.raises(RuntimeError):
            smoke._witness_private_tiff_unix(runner, FakeVnc(), artifacts, record)
        assert record["status"] != "UNIX_OBSERVED"
        if bad in ("request-only", "missing-mount"):
            assert navigation == []


@pytest.mark.parametrize("bad", [None, "request-only", "wrong-title", "prefix", "inactive", "hidden"])
def test_private_tiff_document_request_is_not_an_open_witness(
        private_tiff_request, tmp_path, bad):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    record["status"] = "REQUESTED" if bad == "request-only" else "UNIX_OBSERVED"
    snap = _transport_window("Other.tif" if bad == "wrong-title" else
                             "Other NewSheep Filter Bench.tif" if bad == "prefix" else
                             "NewSheep Filter Bench.tif @ 6.25% (RGB)",
                             active=bad != "inactive", visible=bad != "hidden")
    if bad is None:
        smoke._witness_private_tiff_document(record, snap, tmp_path)
        assert record["status"] == "DOCUMENT_OBSERVED"
        assert Path(record["document_window"]["snapshot"]).is_file()
    else:
        with pytest.raises(RuntimeError):
            smoke._witness_private_tiff_document(record, snap, tmp_path)
        assert record["status"] != "DOCUMENT_OBSERVED"


def test_private_tiff_no_option_preserves_original_path_and_argv(tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke
    monkeypatch.delenv(smoke.PRIVATE_TIFF_ROOT_ENV, raising=False)
    fixture = tmp_path / "original.tif"
    monkeypatch.setattr(smoke, "FILTER_FIXTURE_HOST", fixture)
    assert smoke._prepare_private_tiff_root(vmon=True) is None
    assert smoke._private_tiff_engine_args(None) == ()
    assert smoke._private_tiff_walk(None) == smoke.guest_walk(fixture)


@pytest.mark.parametrize("enabled", [False, True])
def test_private_tiff_actual_runner_dispatch_preserves_cap_and_owned_clone(
        private_tiff_request, tmp_path, monkeypatch, enabled):
    smoke, root, fixture = private_tiff_request
    if not enabled:
        monkeypatch.delenv(smoke.PRIVATE_TIFF_ROOT_ENV)
    source = tmp_path / "source.dsk"
    source.write_bytes(b"synthetic source, never a guest image")
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(source))
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_VMON", "0")
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    monkeypatch.setattr(smoke, "_artifact_dir", lambda: artifacts)
    generated = []
    def generate(path):
        generated.append(path)
        path.parent.mkdir(exist_ok=True)
        path.write_bytes(b"unchanged generator stand-in")
    monkeypatch.setattr(smoke, "generate_filter_fixture", generate)
    monkeypatch.setattr(smoke, "_clone_disk",
                        lambda original, private: private.write_bytes(original.read_bytes()))
    kwargs_seen = []
    class LaunchIntercept(BaseException):
        pass
    class Runner:
        def __init__(self, media, _dump, _slot, **kwargs):
            assert media != source and media.read_bytes() == source.read_bytes()
            self.media = media
            kwargs_seen.append(kwargs)
        def start(self):
            # Intercept the WHOLE launch path before any Popen/engine call.
            raise LaunchIntercept
        def terminate(self):
            pass
    stub_runner_constructor(monkeypatch, smoke, Runner)
    run = {"expected_failure": None}
    with pytest.raises(LaunchIntercept):
        smoke._run_smoke(run)
    assert generated == [fixture]
    expected = ("--mousebus", "adb", "--noclipboard", "true")
    if enabled:
        expected += ("--extfs", str(root))
        assert run["result"]["private_tiff_transport"]["fixture_sha256"] == smoke.file_sha256(fixture)
    else:
        assert "private_tiff_transport" not in run["result"]
    assert kwargs_seen[0]["extra_env"].get("NS_UI_FOREGROUND_SNAPSHOT") == "1"
    assert kwargs_seen[0]["extra_env"].get("NS_UI_DIALOG_TEXT") == ("1" if enabled else None)
    assert kwargs_seen[0]["emulator_args"] == expected
    assert kwargs_seen[0]["timeout"] == 360
    assert kwargs_seen[0]["slot_exclusive"] is True
    assert source.read_bytes() == b"synthetic source, never a guest image"


def test_private_tiff_actual_document_navigation_is_root_relative(
        private_tiff_request, tmp_path, monkeypatch):
    from contextlib import nullcontext
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    fixture.write_bytes(b"generated bytes")
    smoke._seal_private_tiff(record)
    record["status"] = "UNIX_OBSERVED"
    monkeypatch.setattr(smoke.Image, "open",
                        lambda _path: nullcontext(SimpleNamespace(size=(4096, 4096))))
    monkeypatch.setattr(smoke.time, "sleep", lambda _seconds: None)
    monkeypatch.setattr(smoke, "_capture_state", lambda *_args, **_kwargs: None)
    monkeypatch.setattr(smoke.scenario, "_drive_until", lambda *_args, **_kwargs: object())
    from test_photoshop_window_wait import snapshot as photoshop_snapshot
    qualified = photoshop_snapshot()
    qualified.windows[0]._d["title"] = "NewSheep Filter Bench.tif @ 6.25% (RGB)"
    qualified.windows[0].title = "NewSheep Filter Bench.tif @ 6.25% (RGB)"
    monkeypatch.setattr(smoke.uidump, "snapshot", lambda *_args, **_kwargs: qualified)
    # This fixture isolates the typed root-relative path. Rendering observations
    # and their deadline/alias contract have independent focused controls.
    monkeypatch.setattr(smoke, "_observe_private_filter_baseline",
                        lambda _runner, _vnc, _artifacts, _deadline, initial, _record: initial)
    class BeforeFilterBoundary(BaseException):
        pass
    class Vnc(FakeVnc):
        def open_menu_and_capture(self, *_args):
            raise BeforeFilterBoundary
    vnc = Vnc()
    fingerprints = []
    def fingerprint(path):
        assert vnc.events == []
        fingerprints.append(path)
        return {"dimensions": [4096, 4096], "mode": "RGB", "sha256": "a" * 64}
    monkeypatch.setattr(smoke, "_decoded_tiff_rgb", fingerprint)
    runner = SimpleNamespace(dump_dir=tmp_path, action=lambda callback: callback())
    with pytest.raises(BeforeFilterBoundary):
        smoke._exercise_document(runner, vnc, tmp_path, private_tiff=record)
    assert [event[1] for event in vnc.events if event[0] == "type"] == [
        "Unix", "NewSheep Filter Bench.tif"]
    assert fingerprints == [fixture]
    assert record["decoded_rgb_before"]["sha256"] == "a" * 64
    assert record["status"] == "DOCUMENT_OBSERVED"
    assert (tmp_path / "private-tiff-document.json").exists()


def test_private_tiff_changed_bytes_refuse_before_document_input(
        private_tiff_request, tmp_path):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    fixture.write_bytes(b"generated bytes")
    smoke._seal_private_tiff(record)
    fixture.write_bytes(b"unexpected replacement")
    vnc = FakeVnc()
    with pytest.raises(RuntimeError, match="bytes changed"):
        smoke._exercise_document(SimpleNamespace(), vnc, tmp_path, private_tiff=record)
    assert vnc.events == []


def test_private_tiff_named_document_can_be_behind_photoshop_palette(
        private_tiff_request, tmp_path):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    record["status"] = "UNIX_OBSERVED"
    palette = _transport_window("").raw["windows"][0]
    document = _transport_window("NewSheep Filter Bench.tif @ 6.25% (RGB)").raw["windows"][0]
    document["index"] = 1
    snap = Snapshot({"frontWindowIndex": 0, "windows": [palette, document]})
    smoke._witness_private_tiff_document(record, snap, tmp_path)
    assert record["status"] == "DOCUMENT_OBSERVED"
    assert record["document_window"]["title"] == document["title"]


def test_private_tiff_ambiguous_named_documents_are_not_an_open_witness(
        private_tiff_request, tmp_path):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    record["status"] = "UNIX_OBSERVED"
    first = _transport_window("NewSheep Filter Bench.tif").raw["windows"][0]
    second = {**first, "index": 1}
    with pytest.raises(RuntimeError, match="document witnesses"):
        smoke._witness_private_tiff_document(
            record, Snapshot({"frontWindowIndex": 0, "windows": [first, second]}), tmp_path)


@pytest.mark.parametrize("title,accepted", [
    ("NewSheep Filter Bench.tif", True),
    ("NewSheep Filter Bench.tif @ 6.25% (RGB)", True),
    ("NewSheep Filter Bench.tif.backup @ 6.25% (RGB)", False),
    ("NewSheep Filter Bench.tif2 @ 6.25% (RGB)", False),
    ("NewSheep Filter Bench.tif.bak", False),
    ("NewSheep Filter Bench.tif backup @ 6.25% (RGB)", False),
    ("NewSheep Filter Bench.tif @ 6.25% (RGB).backup", False),
    ("NewSheep Filter Bench.tif @ 6.25% (RGB) extra", False),
    ("NewSheep Filter Bench.tif @ 6.25% (RGB)\n", False),
    ("NewSheep Filter Bench.tif @ 100% (RGB)", False),
    ("NewSheep Filter Bench.tif @ 6.25% (CMYK)", False),
    ("NewSheep Filter Bench.tif @6.25%(RGB)", False),
])
def test_private_tiff_document_filename_authority(
        private_tiff_request, tmp_path, title, accepted):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    record["status"] = "UNIX_OBSERVED"
    snap = _transport_window(title)
    if accepted:
        smoke._witness_private_tiff_document(record, snap, tmp_path)
        assert record["status"] == "DOCUMENT_OBSERVED"
        assert record["document_window"]["title"] == title
    else:
        with pytest.raises(RuntimeError, match="document witnesses"):
            smoke._witness_private_tiff_document(record, snap, tmp_path)
        assert record["status"] == "UNIX_OBSERVED"
        assert not (tmp_path / "private-tiff-document.json").exists()


def test_private_tiff_basename_and_decorated_matches_are_ambiguous(
        private_tiff_request, tmp_path):
    smoke, root, fixture = private_tiff_request
    record = smoke._prepare_private_tiff_root(vmon=False)
    record["status"] = "UNIX_OBSERVED"
    first = _transport_window("NewSheep Filter Bench.tif").raw["windows"][0]
    second = _transport_window(
        "NewSheep Filter Bench.tif @ 6.25% (RGB)").raw["windows"][0]
    second["index"] = 1
    snap = Snapshot({"frontWindowIndex": 0, "windows": [first, second]})
    with pytest.raises(RuntimeError, match="document witnesses"):
        smoke._witness_private_tiff_document(record, snap, tmp_path)
    assert record["status"] == "UNIX_OBSERVED"


_COHERENT_VMON_PASS_LOG = "\n".join([
    "[VM-STATE] policy=guest-controlled source=NS_M18_GUEST_VM_OFF=0 default_here=guest-controlled (#1897, #3451)",
    "[WP3] auto-armed stage=edp-one-page reason=coherent-vm-on rfi_latch=off",
    "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on(research) xlate=requested",
    "[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000",
    "[WP3-EDP] ACTIVE live=0fdff000 forge_owned_changes=151",
    "[UI-AUTH] AF0-LIVE t_ms=3500 phase=0 from=0000 to=ffff",
    "[VM-STATE] state=guest-controlled source=NS_M18_GUEST_VM_OFF=0 (#1897)",
    "[XLATE] VM-SHADOW DECLINED ea=003bb000 pa=003bf000 pages=00000100",
    "[UI-AUTH] AF0-LIVE t_ms=21000 phase=0 from=ffff to=0000",
    "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=1550 (25.8s)",
    "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.",
])


def test_coherent_vmon_log_verification_accepts_phase_a_and_phase_b_and_fails_closed():
    import run_photoshop_smoke as smoke

    # Phase A (`vm=on(research)`) and Phase B (`vm=on`) both pass.
    w_a = smoke._verify_coherent_vmon_log(_COHERENT_VMON_PASS_LOG)
    assert w_a["dserr"]["status"] == "clean"
    assert w_a["vm_shadow"].startswith("[XLATE] VM-SHADOW DECLINED ")

    phase_b_log = _COHERENT_VMON_PASS_LOG.replace("vm=on(research)", "vm=on")
    w_b = smoke._verify_coherent_vmon_log(phase_b_log)
    assert w_b["dserr"]["status"] == "clean"

    # Dropping any required witness must fail closed.
    for needle in (
        "[ARCHITECTURE] architecture=coherent ",
        "[VM-STATE] state=guest-controlled",
        "[WP3-EDP] ACTIVE ",
        "[XLATE] VM-SHADOW DECLINED ",
    ):
        with pytest.raises(RuntimeError):
            smoke._verify_coherent_vmon_log(_COHERENT_VMON_PASS_LOG.replace(needle, "[REMOVED] "))

    # Wrong-arm contamination (VM-off or Routed fallback) must fail closed.
    with pytest.raises(RuntimeError, match="declined guest VM"):
        smoke._verify_coherent_vmon_log(
            _COHERENT_VMON_PASS_LOG + "\n[VM-STATE] decision=declined disk-asked-for-VM\n")
    with pytest.raises(RuntimeError, match="Routed"):
        smoke._verify_coherent_vmon_log(
            _COHERENT_VMON_PASS_LOG + "\n[NW-VM-SHADOW] INSTALLED ea=003bb000\n")

    # Unprinted DSErr, non-zero error code, or non-clean final transition must fail closed.
    no_af0 = "\n".join(line for line in _COHERENT_VMON_PASS_LOG.splitlines()
                       if "[UI-AUTH] AF0-LIVE" not in line)
    with pytest.raises(RuntimeError, match="DSErr unmeasured"):
        smoke._verify_coherent_vmon_log(no_af0)
    with pytest.raises(RuntimeError, match="non-zero transition: 0003"):
        smoke._verify_coherent_vmon_log(
            _COHERENT_VMON_PASS_LOG + "\n[UI-AUTH] AF0-LIVE t_ms=40000 phase=1 from=0000 to=0003\n")
    with pytest.raises(RuntimeError, match="not clean: ffff"):
        smoke._verify_coherent_vmon_log(
            _COHERENT_VMON_PASS_LOG + "\n[UI-AUTH] AF0-LIVE t_ms=40000 phase=1 from=0000 to=ffff\n")


def test_coherent_vmon_cli_flags_default_off_and_reject_legacy_vmon_conflict(
        monkeypatch, tmp_path, capsys):
    import run_photoshop_smoke as smoke

    defaults = smoke._parse_args([])
    assert defaults.coherent_vmon is False
    assert defaults.slot is None
    assert defaults.skip_document_use is False

    parsed = smoke._parse_args(["--coherent-vmon", "--slot", "1", "--skip-document-use"])
    assert parsed.coherent_vmon is True
    assert parsed.slot == 1
    assert parsed.skip_document_use is True

    monkeypatch.setenv("NS_E2E_PHOTOSHOP_VMON", "1")
    assert smoke.main(["--coherent-vmon"]) == 1
    assert "cannot be combined" in capsys.readouterr().out

    # Non-canonical disk refused without #1898 expected-failure banner.
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_VMON", raising=False)
    other = tmp_path / "other.dsk"
    other.write_bytes(b"disk")
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(other))
    # --native-nvram off: the default (on) would first re-run under the creator (#3422 A).
    assert smoke.main(["--coherent-vmon", "--native-nvram", "off"]) == 1
    out = capsys.readouterr().out
    assert "canonical Photoshop source disk" in out
    assert "EXPECTED TO FAIL" not in out


def test_coherent_vmon_lifecycle_wires_profile_env_admission_document_and_dserr(
        monkeypatch, tmp_path, capsys):
    import run_photoshop_smoke as smoke

    canonical = tmp_path / "photoshop701-clean-benchmark-v2.dsk"
    canonical.write_bytes(b"disk")
    artifacts = tmp_path / "artifacts"
    seen: dict[str, object] = {}

    class FakeCoherentRunner:
        def read_scored_boot_log(self):
            return self.log_text()

        def scored_publication(self, artifacts, _result):
            from contextlib import nullcontext
            return nullcontext(artifacts)

        def __init__(self, media, dump_dir, slot, *, profile, timeout, slot_exclusive,
                     extra_env, emulator_args, native=None):
            seen["init"] = {
                "media": media, "slot": slot, "profile": profile, "timeout": timeout,
                "slot_exclusive": slot_exclusive, "extra_env": dict(extra_env),
                "emulator_args": tuple(emulator_args), "native": native,
            }
            self.media = media
            self.dump_dir = dump_dir
            self.run_dir = None
            self.proc = SimpleNamespace(poll=lambda: None)
            self._log = _COHERENT_VMON_PASS_LOG

        def start(self):
            pass

        def launch_metadata(self):
            env_parts = [f"{k}={v}" for k, v in seen["init"]["extra_env"].items()]
            env_parts.append(f"NS_M18_ATA_IMAGE={self.media}")
            return {
                "profile": seen["init"]["profile"],
                "timeout": str(seen["init"]["timeout"]),
                "env": " ".join(env_parts),
            }

        def vnc_port(self):
            return 5901

        def attach_console(self, timeout=15.0, *, guarded=True):
            return FakeVncClient(self.vnc_port())

        def log_text(self):
            return self._log

        def request_shutdown(self):
            seen["shutdown_requested"] = True

        def wait(self, _timeout):
            return 0

        def slot_outcome(self):
            return {"exit": 0, "timed_out": False}

        def report_log(self, _result, *, refresh=False):
            return self._log

        def terminate(self):
            pass

    class FakeVncClient:
        def __init__(self, port):
            self.port = port

        def type_text(self, *_args, **_kwargs):
            pass

        def key(self, *_args, **_kwargs):
            pass

        def close(self):
            pass

    monkeypatch.setattr(smoke, "DEFAULT_DISK", canonical)
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(canonical))
    for key in ("NS_E2E_PHOTOSHOP_VMON", "NS_E2E_PHOTOSHOP_COHERENT_VMON",
                "NS_E2E_PHOTOSHOP_USE", "NS_E2E_PHOTOSHOP_FILTER",
                "NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT", "NS_E2E_PHOTOSHOP_RELAUNCH",
                "NS_E2E_PHOTOSHOP_PROFILE", "NS_E2E_PHOTOSHOP_FILTER_PROFILE",
                "NS_E2E_PHOTOSHOP_LEDGER", "NS_E2E_JIT_NATIVE_MAP",
                "NS_E2E_PHOTOSHOP_ACE_TRACE", "NS_E2E_WITNESS_ENVS",
                "NS_E2E_TREATMENT_ENV", "NS_E2E_TREATMENT_VALUE",
                "NS_E2E_EXPERIMENT_ID", "NS_E2E_HOST_SAMPLE_SECONDS",
                "NS_E2E_PHOTOSHOP_FILTER_HOST_SAMPLE_SECONDS"):
        monkeypatch.delenv(key, raising=False)

    monkeypatch.setattr(smoke, "_artifact_dir", lambda: (artifacts.mkdir(), artifacts)[1])
    monkeypatch.setattr(smoke, "_clone_disk", lambda _s, out: Path(out).write_bytes(b"clone"))
    monkeypatch.setattr(smoke, "_shared_boot_admission", lambda: {"mode": "shared", "owner_pid": 1})
    stub_runner_constructor(monkeypatch, smoke, FakeCoherentRunner)
    monkeypatch.setattr(smoke, "wait_for_port", lambda _p: True)
    monkeypatch.setattr(smoke, "Vnc", FakeVncClient)
    monkeypatch.setattr(smoke, "_capture_state", lambda *a, **kw: None)
    monkeypatch.setattr(smoke.drive, "_await_ready", lambda *a, **kw: True)
    monkeypatch.setattr(smoke.drive, "clean_shutdown", lambda _c, _l: True)
    monkeypatch.setattr(smoke, "_prepare_photoshop_open", lambda *args: None)
    monkeypatch.setattr(smoke, "_open_finder_path", lambda *a, **kw: None)
    monkeypatch.setattr(
        smoke, "_dismiss_default_color_dialog",
        lambda *a, **kw: {"first_modal_s": 5.0, "dialogs_to_ready_s": 2.0})
    monkeypatch.setattr(
        smoke, "_exercise_document",
        lambda *a, **kw: seen.__setitem__("document_exercised", True) or 4.5)
    monkeypatch.setattr(smoke, "_quit_photoshop", lambda *a, **kw: 1.5)
    monkeypatch.setattr(smoke.time, "sleep", lambda _s: None)
    monkeypatch.setattr(smoke.fast_path, "receipts", lambda *a, **kw: {"status": "ok"})

    # The pre-#3422 wire-off arm; native on is covered by the #3422 A tests below.
    code = smoke.main(["--coherent-vmon", "--slot", "1", "--native-nvram", "off"])
    assert code == 0
    assert "EXPECTED TO FAIL" not in capsys.readouterr().out
    assert seen["init"]["profile"] == smoke.COHERENT_VMON_PROFILE
    assert seen["init"]["slot"] == 1
    assert seen["init"]["slot_exclusive"] is False
    assert seen["init"]["timeout"] == smoke.COHERENT_VMON_SLOT_TIMEOUT
    assert seen["init"]["extra_env"] == smoke.COHERENT_VMON_EXTRA_ENV
    assert "NS_WP3" not in seen["init"]["extra_env"]
    assert "NS_M18_EDP_REDIRECT" not in seen["init"]["extra_env"]
    assert "NS_M18_AUTO_OK_EXT_DIALOG" not in seen["init"]["extra_env"]
    assert seen.get("document_exercised") is True
    assert seen.get("shutdown_requested") is True

    result = json.loads((artifacts / "result.json").read_text())
    assert result["verdict"] == "PASS"
    assert result["dserr_clean"] is True
    assert result["document_use_s"] == 4.5
    assert "expected_failure" not in result
    assert result["coherent_vmon_provenance"]["profile"] == "newworld-native-product-v0228"
    assert result["coherent_vmon_provenance"]["witnesses"]["dserr"]["status"] == "clean"

    # Post-launch DSErr error discovered at exit must turn the run into FAIL (exit 1).
    artifacts2 = tmp_path / "artifacts2"
    monkeypatch.setattr(smoke, "_artifact_dir", lambda: (artifacts2.mkdir(), artifacts2)[1])

    class LateDserrRunner(FakeCoherentRunner):
        def request_shutdown(self):
            self._log = (
                self._log + "\n[UI-AUTH] AF0-LIVE t_ms=55000 phase=1 from=0000 to=000a\n"
            )

    stub_runner_constructor(monkeypatch, smoke, LateDserrRunner)
    assert smoke.main(["--coherent-vmon", "--slot", "1", "--skip-document-use",
                       "--native-nvram", "off"]) == 1
    res2 = json.loads((artifacts2 / "result.json").read_text())
    assert res2["verdict"] == "FAIL"
    assert "000a" in res2["error"]
    assert seen["init"]["native"] is None

    # #3422 A, native on (the default) as the creator's child: PASS needs the OWNER line in
    # the boot log and a valid stopped Store; without the line the run is UNMEASURED (4).
    from sse2e import native_nvram
    device = native_nvram.LaunchInputs("on", ["NS_NVRAM_NATIVE_WIRE=1"],
                                       ["--nvram-id", "d" * 32], (70,), "d" * 32,
                                       tmp_path / "vm.sheepvm")
    monkeypatch.setattr(native_nvram, "wrapped", lambda: True)
    monkeypatch.setattr(native_nvram, "launch_inputs", lambda mode: device)
    monkeypatch.setattr(native_nvram, "store_witness",
                        lambda _n: {"mode": "on", "ok": True, "readable": True})
    owner = "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier"
    for name, runner_log, want_code, want_verdict in (
            ("on-pass", _COHERENT_VMON_PASS_LOG + "\n" + owner + "\n", 0, "PASS"),
            ("on-unproven", _COHERENT_VMON_PASS_LOG, 4, "UNMEASURED")):
        out_dir = tmp_path / name
        monkeypatch.setattr(smoke, "_artifact_dir", lambda d=out_dir: (d.mkdir(), d)[1])

        class NativeRunner(FakeCoherentRunner):
            def __init__(self, *args, log=runner_log, **kwargs):
                super().__init__(*args, **kwargs)
                self._log = log

        stub_runner_constructor(monkeypatch, smoke, NativeRunner)
        assert smoke.main(["--coherent-vmon", "--slot", "1", "--skip-document-use"]) == want_code
        assert seen["init"]["native"] is device
        res = json.loads((out_dir / "result.json").read_text())
        assert res["verdict"] == want_verdict
        assert res["native_nvram"]["device"] == "d" * 32
        assert res["arm"].endswith("x native NVRAM on")

    # Missing outer shared boot admission must return INCONCLUSIVE (exit 4).
    artifacts3 = tmp_path / "artifacts3"
    monkeypatch.setattr(smoke, "_artifact_dir", lambda: (artifacts3.mkdir(), artifacts3)[1])
    monkeypatch.setattr(
        smoke, "_shared_boot_admission",
        lambda: (_ for _ in ()).throw(smoke.BootAdmissionError("no shared token")))
    assert smoke.main(["--coherent-vmon", "--slot", "1"]) == 4
    res3 = json.loads((artifacts3 / "result.json").read_text())
    assert res3["verdict"] == "INCONCLUSIVE"


# --- #3074: discriminating host replay controls from retained prospective-1 OCR ---

_I3074_FULL_FRAME_OCR_5 = (
    "__@_ file Edit image Layer _Select_Filter\n\nView Window Help\n\n12:42AM\n\n"
    "Unsharp Mask\n\nOK.\n\n(Preview\n\n100%\n\nAmount\n\n6.25%\n\n"
    "Radius:\n\n1.0\n\npixels\n\nThreshold: [5\n\nlevels\n"
)
_I3074_FULL_FRAME_OCR_BLANK = _I3074_FULL_FRAME_OCR_5.replace(
    "Threshold: [5", "Threshold: [z"
)


def _i3074_dialog_crop_ocr(*, amount: str = "[50", radius: str = "1.0",
                           threshold: str = "[0") -> str:
    """Multiline Tesseract PSM-11 layout observed on the 322x393 Unsharp Mask crop (#3074)."""
    amount_line = f"Amount: {amount}" if amount else "Amount:"
    radius_block = f"Radius:\n\n{radius}" if radius else "Radius:"
    threshold_line = f"Threshold: {threshold}" if threshold else "Threshold:\n\n—"
    return (
        f"OK.\n\n(Preview\n\n100%\n\n{amount_line}\n\n%\n\n—\n\n"
        f"{radius_block}\n\npixels\n\n—— ee\n\n{threshold_line}\n\nlevels\n"
    )


def test_parse_unsharp_settings_replays_issue_3074_retained_ocr_transcripts():
    # Pre-#3079 full-frame OCR dropped Amount: 50 and misread pointer-obscured 0 as 5 or z.
    assert _parse_unsharp_settings(_I3074_FULL_FRAME_OCR_5) == {
        "amount": "", "radius": "1.0", "threshold": "5",
    }
    assert _parse_unsharp_settings(_I3074_FULL_FRAME_OCR_BLANK) == {
        "amount": "", "radius": "1.0", "threshold": "",
    }
    # #3079 lossless 322x393 dialog crop recovers Amount=50 on the same frames while
    # still strictly rejecting pointer-obscured Threshold readings ([5, [z, —).
    assert _parse_unsharp_settings(_i3074_dialog_crop_ocr(threshold="[5")) == {
        "amount": "50", "radius": "1.0", "threshold": "5",
    }
    assert _parse_unsharp_settings(_i3074_dialog_crop_ocr(threshold="[z")) == {
        "amount": "50", "radius": "1.0", "threshold": "",
    }
    assert _parse_unsharp_settings(_i3074_dialog_crop_ocr(threshold="")) == {
        "amount": "50", "radius": "1.0", "threshold": "",
    }
    # Only an unobstructed same-frame 50 / 1.0 / 0 dialog crop satisfies the strict parser.
    assert _parse_unsharp_settings(_i3074_dialog_crop_ocr()) == {
        "amount": "50", "radius": "1.0", "threshold": "0",
    }


def test_configure_unsharp_replays_issue_3074_obstructed_24_sample_failure(
        tmp_path, monkeypatch):
    """Replay the exact #3074 24-sample (15 blank, 9 '5') Threshold obstruction fail-closed."""
    from sse2e import ocr
    attempt_1 = ["", "", "", "[5", "[z", "[5", "[z", "[5"]
    attempt_2 = ["", "", "", "[5", "", "[5", "[z", "[5"]
    attempt_3 = ["", "[z", "", "[5", "[z", "[5", "[z", "[5"]
    frames = [_i3074_dialog_crop_ocr(threshold=t) for t in (*attempt_1, *attempt_2, *attempt_3)]
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, frames)

    with pytest.raises(ocr.OcrUnmeasured, match="did not normalize"):
        configure()

    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    assert evidence["matched"] is None
    assert len(evidence["samples"]) == 24
    observed_thresholds = [entry["observed"]["threshold"] for entry in evidence["samples"]]
    assert observed_thresholds.count("") == 15
    assert observed_thresholds.count("5") == 9
    assert all(entry["observed"]["amount"] == "50" and entry["observed"]["radius"] == "1.0"
               for entry in evidence["samples"])
    assert all(entry["crop_bounds"] == [158, 58, 480, 451] for entry in evidence["samples"])
    # Pointer parked once per attempt in the neutral dialog margin; recovery retyped only Threshold.
    assert [e for e in vnc.events if e[0] == "move"] == [("move", 472, 443, 3.0)] * 3
    assert _drags(vnc) == [
        (274, 322, 242, 322),
        (274, 367, 242, 367),
        (274, 413, 242, 413),
        (274, 413, 242, 413),
        (274, 413, 242, 413),
    ]
    assert not (tmp_path / "08-unsharp-configured.png").exists()


def test_configure_unsharp_replays_issue_3074_r5_unobstructed_recovery(
        tmp_path, monkeypatch):
    """Replay R5: blank sample 1 rejected, unobstructed same-frame 50/1.0/0 sample 2 accepted."""
    vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [
        _i3074_dialog_crop_ocr(threshold=""),
        _i3074_dialog_crop_ocr(threshold="[0"),
    ])

    assert configure() == {"amount": "50", "radius": "1.0", "threshold": "0"}
    assert [e for e in vnc.events if e[0] == "move"] == [("move", 472, 443, 3.0)]
    assert len(_drags(vnc)) == 3
    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    assert len(evidence["samples"]) == 2
    assert evidence["samples"][0]["observed"] == {"amount": "50", "radius": "1.0", "threshold": ""}
    assert evidence["matched"]["sample"] == 2
    assert evidence["matched"]["observed"] == {"amount": "50", "radius": "1.0", "threshold": "0"}
    assert (tmp_path / "08-unsharp-configured.png").read_bytes() == (
        tmp_path / evidence["matched"]["frame"]
    ).read_bytes()


@pytest.mark.parametrize(("amount", "radius", "threshold"), [
    ("[5", "1.0", "[0"),
    ("[50", "1.5", "[0"),
    ("[50", "1.0", "[5"),
    ("", "1.0", "[0"),
    ("[50", "", "[0"),
    ("[50", "1.0", ""),
])
def test_configure_unsharp_rejects_wrong_single_frame_values_in_dialog_crop(
        tmp_path, monkeypatch, amount, radius, threshold):
    from sse2e import ocr
    frame = _i3074_dialog_crop_ocr(amount=amount, radius=radius, threshold=threshold)
    _vnc, configure = _drive_unsharp(monkeypatch, tmp_path, [frame])

    with pytest.raises(ocr.OcrUnmeasured, match="did not normalize"):
        configure()
    evidence = json.loads((tmp_path / "08-unsharp-settings-sampling.json").read_text())
    assert evidence["matched"] is None
    assert not (tmp_path / "08-unsharp-configured.png").exists()


# --- #3422 A: native NVRAM on the Coherent VM-on arm only ---

_OWNER_LINE = "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier\n"


def test_native_nvram_flag_defaults_on_and_accepts_off():
    import run_photoshop_smoke as smoke
    assert smoke._parse_args([]).native_nvram == "on"
    assert smoke._parse_args(["--native-nvram", "off"]).native_nvram == "off"


def test_coherent_vmon_native_on_wraps_under_the_creator(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke
    from sse2e import native_nvram
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_VMON", raising=False)
    target = smoke.HERE / "artifacts" / f"test-3422A-{tmp_path.name}"
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_ARTIFACT_DIR", str(target))
    calls = []
    monkeypatch.setattr(native_nvram, "wrap",
                        lambda argv, script, root: calls.append((argv, script, root)) or 0)
    monkeypatch.setattr(smoke, "_run_smoke", lambda run: pytest.fail("parent must not boot"))
    assert smoke.main(["--coherent-vmon", "--slot", "5"]) == 0
    assert calls == [(["--coherent-vmon", "--slot", "5"], Path(smoke.__file__).resolve(),
                      target.resolve() / smoke.NATIVE_BUNDLE_DIR)]
    assert not target.exists()  # the stubbed creator made nothing; the parent made nothing


def test_coherent_vmon_missing_creator_is_unmeasured_not_pass(monkeypatch, tmp_path):
    import shutil
    import run_photoshop_smoke as smoke
    from sse2e import native_nvram
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_VMON", raising=False)
    monkeypatch.setenv(native_nvram.CREATOR_ENV, str(tmp_path / "absent-silicon-sheep"))
    target = smoke.HERE / "artifacts" / f"test-3422A-missing-{tmp_path.name}"
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_ARTIFACT_DIR", str(target))
    try:
        assert smoke.main(["--coherent-vmon"]) == 4
        result = json.loads((target / "result.json").read_text())
        assert result["verdict"] == "UNMEASURED"
        assert native_nvram.REMEDY in result["error"]
    finally:
        shutil.rmtree(target, ignore_errors=True)


@pytest.mark.parametrize("argv,env", [
    (["--native-nvram", "on"], {}),                              # VM-off arm
    (["--native-nvram", "on"], {"NS_E2E_PHOTOSHOP_VMON": "1"}),  # legacy v02.27 Routed
    (["--coherent-vmon", "--native-nvram", "off"], {}),
])
def test_only_coherent_vmon_on_takes_the_device(monkeypatch, argv, env):
    import run_photoshop_smoke as smoke
    from sse2e import native_nvram
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_VMON", raising=False)
    for name, value in env.items():
        monkeypatch.setenv(name, value)
    monkeypatch.setattr(native_nvram, "wrap", lambda *a, **k: pytest.fail("must not wrap"))
    seen = {}
    monkeypatch.setattr(smoke, "_run_smoke", lambda run: seen.update(run) or 7)
    assert smoke.main(argv) == 7
    assert seen["native_nvram"] == "off"


def _capture_runner_kwargs(captured):
    from run_newworld_benchmark import LifecycleLeaseError, SlotRunner

    class Captured(SlotRunner):
        def __init__(self, *args, **kwargs):
            captured.update(kwargs)
            SlotRunner.__init__(self, *args, **kwargs)

        def start(self):
            raise LifecycleLeaseError("offline: stop after construction")

        def log_text(self):
            return ""

        def slot_outcome(self):
            return None

        def terminate(self):
            pass

    return Captured


def test_coherent_vmon_off_passes_no_native_to_slot_runner(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke
    from sse2e import native_nvram
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_VMON", raising=False)
    monkeypatch.setattr(smoke, "_shared_boot_admission", lambda **_k: {"mode": "shared"})
    monkeypatch.setattr(smoke, "DEFAULT_DISK", tmp_path / "source.dsk")
    monkeypatch.setattr(smoke, "_parse_args", lambda _argv: smoke.argparse.Namespace(
        coherent_vmon=True, slot=4, skip_document_use=False, native_nvram="off"))
    captured: dict = {}
    code, result, _ = _run_main_with_runner(monkeypatch, tmp_path,
                                            _capture_runner_kwargs(captured))
    assert code != 0 and result["verdict"] != "PASS"
    assert captured["native"] is None  # OFF: the legacy argv, no NS_NVRAM_NATIVE_WIRE=0
    assert result["native_nvram"] == {"mode": "off", "device": None, "bundle": None}
    assert result["arm"].endswith("x native NVRAM off")


def test_coherent_vmon_on_passes_the_device_to_slot_runner(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke
    from sse2e import native_nvram
    monkeypatch.setattr(smoke, "_shared_boot_admission", lambda **_k: {"mode": "shared"})
    monkeypatch.setattr(smoke, "DEFAULT_DISK", tmp_path / "source.dsk")
    monkeypatch.setattr(smoke, "_parse_args", lambda _argv: smoke.argparse.Namespace(
        coherent_vmon=True, slot=4, skip_document_use=False, native_nvram="on"))
    monkeypatch.setattr(native_nvram, "wrapped", lambda: True)
    device = native_nvram.LaunchInputs("on", ["NS_NVRAM_NATIVE_WIRE=1"], ["--nvram-id", "x"],
                                       (70,), "d" * 32, tmp_path / "vm.sheepvm")
    monkeypatch.setattr(native_nvram, "launch_inputs", lambda mode: device)
    captured: dict = {}
    _code, result, _ = _run_main_with_runner(monkeypatch, tmp_path,
                                             _capture_runner_kwargs(captured))
    assert captured["native"] is device
    assert result["native_nvram"]["device"] == "d" * 32


def test_coherent_native_check_requires_owner_and_valid_store(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke
    from sse2e import native_nvram
    on = native_nvram.LaunchInputs("on", device="d" * 32, bundle=tmp_path)
    with pytest.raises(native_nvram.Unavailable, match="OWNER"):
        smoke._coherent_native_check(on, "[READY] desktop settled\n", {})
    monkeypatch.setattr(native_nvram, "store_witness", lambda _n: {
        "mode": "on", "ok": False, "readable": True,
        "reason": "stopped Store has no valid selected bank"})
    with pytest.raises(RuntimeError, match="valid selected bank") as info:
        smoke._coherent_native_check(on, _OWNER_LINE, {})
    assert not isinstance(info.value, native_nvram.Unavailable)  # readable+invalid is FAIL
    monkeypatch.setattr(native_nvram, "store_witness", lambda _n: {
        "mode": "on", "ok": False, "readable": False, "reason": "Store unreadable: x"})
    with pytest.raises(native_nvram.Unavailable):
        smoke._coherent_native_check(on, _OWNER_LINE, {})
    monkeypatch.setattr(native_nvram, "store_witness",
                        lambda _n: {"mode": "on", "ok": True, "readable": True})
    result: dict = {}
    smoke._coherent_native_check(on, _OWNER_LINE, result)
    assert result["native_nvram"]["witness"]["ok"] and result["native_nvram"]["store"]["ok"]
    off = native_nvram.LaunchInputs("off")
    with pytest.raises(native_nvram.Unavailable):
        smoke._coherent_native_check(off, _OWNER_LINE, {})
    smoke._coherent_native_check(off, "[READY] desktop settled\n", {})


def test_coherent_native_check_runs_before_pass_is_recorded():
    text = Path(__import__("run_photoshop_smoke").__file__).read_text()
    pass_block = text[:text.index('print(f"PASS: Photoshop 7.0.1 first launch')]
    assert pass_block.rindex("_coherent_native_check(native, log, result)") < pass_block.rindex(
        "_record_pass(runner, result)")


# --- #3081: filter canvas repaint settling ---

def _make_canvas_frame(mode: str, *, accent: tuple[int, int, int] = (40, 120, 200)):
    from PIL import Image
    img = Image.new("RGB", (640, 480), (200, 200, 200))
    x0, y0, x1, y1 = (69, 78, 325, 334)
    if mode == "white":
        for y in range(y0, y1):
            for x in range(x0, x1):
                img.putpixel((x, y), (255, 255, 255))
    elif mode == "half_white":
        for y in range(y0, y1):
            for x in range(x0, x1):
                img.putpixel((x, y), accent if x < 158 else (255, 255, 255))
    elif mode == "painted":
        for y in range(y0, y1):
            for x in range(x0, x1):
                img.putpixel((x, y), accent)
    else:
        raise ValueError(mode)
    return img


def test_filter_canvas_quadrant_predicate_rejects_blank_and_half_repainted():
    import run_photoshop_smoke as smoke
    assert not smoke._filter_canvas_is_painted(_make_canvas_frame("white"))
    assert not smoke._filter_canvas_is_painted(_make_canvas_frame("half_white"))
    assert smoke._filter_canvas_is_painted(_make_canvas_frame("painted"))


def test_capture_settled_filter_canvas_waits_for_painted_stability(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke

    frames = [
        _make_canvas_frame("white"),
        _make_canvas_frame("white"),      # identical white frames must NOT settle
        _make_canvas_frame("half_white"),  # half-repainted dialog rect must NOT settle
        _make_canvas_frame("painted", accent=(40, 120, 200)),
        _make_canvas_frame("painted", accent=(44, 124, 204)),  # still changing
        _make_canvas_frame("painted", accent=(44, 124, 204)),  # stable painted frame!
    ]

    class FakeVnc:
        def __init__(self):
            self.idx = 0

        def capture(self, path):
            frames[min(self.idx, len(frames) - 1)].save(path)
            self.idx += 1

    class FakeRunner:
        dump_dir = tmp_path

        def is_running(self):
            return True

    class FakeSnap:
        raw = {"frontWindowIndex": 0, "windows": []}

        def render(self):
            return "Screen 640x480"

    monkeypatch.setattr(smoke.uidump, "snapshot", lambda _d, timeout=5.0: FakeSnap())
    monkeypatch.setattr(smoke.time, "sleep", lambda _s: None)

    receipt = smoke._capture_settled_filter_canvas(
        FakeRunner(), FakeVnc(), tmp_path, "09-filter-result",
        timeout=30.0, poll_interval=0.1)
    assert receipt["samples"] == 6
    assert receipt["quadrant_white_max"] == 0.0
    assert (tmp_path / "09-filter-result.png").is_file()
    assert (tmp_path / "09-filter-result.json").is_file()
    assert (tmp_path / "09-filter-result.txt").is_file()


def test_capture_settled_filter_canvas_raises_on_unpainted_timeout(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke

    frame = _make_canvas_frame("half_white")

    class FakeVnc:
        def capture(self, path):
            frame.save(path)

    class FakeRunner:
        dump_dir = tmp_path

        def is_running(self):
            return True

    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))

    with pytest.raises(RuntimeError, match="did not finish painting and settle"):
        smoke._capture_settled_filter_canvas(
            FakeRunner(), FakeVnc(), tmp_path, "06-filter-source",
            timeout=1.0, poll_interval=0.5)
    assert (tmp_path / "06-filter-source.png").is_file()


def test_capture_settled_filter_canvas_raises_if_emulator_exits(tmp_path):
    import run_photoshop_smoke as smoke

    class DeadRunner:
        dump_dir = tmp_path

        def is_running(self):
            return False

    class UnusedVnc:
        def capture(self, _path):
            raise AssertionError("should not capture after emulator exit")

    with pytest.raises(RuntimeError, match="emulator exited"):
        smoke._capture_settled_filter_canvas(
            DeadRunner(), UnusedVnc(), tmp_path, "09-filter-result")

def test_vm_off_arm_pins_explicit_hybrid_and_scores_the_policy(monkeypatch, tmp_path):
    """#3451: the VM-off arm is a regression baseline on a profile whose default is now
    guest-controlled, so it pins NS_M18_GUEST_VM_OFF=1 and refuses a VM-on policy."""
    import run_photoshop_smoke as smoke
    from run_newworld_benchmark import SlotRunner

    seen = {}

    class Passing(_PassingRunner, SlotRunner):
        def __init__(self, *args, **kwargs):
            SlotRunner.__init__(self, *args, **kwargs)
            seen["env"] = dict(kwargs.get("extra_env") or {})
            self.run_dir = None

        def start(self):
            pass

        def log_text(self):
            return PINNED + "\nclean shutdown\n"

        def attach_console(self, timeout=15.0, *, guarded=True):
            return FakeVnc(self.vnc_port())

    class FakeVnc:
        def __init__(self, port):
            self.port = port

        def close(self):
            pass

    monkeypatch.setattr(smoke, "wait_for_port", lambda _port: True)
    monkeypatch.setattr(smoke, "Vnc", FakeVnc)
    monkeypatch.setattr(smoke, "_capture_state", lambda *args, **kwargs: None)
    monkeypatch.setattr(smoke.drive, "_await_ready", lambda *args, **kwargs: True)
    monkeypatch.setattr(smoke.drive, "clean_shutdown", lambda _code, _log: True)
    env = {"NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT": str(tmp_path / "clean.dsk")}
    code, result, _ = _run_main_with_runner(monkeypatch, tmp_path, Passing, env=env)
    assert code == 0 and seen["env"].get("NS_M18_GUEST_VM_OFF") == "1"
    # The Coherent VM-on arm keeps its explicit =0 and never takes the hybrid pin.
    assert smoke.COHERENT_VMON_EXTRA_ENV["NS_M18_GUEST_VM_OFF"] == "0"


def test_run_photoshop_smoke_has_no_cross_runner_imports():
    import ast
    import run_photoshop_smoke as smoke

    tree = ast.parse(Path(smoke.__file__).read_text())
    offending: list[str] = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                if alias.name.startswith("run_"):
                    offending.append(alias.name)
        elif isinstance(node, ast.ImportFrom):
            mod = node.module or ""
            if mod.startswith("run_"):
                offending.append(mod)
    assert offending == []


def test_quit_photoshop_driver_path_allows_open_photoshop_finder_folder(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke

    folder_win = {
        "index": 0,
        "title": "Adobe Photoshop 7",
        "windowClass": "document",
        "isDialog": False,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 20, "top": 40, "right": 320, "bottom": 280},
        "structBounds": {"left": 18, "top": 22, "right": 322, "bottom": 282},
        "items": [],
    }
    ps_win = {
        "index": 1,
        "title": "Untitled-1",
        "windowClass": "document",
        "isDialog": False,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 40, "top": 60, "right": 440, "bottom": 360},
        "structBounds": {"left": 38, "top": 42, "right": 442, "bottom": 362},
        "items": [],
    }
    snaps = [
        Snapshot({"nonce": "q1", "frontWindowIndex": 1, "windows": [folder_win, ps_win]}),
        Snapshot({"nonce": "q2", "frontWindowIndex": 0, "windows": [folder_win]}),
        Snapshot({"nonce": "q3", "frontWindowIndex": 0, "windows": [folder_win]}),
        Snapshot({"nonce": "q4", "frontWindowIndex": 0, "windows": [folder_win]}),
    ]
    idx = [0]

    def fake_snapshot(_dump_dir, timeout=5.0):
        cur = snaps[min(idx[0], len(snaps) - 1)]
        idx[0] += 1
        return cur

    monkeypatch.setattr(smoke.uidump, "snapshot", fake_snapshot)
    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))

    keys = []

    class FakeVnc:
        def key(self, k):
            keys.append(k)
            if k == "super-q":
                runner.lines.append(
                    "[APP] frontApp='Finder' modal=0 win=0x1 title='Adobe Photoshop 7' ticks=99"
                )

    class FakeRunner:
        dump_dir = tmp_path

        def __init__(self):
            self.lines = [
                "[APP] frontApp='Adobe Photoshop 7.0' modal=0 win=0x2 title='Untitled-1' ticks=10"
            ]

        def is_running(self):
            return True

        def log_text(self):
            return "\n".join(self.lines) + "\n"

    runner = FakeRunner()
    vnc = FakeVnc()
    driver = smoke._make_driver(runner, vnc, tmp_path)
    elapsed = smoke._quit_photoshop(runner, vnc, artifacts=tmp_path, driver=driver)
    assert elapsed >= 0.0
    assert "super-q" in keys


def test_dismiss_default_color_dialog_clears_post_modal_dialogs_via_file_dialog(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke

    def _dlg(title, button_text):
        return {
            "index": 0,
            "title": title,
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 100, "top": 100, "right": 400, "bottom": 240},
            "structBounds": {"left": 98, "top": 82, "right": 402, "bottom": 242},
            "items": [{
                "index": 1,
                "type": "button",
                "text": button_text,
                "rect": {"left": 280, "top": 200, "right": 380, "bottom": 225},
                "enabled": True,
            }],
        }

    snap_list = [
        Snapshot({"nonce": "m1", "frontWindowIndex": 0, "windows": [_dlg("Color Settings", "No")]}),
        Snapshot({"nonce": "m2", "frontWindowIndex": -1, "windows": []}),
    ]
    snap_idx = [0]

    def _next_snap(*_a, **_kw):
        idx = min(snap_idx[0], len(snap_list) - 1)
        snap_idx[0] += 1
        return snap_list[idx]

    monkeypatch.setattr(smoke.uidump, "snapshot", _next_snap)
    monkeypatch.setattr(smoke, "_capture_state", lambda *_a, **_kw: None)
    monkeypatch.setattr(
        smoke.waits,
        "wait_for_app_event",
        lambda *_a, **_kw: smoke.observe.AppEvent(
            ticks=20, app="Adobe Photoshop 7.0", modal=True, win="0x3", title="Color Settings"
        ),
    )

    now = [1.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))

    keys = []
    log_lines = [
        "[APP] frontApp='Adobe Photoshop 7.0' modal=1 win=0x3 title='Color Settings' ticks=20"
    ]

    class FakeVnc:
        def __init__(self):
            self._client = SimpleNamespace(keyPress=self.key)

        def key(self, k):
            keys.append(k)
            if k == "enter":
                log_lines.append(
                    "[APP] frontApp='Adobe Photoshop 7.0' modal=0 win=0x0 title='' ticks=25"
                )

        def held_click(self, _x, _y, **_kw):
            pass

    class FakeRunner:
        dump_dir = tmp_path

        def verify(self):
            pass

        def action(self, callback):
            return callback()

        def is_running(self):
            return True

        def log_text(self):
            return "\n".join(log_lines) + "\n"

    phases = smoke._dismiss_default_color_dialog(
        FakeRunner(), FakeVnc(), tmp_path, 0, lambda _runner: None, phase_started=0.0
    )
    assert "first_modal_s" in phases
    assert "dialogs_to_ready_s" in phases
    assert phases["launch_dialog_actions"] == 1
    assert keys == ["enter"]


def test_wait_for_finder_front_accepts_matching_snapshot(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke

    finder_win = {
        "index": 0,
        "title": "Applications (Mac OS 9)",
        "windowClass": "document",
        "isDialog": False,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 20, "top": 40, "right": 320, "bottom": 280},
        "structBounds": {"left": 18, "top": 22, "right": 322, "bottom": 282},
        "items": [],
    }
    monkeypatch.setattr(
        smoke.uidump,
        "snapshot",
        lambda *_a, **_kw: Snapshot({"nonce": "f1", "frontWindowIndex": 0, "windows": [finder_win]}),
    )
    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))

    class FakeRunner:
        dump_dir = tmp_path

        def verify(self):
            pass

        def log_text(self):
            return "[APP] frontApp='Finder' modal=0 win=0x1 title='Applications (Mac OS 9)' ticks=5\n"

    assert smoke._wait_for_finder_front(FakeRunner(), "Applications (Mac OS 9)", 5.0) is True


def test_exercise_document_standard_new_fill_close_uses_sse2e_seams(monkeypatch, tmp_path):
    from PIL import Image
    import run_photoshop_smoke as smoke

    monkeypatch.delenv("NS_E2E_PHOTOSHOP_OPEN_INSPECT", raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_FILTER", raising=False)
    monkeypatch.setattr(smoke, "_capture_state", lambda *_a, **_kw: None)
    monkeypatch.setattr(
        smoke.scenario,
        "_drive_until",
        lambda *_a, **_kw: smoke.observe.AppEvent(
            ticks=30, app="Adobe Photoshop 7.0", modal=False, win="0x4", title="New"
        ),
    )

    new_win = {
        "index": 0,
        "title": "New",
        "windowClass": "document",
        "isDialog": False,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 100, "top": 80, "right": 420, "bottom": 300},
        "structBounds": {"left": 98, "top": 62, "right": 422, "bottom": 302},
        "items": [],
    }
    doc_win = {
        "index": 0,
        "title": "Untitled-1",
        "windowClass": "document",
        "isDialog": False,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 40, "top": 60, "right": 340, "bottom": 280},
        "structBounds": {"left": 38, "top": 42, "right": 342, "bottom": 282},
        "items": [],
    }
    discard_dlg = {
        "index": 0,
        "title": "Save Changes",
        "windowClass": "dialog",
        "isDialog": True,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 120, "top": 120, "right": 420, "bottom": 240},
        "structBounds": {"left": 118, "top": 102, "right": 422, "bottom": 242},
        "items": [{
            "index": 1,
            "type": "button",
            "text": "Don\u2019t Save",
            "rect": {"left": 240, "top": 200, "right": 330, "bottom": 225},
            "enabled": True,
        }],
    }
    snap_state = {"stage": "new"}

    def fake_snapshot(_dump_dir, timeout=5.0):
        st = snap_state["stage"]
        if st == "new":
            return Snapshot({"nonce": "d1", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [new_win]})
        if st == "doc":
            return Snapshot({"nonce": "d2", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [doc_win]})
        if st == "discard":
            return Snapshot({"nonce": "d3", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [discard_dlg, doc_win]})
        return Snapshot({"nonce": "d4", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": -1, "windows": []})

    monkeypatch.setattr(smoke.uidump, "snapshot", fake_snapshot)
    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))

    events = []

    class FakeVnc:
        def key(self, k):
            events.append(("key", k))
            if k == "enter" and snap_state["stage"] == "new":
                snap_state["stage"] = "doc"
            elif k == "super-w" and snap_state["stage"] == "doc":
                snap_state["stage"] = "discard"

        def held_click(self, x, y, **_kw):
            events.append(("held_click", x, y))
            if snap_state["stage"] == "discard" and (x, y) == (285, 212):
                snap_state["stage"] = "closed"

        def capture(self, path):
            Image.new("RGB", (640, 480), (12, 34, 56)).save(path)

    class FakeRunner:
        dump_dir = tmp_path

        def is_running(self):
            return True

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE t_ms=1 phase=1 from=0000 to=0000\n"

    elapsed = smoke._exercise_document(FakeRunner(), FakeVnc(), tmp_path)
    assert elapsed >= 0.0
    assert ("key", "alt-delete") in events
    assert ("held_click", 285, 212) in events


@pytest.fixture(scope="module")
def filter_route_tiff(tmp_path_factory):
    from PIL import Image

    # These navigation fixtures only read the source. Keep real 4096x4096
    # dimensions and share one compressed input across cases to avoid writing
    # five 48 MiB TIFFs. The discard tests still build and mutate their own.
    path = tmp_path_factory.mktemp("photoshop-filter-route") / "NewSheep Filter Bench.tif"
    Image.new("RGB", (4096, 4096), (10, 20, 30)).save(path, compression="tiff_lzw")
    return path


def test_exercise_document_filter_path_uses_file_dialog_and_menus_fallback(monkeypatch, tmp_path, filter_route_tiff):
    from PIL import Image
    import run_photoshop_smoke as smoke

    monkeypatch.setenv("NS_E2E_PHOTOSHOP_FILTER", "1")
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_OPEN_INSPECT", raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_FILTER_INSPECT", raising=False)
    monkeypatch.setattr(smoke, "FILTER_FIXTURE_HOST", filter_route_tiff)
    monkeypatch.setattr(smoke, "_capture_state", lambda *_a, **_kw: None)
    def _fake_settled(_runner, _vnc, art_dir, stem):
        color = (0, 0, 0) if stem == "06-filter-source" else (128, 128, 128)
        Image.new("RGB", (640, 480), color).save(art_dir / f"{stem}.png")
        return {"samples": 2, "elapsed_s": 0.1, "max_quadrant_white": 0.1}

    monkeypatch.setattr(smoke, "_capture_settled_filter_canvas", _fake_settled)
    monkeypatch.setattr(
        smoke,
        "_host_contention_snapshot",
        lambda *_a, **_kw: {"sample_ok": True},
    )
    monkeypatch.setattr(
        smoke.scenario,
        "_drive_until",
        lambda *_a, **_kw: smoke.observe.AppEvent(
            ticks=30, app="Adobe Photoshop 7.0", modal=False, win="0x4", title="Open"
        ),
    )

    open_dlg = {
        "index": 0,
        "title": "Open",
        "windowClass": "dialog",
        "isDialog": True,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 80, "top": 60, "right": 500, "bottom": 360},
        "structBounds": {"left": 78, "top": 42, "right": 502, "bottom": 362},
        "items": [
            {"index": 1, "type": "button", "text": "Desktop", "rect": {"left": 380, "top": 100, "right": 470, "bottom": 124}, "enabled": True},
            {"index": 2, "type": "button", "text": "Open", "rect": {"left": 380, "top": 310, "right": 470, "bottom": 334}, "enabled": True},
            {"index": 3, "type": "button", "text": "Cancel", "rect": {"left": 270, "top": 310, "right": 360, "bottom": 334}, "enabled": True},
        ],
    }
    doc_win = {
        "index": 0,
        "title": smoke.FILTER_FIXTURE_HOST.name,
        "windowClass": "document",
        "isDialog": False,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 40, "top": 60, "right": 340, "bottom": 280},
        "structBounds": {"left": 38, "top": 42, "right": 342, "bottom": 282},
        "items": [],
    }
    unsharp_win = _unsharp_snapshot().raw["windows"][0]
    discard_dlg = {
        "index": 0,
        "title": "Save Changes",
        "windowClass": "dialog",
        "isDialog": True,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 120, "top": 120, "right": 420, "bottom": 240},
        "structBounds": {"left": 118, "top": 102, "right": 422, "bottom": 242},
        "items": [{
            "index": 1,
            "type": "button",
            "text": "Don\u2019t Save",
            "rect": {"left": 240, "top": 200, "right": 330, "bottom": 225},
            "enabled": True,
        }],
    }
    state = {"stage": "open", "seq": 0}

    def fake_snapshot(_dump_dir, timeout=5.0):
        state["seq"] += 1
        st = state["stage"]
        if st == "open":
            return Snapshot({"nonce": f"f{state['seq']}", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [open_dlg]})
        if st == "doc":
            return Snapshot({"nonce": f"f{state['seq']}", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [doc_win]})
        if st == "unsharp":
            return Snapshot({"nonce": f"f{state['seq']}", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [unsharp_win, doc_win]})
        if st == "discard":
            return Snapshot({"nonce": f"f{state['seq']}", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [discard_dlg, doc_win]})
        return Snapshot({"nonce": f"f{state['seq']}", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": -1, "windows": []})

    monkeypatch.setattr(smoke.uidump, "snapshot", fake_snapshot)
    monkeypatch.setattr(
        smoke.menus,
        "select_submenu",
        lambda *_a, **_kw: (_ for _ in ()).throw(smoke.menus.MenuSelectionError("no menu telemetry")),
    )
    monkeypatch.setattr(
        smoke,
        "_configure_unsharp_settings",
        lambda *_a, **_kw: {"amount": 100, "radius": 2.0, "threshold": 0},
    )
    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))

    events = []

    class FakeVnc:
        def key(self, k):
            events.append(("key", k))
            if k in ("enter", "return") and state["stage"] == "opening_fixture":
                state["stage"] = "doc"
            elif k in ("enter", "return") and state["stage"] == "unsharp":
                state["stage"] = "doc"
            elif k == "super-w" and state["stage"] == "doc":
                state["stage"] = "discard"

        def type_text(self, txt, delay=0.0):
            events.append(("type_text", txt))
            if txt == smoke.FILTER_FIXTURE_HOST.name:
                state["stage"] = "opening_fixture"

        def click(self, x, y, **_kw):
            events.append(("click", x, y))
            if state["stage"] == "opening_fixture":
                state["stage"] = "doc"

        def held_click(self, x, y, **_kw):
            events.append(("held_click", x, y))
            if state["stage"] == "discard" and (x, y) == (285, 212):
                state["stage"] = "closed"

        def open_menu_and_capture(self, _x, path):
            Image.new("RGB", (640, 480), (0, 0, 0)).save(path)

        def open_submenu_and_capture(self, _x, _y, _sx, path):
            Image.new("RGB", (640, 480), (0, 0, 0)).save(path)

        def submenu_select(self, *args, **kwargs):
            events.append(("submenu_select", args))
            state["stage"] = "unsharp"

        def capture(self, path):
            Image.new("RGB", (640, 480), (0, 0, 0)).save(path)

    class FakeRunner:
        dump_dir = tmp_path

        def is_running(self):
            return True

        def _emulator_pid(self):
            return None

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE t_ms=1 phase=1 from=0000 to=0000\n"

    result = smoke._exercise_document(
        FakeRunner(), FakeVnc(), tmp_path
    )
    assert isinstance(result, dict)
    assert result["total_use_s"] >= 0.0
    assert result["filter_s"] >= 0.0
    assert any(ev[0] == "type_text" and ev[1] == smoke.FILTER_FIXTURE_HOST.name for ev in events)
    assert any(ev[0] == "submenu_select" for ev in events)
    assert ("held_click", 285, 212) in events


@pytest.mark.parametrize("mode,expected_match", [
    ("timeout", "Unsharp Mask did not complete within"),
    ("guard", "AF0|0002|dserr"),
    ("guest_exit_wait", "emulator exited while Unsharp Mask was running"),
    ("guest_exit_flag", "emulator exited while Unsharp Mask was running"),
])
def test_exercise_document_filter_unsharp_error_paths(monkeypatch, tmp_path, mode, expected_match, filter_route_tiff):
    from PIL import Image
    import run_photoshop_smoke as smoke

    monkeypatch.setenv("NS_E2E_PHOTOSHOP_FILTER", "1")
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_FILTER_TIMEOUT", "1")
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_OPEN_INSPECT", raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_FILTER_INSPECT", raising=False)
    monkeypatch.setattr(smoke, "FILTER_FIXTURE_HOST", filter_route_tiff)
    monkeypatch.setattr(smoke, "_capture_state", lambda *_a, **_kw: None)
    monkeypatch.setattr(
        smoke,
        "_capture_settled_filter_canvas",
        lambda *_a, **_kw: {"samples": 2, "elapsed_s": 0.1, "max_quadrant_white": 0.1},
    )
    monkeypatch.setattr(
        smoke,
        "_host_contention_snapshot",
        lambda *_a, **_kw: {"sample_ok": True},
    )
    monkeypatch.setattr(
        smoke.scenario,
        "_drive_until",
        lambda *_a, **_kw: smoke.observe.AppEvent(
            ticks=30, app="Adobe Photoshop 7.0", modal=False, win="0x4", title="Open"
        ),
    )

    doc_win = {
        "index": 0,
        "title": smoke.FILTER_FIXTURE_HOST.name,
        "windowClass": "document",
        "isDialog": False,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 40, "top": 60, "right": 340, "bottom": 280},
        "structBounds": {"left": 38, "top": 42, "right": 342, "bottom": 282},
        "items": [],
    }
    unsharp_win = _unsharp_snapshot().raw["windows"][0]
    typed_walk = []
    monkeypatch.setattr(
        smoke.menus,
        "select_submenu",
        lambda *_a, **_kw: (_ for _ in ()).throw(smoke.menus.MenuSelectionError("no menu telemetry")),
    )
    monkeypatch.setattr(
        smoke,
        "_configure_unsharp_settings",
        lambda *_a, **_kw: {"amount": 50, "radius": 1.0, "threshold": 0},
    )

    state = {"stage": "open", "seq": 0, "running": True}
    log_lines = ["[UI-AUTH] AF0-LIVE t_ms=1 phase=1 from=0000 to=0000"]

    def fake_snapshot(_dump_dir, timeout=5.0):
        state["seq"] += 1
        if state["stage"] == "doc":
            return Snapshot({
                "nonce": f"u{state['seq']}",
                "guestWidth": 640,
                "guestHeight": 480,
                "frontWindowIndex": 0,
                "windows": [doc_win],
            })
        if state["stage"] == "unsharp":
            return Snapshot({
                "nonce": f"u{state['seq']}",
                "guestWidth": 640,
                "guestHeight": 480,
                "frontWindowIndex": 0,
                "windows": [unsharp_win, doc_win],
            })
        return Snapshot({
            "nonce": f"u{state['seq']}",
            "guestWidth": 640,
            "guestHeight": 480,
            "frontWindowIndex": 0,
            "windows": [],
        })

    monkeypatch.setattr(smoke.uidump, "snapshot", fake_snapshot)
    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))

    class FakeVnc:
        def type_text(self, text, delay=0.0):
            typed_walk.append(text)
            if text == smoke.FILTER_FIXTURE_HOST.name:
                state["stage"] = "opening_fixture"

        def key(self, k):
            if k in ("enter", "return") and state["stage"] == "opening_fixture":
                state["stage"] = "doc"
            elif k == "enter" and state["stage"] == "unsharp":
                if mode == "guard":
                    log_lines.append("[UI-AUTH] AF0-LIVE t_ms=2 phase=1 from=0000 to=0002")
                elif mode == "guest_exit_wait":
                    state["running"] = False

        def open_menu_and_capture(self, _x, path):
            Image.new("RGB", (640, 480), (0, 0, 0)).save(path)

        def open_submenu_and_capture(self, _x, _y, _sx, path):
            Image.new("RGB", (640, 480), (0, 0, 0)).save(path)

        def submenu_select(self, *_args, **_kwargs):
            state["stage"] = "unsharp"

        def capture(self, path):
            Image.new("RGB", (640, 480), (0, 0, 0)).save(path)

    class FakeRunner:
        dump_dir = tmp_path

        def is_running(self):
            return state["running"]

        def _emulator_pid(self):
            return None

        def log_text(self):
            return "\n".join(log_lines) + "\n"

    if mode == "guest_exit_flag":
        orig_wait_for = smoke.UiDriver.wait_for

        def fail_wait_for(self, predicate, **kwargs):
            if kwargs.get("step") == "photoshop_unsharp_mask_complete":
                state["running"] = False
                raise smoke.waits.WaitTimeoutError(
                    "rpc timed out",
                    step="photoshop_unsharp_mask_complete",
                    timeout=1.0,
                    attempts=1,
                )
            return orig_wait_for(self, predicate, **kwargs)

        monkeypatch.setattr(smoke.UiDriver, "wait_for", fail_wait_for)

    with pytest.raises(RuntimeError, match=expected_match) as exc_info:
        smoke._exercise_document(FakeRunner(), FakeVnc(), tmp_path)
    assert not isinstance(exc_info.value, AttributeError)
    assert tuple(typed_walk) == smoke.guest_walk(filter_route_tiff)


def test_quit_photoshop_legacy_poll_accepts_zero_elapsed(monkeypatch, tmp_path):
    import run_photoshop_smoke as smoke

    monkeypatch.setattr(smoke.time, "monotonic", lambda: 10.0)
    sleeps = [0]

    def bounded_sleep(_secs):
        sleeps[0] += 1
        if sleeps[0] > 3:
            raise AssertionError("wait_until did not accept elapsed == 0.0 on poll")

    monkeypatch.setattr(smoke.time, "sleep", bounded_sleep)
    lines = ["[APP] frontApp='Adobe Photoshop 7.0' modal=0 win=0x2 title='Untitled-1' ticks=9"]

    class FakeVnc:
        def key(self, k):
            if k == "super-q":
                lines.extend([
                    "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=10",
                    "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=11",
                    "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=12",
                    "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=13",
                ])

    class FakeRunner:
        dump_dir = tmp_path

        def is_running(self):
            return True

        def log_text(self):
            return "\n".join(lines) + "\n"

    elapsed = smoke._quit_photoshop(FakeRunner(), FakeVnc(), driver=None)
    assert elapsed == 0.0


def test_exercise_document_close_sends_super_w_despite_transient_empty_title(monkeypatch, tmp_path):
    from PIL import Image
    import run_photoshop_smoke as smoke

    monkeypatch.delenv("NS_E2E_PHOTOSHOP_OPEN_INSPECT", raising=False)
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_FILTER", raising=False)
    monkeypatch.setattr(smoke, "_capture_state", lambda *_a, **_kw: None)
    monkeypatch.setattr(
        smoke.scenario,
        "_drive_until",
        lambda *_a, **_kw: smoke.observe.AppEvent(
            ticks=30, app="Adobe Photoshop 7.0", modal=False, win="0x4", title="New"
        ),
    )

    new_win = {
        "index": 0,
        "title": "New",
        "windowClass": "document",
        "isDialog": False,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 100, "top": 80, "right": 420, "bottom": 300},
        "structBounds": {"left": 98, "top": 62, "right": 422, "bottom": 302},
        "items": [],
    }
    doc_win = {
        "index": 0,
        "title": "Untitled-1",
        "windowClass": "document",
        "isDialog": False,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 40, "top": 60, "right": 340, "bottom": 280},
        "structBounds": {"left": 38, "top": 42, "right": 342, "bottom": 282},
        "items": [],
    }
    empty_title_win = {**doc_win, "title": ""}
    discard_dlg = {
        "index": 0,
        "title": "Save Changes",
        "windowClass": "dialog",
        "isDialog": True,
        "active": True,
        "visible": True,
        "collapsed": False,
        "contentBounds": {"left": 120, "top": 120, "right": 420, "bottom": 240},
        "structBounds": {"left": 118, "top": 102, "right": 422, "bottom": 242},
        "items": [{
            "index": 1,
            "type": "button",
            "text": "Don\u2019t Save",
            "rect": {"left": 240, "top": 200, "right": 330, "bottom": 225},
            "enabled": True,
        }],
    }
    snap_state = {"stage": "new", "fill_done": False}

    def fake_snapshot(_dump_dir, timeout=5.0):
        st = snap_state["stage"]
        if st == "new":
            return Snapshot({"nonce": "e1", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [new_win]})
        if st == "doc":
            win = empty_title_win if snap_state["fill_done"] else doc_win
            return Snapshot({"nonce": "e2", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [win]})
        if st == "discard":
            return Snapshot({"nonce": "e3", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": 0, "windows": [discard_dlg, doc_win]})
        return Snapshot({"nonce": "e4", "guestWidth": 640, "guestHeight": 480, "frontWindowIndex": -1, "windows": []})

    monkeypatch.setattr(smoke.uidump, "snapshot", fake_snapshot)
    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))

    events = []

    class FakeVnc:
        def key(self, k):
            events.append(("key", k))
            if k == "enter" and snap_state["stage"] == "new":
                snap_state["stage"] = "doc"
            elif k == "alt-delete":
                snap_state["fill_done"] = True
            elif k == "super-w" and snap_state["stage"] == "doc":
                snap_state["stage"] = "discard"

        def held_click(self, x, y, **_kw):
            events.append(("held_click", x, y))
            if snap_state["stage"] == "discard" and (x, y) == (285, 212):
                snap_state["stage"] = "closed"

        def capture(self, path):
            Image.new("RGB", (640, 480), (12, 34, 56)).save(path)

    class FakeRunner:
        dump_dir = tmp_path

        def is_running(self):
            return True

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE t_ms=1 phase=1 from=0000 to=0000\n"

    smoke._exercise_document(FakeRunner(), FakeVnc(), tmp_path)
    assert ("key", "super-w") in events
    assert ("held_click", 285, 212) in events


def test_quit_photoshop_driver_path_uses_foreground_snapshots_and_qualified_guard(
    monkeypatch, tmp_path
):
    import run_photoshop_smoke as smoke

    assert smoke.COHERENT_VMON_EXTRA_ENV["NS_UI_FOREGROUND_SNAPSHOT"] == "1"
    seen = {}

    class Runner:
        extra_env = {"NS_UI_FOREGROUND_SNAPSHOT": "1"}
        dump_dir = tmp_path

        def is_running(self):
            return True

        def log_text(self):
            return "[APP] frontApp='Finder' modal=0 win=0x1 title='Adobe Photoshop 7' ticks=40\n"

    def fake_quit(*_a, **kwargs):
        seen["fg"] = bool(smoke.uidump._foreground_requests.get())
        seen["qualified"] = kwargs.get("qualified")
        return None

    monkeypatch.setattr(smoke.finder_mod, "quit_to_finder", fake_quit)
    smoke._quit_photoshop(Runner(), object(), artifacts=tmp_path, driver=object())
    assert seen == {"fg": True, "qualified": True}

    monkeypatch.undo()

    class MissingGateRunner(Runner):
        extra_env = {"NS_M18_GUEST_VM_OFF": "1"}

    with pytest.raises(ValueError, match="NS_UI_FOREGROUND_SNAPSHOT"):
        smoke._quit_photoshop(MissingGateRunner(), object(), artifacts=tmp_path, driver=object())


def test_exercise_document_filter_open_uses_guest_walk_path(monkeypatch, tmp_path):
    """#3761 guard: Nav Services filter open drives super-d + full guest_walk + window wait."""
    from contextlib import nullcontext
    from pathlib import Path
    from types import SimpleNamespace
    import run_photoshop_smoke as smoke
    import sse2e.photoshop_workload as photoshop_workload

    fixture = Path("/Users/Shared/NewSheep/Photoshop Bench/NewSheep Filter Bench.tif")
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_FILTER", "1")
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_FILTER_INSPECT", "1")
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_OPEN_INSPECT", raising=False)
    monkeypatch.setattr(smoke, "FILTER_FIXTURE_HOST", fixture)
    monkeypatch.setattr(Path, "is_file", lambda self: self == fixture)
    monkeypatch.setattr(smoke, "file_sha256", lambda _p: "deadbeef")
    monkeypatch.setattr(photoshop_workload, "file_sha256", lambda _p: "deadbeef")
    monkeypatch.setattr(smoke.Image, "open", lambda _p: nullcontext(SimpleNamespace(size=(4096, 4096))))
    monkeypatch.setattr(smoke, "_capture_state", lambda *_a, **_kw: None)
    monkeypatch.setattr(smoke, "_capture_settled_filter_canvas", lambda *_a, **_kw: {"samples": 1})
    monkeypatch.setattr(smoke.time, "sleep", lambda _s: None)
    monkeypatch.setattr(
        smoke.scenario,
        "_drive_until",
        lambda *_a, **_kw: smoke.observe.AppEvent(
            ticks=30, app="Adobe Photoshop 7.0", modal=False, win="0x4", title="Open"
        ),
    )

    def _forbid_classic_file_dialog(*_a, **_kw):
        raise AssertionError("Nav Services Open dialog must not use file_dialog uidump checks")

    monkeypatch.setattr(smoke.file_dialog, "navigate_in_dialog", _forbid_classic_file_dialog)
    monkeypatch.setattr(smoke.file_dialog, "open_file", _forbid_classic_file_dialog)

    events = []
    window_waits = []

    class StopAfterInspectClose:
        def key(self, k):
            events.append(("key", k))

        def type_text(self, text, delay=0.0):
            events.append(("type_text", text))

        def open_menu_and_capture(self, *_a):
            pass

        def open_submenu_and_capture(self, *_a):
            pass

    class FakeDriver:
        def wait_for_window(self, **kwargs):
            window_waits.append(kwargs)
            return Snapshot({
                "nonce": "doc1",
                "guestWidth": 640,
                "guestHeight": 480,
                "frontWindowIndex": 0,
                "windows": [{
                    "index": 0,
                    "title": fixture.name,
                    "windowClass": "document",
                    "isDialog": False,
                    "active": True,
                    "visible": True,
                    "collapsed": False,
                    "contentBounds": {"left": 40, "top": 60, "right": 340, "bottom": 280},
                    "structBounds": {"left": 38, "top": 42, "right": 342, "bottom": 282},
                    "items": [],
                }],
            })

        def wait_for(self, *_a, **_kw):
            return None

    class FakeRunner:
        dump_dir = tmp_path

    monkeypatch.setattr(smoke, "_make_driver", lambda *_a, **_kw: FakeDriver())
    smoke._exercise_document(FakeRunner(), StopAfterInspectClose(), tmp_path)

    assert events[0] == ("key", "super-d")
    assert [ev for ev in events if ev[0] == "type_text"] == [
        ("type_text", part)
        for part in ("Unix", "Users", "Shared", "NewSheep", "Photoshop Bench", "NewSheep Filter Bench.tif")
    ]
    assert len(window_waits) == 1
    assert window_waits[0]["title_contains"] == "NewSheep Filter Bench"
    assert window_waits[0]["window_class"] == "document"
    assert window_waits[0]["timeout"] == 90.0


@pytest.mark.parametrize(
    "argv,env_slot,want_slot,want_exclusive,want_func,want_shared",
    [
        ([], None, 3, True, False, False),
        (["--shared-slot"], None, None, False, True, True),
        (["--shared-slot", "--slot", "5"], None, 5, False, True, True),
        (["--shared-slot"], "4", 4, False, True, True),
    ],
)
def test_vmoff_shared_slot_opt_in_and_default_unchanged(
    monkeypatch, tmp_path, argv, env_slot, want_slot, want_exclusive, want_func, want_shared
):
    """#3761: --shared-slot opts VM-off into shared functional admission while default stays exclusive."""
    from pathlib import Path
    import run_photoshop_smoke as smoke

    canonical = tmp_path / "photoshop701-clean-benchmark-v2.dsk"
    canonical.write_bytes(b"synthetic source")
    artifacts = tmp_path / "artifacts"
    seen = {}

    class StopEarly(BaseException):
        pass

    class FakeVmoffRunner:
        def __init__(self, media, dump_dir, slot, *, profile, timeout, slot_exclusive,
                     extra_env, emulator_args, native=None, functional_admission=False):
            seen["runner_args"] = {
                "profile": profile,
                "slot": slot,
                "slot_exclusive": slot_exclusive,
                "functional_admission": functional_admission,
                "native": native,
            }
            self.boot_admission = {"mode": "shared", "owner_pid": 42}

        def start(self):
            raise StopEarly("stop after runner init")

        def read_scored_boot_log(self):
            return ""

        def terminate(self):
            return None

        def close(self):
            return None

    monkeypatch.setattr(smoke, "DEFAULT_DISK", canonical)
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(canonical))
    for var in (
        "NS_E2E_PHOTOSHOP_VMON",
        "NS_E2E_PHOTOSHOP_COHERENT_VMON",
        "NS_E2E_PHOTOSHOP_FILTER",
        smoke.REQUIRE_HEARTBEAT_QUIET_ENV,
    ):
        monkeypatch.delenv(var, raising=False)
    if env_slot is None:
        monkeypatch.delenv("NS_E2E_SLOT", raising=False)
    else:
        monkeypatch.setenv("NS_E2E_SLOT", env_slot)
    monkeypatch.setattr(smoke, "_artifact_dir", lambda: (artifacts.mkdir(), artifacts)[1])
    monkeypatch.setattr(smoke, "_clone_disk", lambda _s, out: Path(out).write_bytes(b"clone"))
    stub_runner_constructor(monkeypatch, smoke, FakeVmoffRunner)

    with pytest.raises(StopEarly):
        smoke.main(argv)

    assert seen["runner_args"] == {
        "profile": smoke.PROFILE,
        "slot": want_slot,
        "slot_exclusive": want_exclusive,
        "functional_admission": want_func,
        "native": None,
    }
    if want_shared:
        assert seen["runner_args"]["functional_admission"] is True


def test_shared_slot_refused_under_heartbeat_quiet(monkeypatch, tmp_path):
    """#3761: --shared-slot cannot run inside scored NS_E2E_REQUIRE_HEARTBEAT_QUIET children."""
    from pathlib import Path
    import run_photoshop_smoke as smoke

    canonical = tmp_path / "photoshop701-clean-benchmark-v2.dsk"
    canonical.write_bytes(b"synthetic source")
    monkeypatch.setattr(smoke, "DEFAULT_DISK", canonical)
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(canonical))
    monkeypatch.setenv(smoke.REQUIRE_HEARTBEAT_QUIET_ENV, "1")
    monkeypatch.setattr(smoke, "_artifact_dir", lambda: (tmp_path / "artifacts").mkdir() or (tmp_path / "artifacts"))
    monkeypatch.setattr(smoke, "_clone_disk", lambda *_a: Path("/nonexistent"))

    class ForbiddenRunner:
        def __init__(self, *_a, **_kw):
            raise AssertionError("SlotRunner must not be constructed under heartbeat-quiet")

    stub_runner_constructor(monkeypatch, smoke, ForbiddenRunner)
    assert smoke.main(["--shared-slot"]) == 2
    run = {"shared_slot": True}
    assert smoke._run_smoke(run) == 1
    assert "heartbeat-quiet" in str(run["result"]["error"])
