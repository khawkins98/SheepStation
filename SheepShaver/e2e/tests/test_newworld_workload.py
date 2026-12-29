import json
import subprocess
from types import SimpleNamespace

import pytest
from runner_fixture import stub_runner_constructor

import run_newworld_workload as workload
import run_newworld_benchmark as benchmark
import test_newworld_benchmark as bench_tests


@pytest.fixture
def owned_slot(tmp_path, monkeypatch):
    return bench_tests.owned_slot.__wrapped__(tmp_path, monkeypatch)


def action_exit_scenario(slot, scenario, monkeypatch=None):
    return bench_tests.action_exit_scenario(slot, scenario, monkeypatch)


@pytest.fixture
def pinball_wait(monkeypatch, tmp_path):
    clock = SimpleNamespace(now=0.0)
    monkeypatch.setattr(workload.time, "monotonic", lambda: clock.now)
    def sleep(seconds):
        clock.now += seconds
    monkeypatch.setattr(workload.time, "sleep", sleep)
    inputs = []
    runner = SimpleNamespace(action=lambda callback: callback())
    vnc = SimpleNamespace(key=lambda value: inputs.append(value),
                          held_click=lambda *point: inputs.append(point))
    return clock, runner, vnc, inputs, tmp_path


def pinball_snapshot(ready=False, dialog=None):
    def find(**kwargs):
        assert kwargs == dict(title="Ultra Pinball", visible=True)
        return [object()] if ready else []
    return SimpleNamespace(find=find, front_dialog=lambda: dialog)


def test_pinball_launch_delayed_observation_within_original_deadline(monkeypatch, pinball_wait):
    clock, runner, vnc, inputs, path = pinball_wait
    calls = []
    def snapshot(_path, *, timeout):
        calls.append(timeout)
        if len(calls) == 1:
            clock.now += timeout
            raise TimeoutError("missing fresh nonce")
        clock.now += 2
        return pinball_snapshot(ready=True)
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    workload._wait_for_pinball_window(runner, vnc, path)
    assert clock.now == 7
    assert calls == [5, 5]
    assert inputs == []


def test_pinball_launch_timeout_does_not_reset_deadline(monkeypatch, pinball_wait):
    clock, runner, vnc, inputs, path = pinball_wait
    calls = []
    def snapshot(_path, *, timeout):
        calls.append(timeout)
        clock.now += timeout
        raise TimeoutError("still missing")
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    with pytest.raises(RuntimeError, match="game window"):
        workload._wait_for_pinball_window(runner, vnc, path)
    assert clock.now == 30
    assert calls == [5] * 6
    assert inputs == []


def test_pinball_launch_clamps_final_request_and_rejects_late_reply(monkeypatch, pinball_wait):
    clock, runner, vnc, inputs, path = pinball_wait
    calls = []
    def snapshot(_path, *, timeout):
        calls.append(timeout)
        if len(calls) == 1:
            clock.now = 28.5
            return pinball_snapshot()
        clock.now += timeout
        return pinball_snapshot(ready=True)
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    with pytest.raises(RuntimeError, match="game window"):
        workload._wait_for_pinball_window(runner, vnc, path)
    assert calls == [5, .5]
    assert clock.now == 30
    assert inputs == []


@pytest.mark.parametrize("error", [workload.LifecycleLeaseError("stale lease"),
                                   ValueError("malformed snapshot")])
def test_pinball_launch_does_not_retry_other_errors(monkeypatch, pinball_wait, error):
    _, runner, vnc, inputs, path = pinball_wait
    calls = []
    def action(callback):
        calls.append(callback)
        raise error
    runner.action = action
    with pytest.raises(type(error), match=str(error)):
        workload._wait_for_pinball_window(runner, vnc, path)
    assert len(calls) == 1
    assert inputs == []


def test_pinball_launch_empty_window_is_not_ready(monkeypatch, pinball_wait):
    clock, runner, vnc, inputs, path = pinball_wait
    monkeypatch.setattr(workload.uidump, "snapshot", lambda *_a, **_k: pinball_snapshot())
    with pytest.raises(RuntimeError, match="game window"):
        workload._wait_for_pinball_window(runner, vnc, path)
    assert clock.now == 30
    assert inputs == []


def test_pinball_launch_dialog_inputs_still_require_game(monkeypatch, pinball_wait):
    clock, runner, vnc, inputs, path = pinball_wait
    dialog = object()
    snapshots = iter([pinball_snapshot(dialog=dialog), pinball_snapshot(ready=True)])
    monkeypatch.setattr(workload.uidump, "snapshot", lambda *_a, **_k: next(snapshots))
    def find_item(observed, **kwargs):
        assert observed is dialog
        assert kwargs == dict(text="OK", type="button")
        return SimpleNamespace(rect=SimpleNamespace(center=(123, 45)))
    monkeypatch.setattr(workload.uidump, "find_item", find_item)
    workload._wait_for_pinball_window(runner, vnc, path)
    assert inputs == ["enter", (123, 45)]
    assert clock.now == 2


def test_pinball_launch_does_not_click_after_deadline(monkeypatch, pinball_wait):
    clock, runner, vnc, inputs, path = pinball_wait
    def snapshot(*_a, **_k):
        clock.now = 29.5
        return pinball_snapshot(dialog=object())
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    monkeypatch.setattr(workload.uidump, "find_item", lambda *_a, **_k:
                        SimpleNamespace(rect=SimpleNamespace(center=(123, 45))))
    with pytest.raises(RuntimeError, match="game window"):
        workload._wait_for_pinball_window(runner, vnc, path)
    assert inputs == ["enter"]
    assert clock.now == 30


@pytest.mark.parametrize("scenario", ["guest_exit", "rollover"])
def test_pinball_launch_real_lease_refusal_is_not_retried(
        owned_slot, monkeypatch, tmp_path, scenario):
    runner, proc, *_ = owned_slot
    proc.stdout = iter([])
    runner.start()
    trigger, _ = action_exit_scenario(owned_slot, scenario, monkeypatch)
    calls = []
    def snapshot(*_a, **_k):
        calls.append(1)
        trigger()
        raise TimeoutError("observation timed out as identity changed")
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    with pytest.raises(workload.LifecycleLeaseError):
        workload._wait_for_pinball_window(runner, SimpleNamespace(), tmp_path)
    assert calls == [1]


def finder_snapshot(front_title=None, nonce="n0"):
    front = None if front_title is None else SimpleNamespace(title=front_title)
    return SimpleNamespace(front_window=lambda: front, nonce=nonce)


def test_finder_front_positive_returns_on_first_matching_reply(monkeypatch, pinball_wait):
    clock, runner, _vnc, inputs, path = pinball_wait
    def snapshot(_path, *, timeout):
        clock.now += 0.3
        return finder_snapshot("E2E Apps", nonce="a1")
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    evidence = workload._await_finder_front(runner, path, "E2E Apps")
    assert evidence["outcome"] == "front"
    assert evidence["elapsed_s"] == 0.3
    assert [a["outcome"] for a in evidence["attempts"]] == ["front"]
    assert evidence["attempts"][0]["nonce"] == "a1"
    assert inputs == []


def test_finder_front_delayed_open_is_observed_within_deadline(monkeypatch, pinball_wait):
    clock, runner, _vnc, _inputs, path = pinball_wait
    calls = []
    def snapshot(_path, *, timeout):
        calls.append(timeout)
        if len(calls) == 1:
            clock.now += timeout
            raise TimeoutError("no fresh nonce")
        clock.now += 1
        return finder_snapshot("Desktop" if len(calls) == 2 else "3D Pinball Demo")
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    evidence = workload._await_finder_front(runner, path, "3D Pinball Demo")
    assert evidence["outcome"] == "front"
    assert [a["outcome"] for a in evidence["attempts"]] == ["no-reply", "not-front", "front"]
    # 5 s missing reply, 1 s wrong window, 0.5 s pacing, 1 s matching reply.
    assert clock.now == 7.5
    assert calls == [5, 5, 3.5]


def test_finder_front_timeout_keeps_one_deadline_and_every_attempt(monkeypatch, pinball_wait):
    clock, runner, _vnc, _inputs, path = pinball_wait
    def snapshot(_path, *, timeout):
        clock.now += 1
        return finder_snapshot("Desktop")
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    evidence = workload._await_finder_front(runner, path, "E2E Apps")
    assert evidence["outcome"] == "timeout"
    assert clock.now == 10
    assert len(evidence["attempts"]) == 7
    assert evidence["attempts"][-1]["outcome"] == "late"
    assert all(a["front"] == "Desktop" for a in evidence["attempts"])


def test_finder_front_clamps_last_request_and_rejects_late_reply(monkeypatch, pinball_wait):
    clock, runner, _vnc, _inputs, path = pinball_wait
    calls = []
    def snapshot(_path, *, timeout):
        calls.append(timeout)
        if len(calls) == 1:
            clock.now = 9.0
            return finder_snapshot("Desktop")
        clock.now += timeout
        return finder_snapshot("E2E Apps")
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    evidence = workload._await_finder_front(runner, path, "E2E Apps")
    assert calls == [5, .5]
    assert evidence["outcome"] == "timeout"
    assert [a["outcome"] for a in evidence["attempts"]] == ["not-front", "late"]
    assert clock.now == 10


@pytest.mark.parametrize("error", [workload.LifecycleLeaseError("stale lease"),
                                   ValueError("malformed snapshot")])
def test_finder_front_does_not_retry_other_errors(pinball_wait, error):
    _clock, runner, _vnc, _inputs, path = pinball_wait
    calls = []
    def action(callback):
        calls.append(callback)
        raise error
    runner.action = action
    with pytest.raises(type(error), match=str(error)):
        workload._await_finder_front(runner, path, "E2E Apps")
    assert len(calls) == 1


@pytest.mark.parametrize("scenario", ["guest_exit", "rollover"])
def test_finder_front_stale_identity_is_refused_not_retried(
        owned_slot, monkeypatch, tmp_path, scenario):
    runner, proc, *_ = owned_slot
    proc.stdout = iter([])
    runner.start()
    trigger, _ = action_exit_scenario(owned_slot, scenario, monkeypatch)
    calls = []
    def snapshot(*_a, **_k):
        calls.append(1)
        trigger()
        # A reply naming the target must not be accepted from a changed identity.
        return finder_snapshot("E2E Apps")
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    with pytest.raises(workload.LifecycleLeaseError):
        workload._await_finder_front(runner, tmp_path, "E2E Apps")
    assert calls == [1]


class NavigationVnc:
    def __init__(self, inputs):
        self.inputs = inputs
    def type_text(self, text, delay=None):
        self.inputs.append(("type", text))
    def key(self, value):
        self.inputs.append(("key", value))


def _setup_focus(monkeypatch, *titles):
    # Pre-Open transport is independent of the scripted post-Open observation.
    frames = iter(_make_uidump_snap([_desktop_win() if title == "Desktop" else _doc_win(title)],
                                    nonce=f"focus-{n}") for n, title in enumerate(titles))
    monkeypatch.setattr(workload.session.FilePollSnapshotTransport, "snapshot",
                        lambda self, timeout: next(frames))


def test_open_finder_window_keeps_input_sequence_and_retains_attempts(
        monkeypatch, pinball_wait):
    clock, runner, _vnc, _inputs, path = pinball_wait
    inputs = []
    monkeypatch.setattr(workload.uidump, "snapshot",
                        lambda *_a, **_k: finder_snapshot("E2E Apps"))
    _setup_focus(monkeypatch, "Desktop", "Desktop")
    navigation = []
    workload._open_finder_window(runner, NavigationVnc(inputs), path, path,
                                 "E2E Apps", navigation)
    assert inputs == [("type", "E2E Apps"), ("key", "super-o")]
    # Only the 0.5 s select settle remains; the blind 2 s post-open wait is gone.
    assert clock.now == 0.5
    retained = json.loads((path / "finder-navigation.json").read_text())
    assert retained == navigation
    assert retained[0]["title"] == "E2E Apps" and retained[0]["outcome"] == "front"


def test_launch_refuses_to_type_the_app_into_an_unconfirmed_window(
        monkeypatch, pinball_wait):
    clock, runner, _vnc, _inputs, path = pinball_wait
    inputs = []
    monkeypatch.setattr(workload.uidump, "snapshot",
                        lambda *_a, **_k: finder_snapshot("E2E Apps"))
    _setup_focus(monkeypatch, "Desktop", "Desktop", "Desktop", "E2E Apps", "E2E Apps")
    captures = []
    monkeypatch.setattr(workload, "_capture_state",
                        lambda _vnc, _dump, _art, stem, _runner=None: captures.append(stem))
    monkeypatch.setattr(workload.scenario, "_nlines", lambda _runner: 0)
    def never_launch(*_a, **_k):
        raise AssertionError("application launch must not start")
    monkeypatch.setattr(workload.scenario, "_await_since", never_launch)
    with pytest.raises(RuntimeError, match="'3D Pinball Demo' to the front within 10s"):
        workload._launch(runner, NavigationVnc(inputs), path, path,
                         workload.WORKLOADS["pinball-smoke"])
    assert captures == ["01-apps-volume"]
    # Pinball's folder and application share one name, so exactly one type-to-select
    # of it means the folder was typed and the application never was.
    assert workload.WORKLOADS["pinball-smoke"].app == "3D Pinball Demo"
    assert inputs.count(("type", "3D Pinball Demo")) == 1
    retained = json.loads((path / "finder-navigation.json").read_text())
    assert [step["outcome"] for step in retained] == ["front", "timeout"]


def test_build_media_seeds_only_disposable_locked_boot(tmp_path, monkeypatch):
    boot = tmp_path / "boot.dsk"
    apps = tmp_path / "apps.dsk"
    output = tmp_path / "derived.dsk"
    boot.write_bytes(b"boot")
    apps.write_bytes(b"apps")
    calls = []

    def fake_run(argv, **kwargs):
        calls.append(tuple(str(value) for value in argv))
        if "graft" in argv:
            output.write_bytes(b"derived")
        return subprocess.CompletedProcess(argv, 0, "", "")

    monkeypatch.setenv("NS_E2E_NEWWORLD_BOOT", str(boot))
    monkeypatch.setattr(workload.subprocess, "run", fake_run)

    assert workload._build_media(output, apps) == boot
    assert any("graft" in call for call in calls)
    assert ("hmkdir", ":Desktop Folder") in calls
    assert not any("set-status" in call for call in calls)


def test_pinball_workload_has_bounded_gameplay_inputs():
    pinball = workload.WORKLOADS["pinball-smoke"]
    assert pinball.app == "3D Pinball Demo"
    assert {key for _, key in pinball.activity} >= {
        "enter", "down", "ctrl", "shift", "space",
    }
    assert 10.0 <= sum(delay for delay, _ in pinball.activity) <= 20.0


def test_workload_lease_refusal_is_not_a_guest_failure(tmp_path, monkeypatch, capsys):
    apps = tmp_path / "apps.dsk"
    apps.write_bytes(b"fixture")
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    # _single_run sets this directly; register its prior value for restoration
    # so the refusal fixture cannot contaminate later release-baseline tests.
    monkeypatch.setenv("NS_E2E_PHASE_PROFILE", "0")
    monkeypatch.setenv("NS_E2E_APPSDISK", str(apps))
    monkeypatch.setattr(workload, "_artifact_dir", lambda name: artifacts)
    monkeypatch.setattr(workload, "_build_media", lambda *args: apps)
    monkeypatch.setattr(workload, "_validated_asset_sha", lambda *args: "fixture-sha")
    monkeypatch.setattr(workload, "_workload_identity", lambda *args: ("fixture", {}))
    class RefusedRunner:
        proc = None
        def __init__(self, *args, **kwargs):
            pass
        def start(self):
            raise benchmark.LifecycleLeaseError("foreign lease")
        def log_text(self):
            return "wrapper diagnostics only"
        def terminate(self):
            pass
        def is_running(self):
            return False
    stub_runner_constructor(monkeypatch, workload, RefusedRunner)
    assert workload._single_run(["runner", "pinball-smoke"]) == 4
    assert json.loads((artifacts / "refusal.json").read_text()) == {
        "verdict": "FATAL-HARNESS", "reason": "foreign lease"}
    assert not (artifacts / "result.json").exists()
    assert "FATAL-HARNESS:" in capsys.readouterr().out


@pytest.mark.parametrize("scenario,code,verdict", [
    ("guest_exit", 1, "FAIL"),
    ("rollover", 4, "FATAL-HARNESS"),
    ("foreign_binary", 4, "FATAL-HARNESS"),
    ("successor", 4, "FATAL-HARNESS"),
])
def test_workload_action_refusal_is_classified(
        owned_slot, tmp_path, monkeypatch, capsys, scenario, code, verdict):
    """#1879: our own guest exiting during a live VNC action is a guest FAIL.

    Real SlotRunner lease guards and settle; synthetic boot/media.  Identity
    loss (rollover, foreign binary, successor during the settle) stays
    FATAL-HARNESS and no successor file is read.
    """
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "vnc")
    monkeypatch.setattr(runner, "console_transport", "vnc")
    apps = tmp_path / "apps.dsk"
    apps.write_bytes(b"fixture")
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    work = tmp_path / "work"
    monkeypatch.setenv("NS_E2E_PHASE_PROFILE", "0")
    monkeypatch.setenv("NS_E2E_APPSDISK", str(apps))
    monkeypatch.setattr(workload, "_artifact_dir", lambda name: artifacts)
    monkeypatch.setattr(workload.tempfile, "mkdtemp",
                        lambda **kwargs: (work.mkdir(), str(work))[1])
    monkeypatch.setattr(workload, "_build_media", lambda *args: apps)
    monkeypatch.setattr(workload, "_validated_asset_sha", lambda *args: "fixture-sha")
    monkeypatch.setattr(workload, "_workload_identity", lambda *args: ("fixture", {}))
    stub_runner_constructor(monkeypatch, workload, lambda *args, **kwargs: runner)
    monkeypatch.setattr(workload.drive, "_await_boot_ready",
                        lambda *args: SimpleNamespace(modal=False))
    monkeypatch.setattr(workload.drive, "_await_ready", lambda *args, **kwargs: True)
    monkeypatch.setattr(workload, "wait_for_port", lambda *args, **kwargs: True)
    trigger, state = action_exit_scenario(owned_slot, scenario, monkeypatch)
    sent = []
    class Client:
        def key(self, key):
            sent.append(key)
            trigger()
        def type_text(self, text, delay=0.0):
            sent.append(text)
        def close(self):
            pass
    monkeypatch.setattr(workload, "Vnc", lambda port: Client())
    # The first guest-visible action exits the guest; nothing may follow it.
    monkeypatch.setattr(workload, "_launch",
                        lambda r, vnc, *args: (vnc.key("launch"), sent.append("after"))[0])

    assert workload._single_run(["runner", "pinball-smoke"]) == code
    assert sent == ["launch"]
    out = capsys.readouterr().out
    if verdict == "FAIL":
        record = json.loads((artifacts / "guest-exit.json").read_text())
        assert record["verdict"] == "FAIL"
        assert record["slot_outcome"]["exit"] == 70
        assert "(slot EXIT=70 TIMED_OUT=0)" in out
        assert not (artifacts / "refusal.json").exists()
        assert "FATAL-HARNESS" not in out
        # The finally path reads the settled, pinned run's log.
        assert (artifacts / "emulator.log").read_text() == "owned log\n"
    else:
        assert json.loads((artifacts / "refusal.json").read_text())["verdict"] == verdict
        assert not (artifacts / "guest-exit.json").exists()
        assert "FATAL-HARNESS:" in out
    assert not (artifacts / "result.json").exists()
    if state["successor"] is not None:
        assert not [p for p in state["opened"] if state["successor"] in (p, *p.parents)]


def test_capture_does_not_swallow_lease_refusal(tmp_path):
    class RefusedVnc:
        def capture(self, path):
            raise benchmark.LifecycleLeaseError("replacement")
    with pytest.raises(benchmark.LifecycleLeaseError, match="replacement"):
        workload._capture_state(RefusedVnc(), tmp_path, tmp_path, "capture")
    assert not (tmp_path / "capture-capture-error.txt").exists()


def test_one_per_arm_ab_uses_batch_instead_of_unprovenanced_single_run(monkeypatch):
    calls = []
    monkeypatch.setenv("NS_E2E_WORKLOAD_AB", "1")
    monkeypatch.setenv("NS_E2E_WORKLOAD_RUNS", "1")
    monkeypatch.setattr(workload, "_run_batch", lambda argv, runs: (
        calls.append(("batch", runs)) or 7
    ))
    monkeypatch.setattr(workload, "_single_run", lambda argv: (
        calls.append(("single", 1)) or 8
    ))

    assert workload.main(["runner", "pinball-smoke"]) == 7
    assert calls == [("batch", 1)]


def test_owner_observer_is_explicitly_forwarded_to_isolated_launch(monkeypatch):
    commands = []

    class FakeProcess:
        pid = 101
        stdout = []

        def poll(self):
            return 1

    monkeypatch.setenv("NS_E2E_CHAIN_OWNER_PROFILE", "1")
    monkeypatch.setattr(benchmark.subprocess, "Popen", lambda command, **_kwargs: (
        commands.append(command) or FakeProcess()
    ))
    runner = benchmark.SlotRunner(workload.Path("media"), workload.Path("dump"), 3)
    monkeypatch.setattr(benchmark, "wait_for_lifecycle_lease", lambda *a, **k: (
        _ for _ in ()).throw(benchmark.LifecycleLeaseError("no owned lease")))
    with pytest.raises(benchmark.LifecycleLeaseError, match="no owned lease"):
        runner.start()

    assert "NS_JIT_CHAIN_OWNER_PROFILE=1" in commands[0]


def test_slot_runner_explicitly_forwards_validated_extra_diagnostics(monkeypatch):
    commands = []

    class FakeProcess:
        pid = 101
        stdout = []

        def poll(self):
            return 1

    monkeypatch.setattr(benchmark.subprocess, "Popen", lambda command, **_kwargs: (
        commands.append(command) or FakeProcess()
    ))
    runner = benchmark.SlotRunner(
        workload.Path("media"), workload.Path("dump"), 3,
        extra_env={"NS_JIT_TRACE_RING": "1", "NS_JIT_WATCH_DUMPS": "0"})
    monkeypatch.setattr(benchmark, "wait_for_lifecycle_lease", lambda *a, **k: (
        _ for _ in ()).throw(benchmark.LifecycleLeaseError("no owned lease")))
    with pytest.raises(benchmark.LifecycleLeaseError, match="no owned lease"):
        runner.start()

    assert "NS_JIT_TRACE_RING=1" in commands[0]
    assert "NS_JIT_WATCH_DUMPS=0" in commands[0]


def test_profile_summary_turns_fixed_window_counts_into_throughput():
    summary = workload._profile_summary({
        "elapsedSeconds": 10.0,
        "total": 1000,
        "guestInsns": 2500,
        "dispatchTotal": 400,
        "chainedTotal": 600,
        "uniqueBlocks": 12,
        "generationStable": True,
        "cpu": {
            "qualified": True,
            "inlineFallbackTotal": 50,
            "interpreterBlockTotal": 20,
            "jitToInterpreter": 51,
            "interpreterToJit": 2,
            "invalidation": {"requests": 7, "noJitEffect": 6},
        },
    })

    assert summary["guest_insns_per_s"] == 250.0
    assert summary["generated_entries_per_s"] == 100.0
    assert summary["inline_fallbacks_per_s"] == 5.0
    assert summary["generation_stable"] is True
    assert summary["cpu_qualified"] is True
    assert summary["invalidation"] == {"requests": 7, "noJitEffect": 6}


def test_workload_identity_binds_media_and_input_sequence():
    pinball = workload.WORKLOADS["pinball-smoke"]
    first, manifest = workload._workload_identity(pinball, "boot-a", "apps-a")
    repeat, _ = workload._workload_identity(pinball, "boot-a", "apps-a")
    changed, _ = workload._workload_identity(pinball, "boot-a", "apps-b")

    assert first == repeat
    assert first != changed
    assert manifest["guest_system"] == "9.2.2"


def test_active_emulator_parser_ignores_idle_and_unrelated_processes():
    active = workload._parse_active_emulators("""
      10 101.2 /tmp/other/SheepShaver --config prefs
      11  41.3 /opt/homebrew/bin/qemu-system-ppc -M mac99
      12   0.2 /tmp/SheepShaver --config idle
      13  99.0 /usr/bin/python benchmark.py
    """)

    assert [(item["pid"], item["cpu_pct"]) for item in active] == [
        (10, 101.2), (11, 41.3),
    ]


def test_host_contention_rejects_load_above_logical_cpu_capacity(monkeypatch):
    class Result:
        returncode = 0
        stdout = ""
        stderr = ""

    monkeypatch.setattr(workload.subprocess, "run", lambda *args, **kwargs: Result())
    monkeypatch.setattr(workload.os, "cpu_count", lambda: 10)
    monkeypatch.setattr(workload.os, "getloadavg", lambda: (24.4, 7.4, 4.3))

    snapshot = workload._host_contention_snapshot()

    assert snapshot["load_1m_limit"] == 10.0
    assert snapshot["load_qualified"] is False
    assert snapshot["qualified"] is False


def test_aa_batch_binds_one_binary_and_reports_throughput_cv(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    boot = tmp_path / "boot.dsk"
    apps = tmp_path / "apps.dsk"
    for path, value in ((binary, b"binary"), (boot, b"boot"), (apps, b"apps")):
        path.write_bytes(value)
    revision = "a" * 40
    pinball = workload.WORKLOADS["pinball-smoke"]
    identity, _ = workload._workload_identity(
        pinball, workload.file_sha256(boot), workload.file_sha256(apps))
    monkeypatch.setattr(workload, "HERE", tmp_path)
    monkeypatch.setattr(workload, "EMULATOR", binary)
    monkeypatch.setattr(workload, "DEFAULT_BOOT_922", boot)
    monkeypatch.setattr(workload, "DEFAULT_APPS", apps)
    monkeypatch.setattr(workload, "git_revision", lambda: revision)
    monkeypatch.setattr(workload, "_host_contention_snapshot", lambda: {
        "qualified": True, "active_emulators": [],
    })
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "pinball-aa-test")

    values = iter((100.0, 102.0, 101.0))

    def fake_run(argv, *, env):
        rate = next(values)
        artifact = workload.Path(env["NS_E2E_WORKLOAD_ARTIFACT_DIR"])
        artifact.mkdir(parents=True)
        result = {
            "timings": {
                "launch_s": 20.0,
                "quit_s": 5.0,
                "activity_phash": "0123456789abcdef",
            },
            "profile": {
                "guest_insns_per_s": rate,
                "generated_entries_per_s": rate * 0.25,
                "dispatch_per_s": rate * 0.1,
                "chained_per_s": rate * 0.15,
                "inline_fallbacks_per_s": rate * 0.01,
                "interpreter_blocks_per_s": rate * 0.001,
            },
            "provenance": {
                "workload_identity": identity,
                "host_contention": {
                    "activity_start": {"qualified": True},
                    "activity_end": {"qualified": True},
                },
                "experiment": {
                    "binary_sha256": env["NS_E2E_WORKLOAD_EXPECTED_BINARY_SHA256"],
                    "git_revision": revision,
                },
            },
        }
        (artifact / "result.json").write_text(json.dumps(result))
        return subprocess.CompletedProcess(argv, 0)

    monkeypatch.setattr(workload.subprocess, "run", fake_run)

    assert workload._run_batch(["runner", "pinball-smoke"], 3) == 0
    summary = json.loads(
        (tmp_path / "artifacts" / "newworld-pinball-smoke-pinball-aa-test" /
         "summary.json").read_text())
    assert summary["schedule"] == ["A", "A", "A"]
    assert summary["complete"] is True
    assert summary["calibration_qualified_for_small_ab"] is True
    assert summary["host_contention_qualified"] is True
    assert summary["timing_qualified"] is True
    assert summary["arms"]["A"]["guest_insns_per_s"]["cv_pct"] < 1.0


def test_competing_emulator_disqualifies_timing_without_failing_batch(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    boot = tmp_path / "boot.dsk"
    apps = tmp_path / "apps.dsk"
    for path, value in ((binary, b"binary"), (boot, b"boot"), (apps, b"apps")):
        path.write_bytes(value)
    revision = "b" * 40
    identity, _ = workload._workload_identity(
        workload.WORKLOADS["pinball-smoke"], workload.file_sha256(boot),
        workload.file_sha256(apps))
    monkeypatch.setattr(workload, "HERE", tmp_path)
    monkeypatch.setattr(workload, "EMULATOR", binary)
    monkeypatch.setattr(workload, "DEFAULT_BOOT_922", boot)
    monkeypatch.setattr(workload, "DEFAULT_APPS", apps)
    monkeypatch.setattr(workload, "git_revision", lambda: revision)
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "pinball-contended-test")
    snapshots = iter([
        {"qualified": False, "active_emulators": [{"pid": 42}]},
        {"qualified": True, "active_emulators": []},
    ] * 3)
    monkeypatch.setattr(workload, "_host_contention_snapshot", lambda: next(snapshots))

    def fake_run(argv, *, env):
        artifact = workload.Path(env["NS_E2E_WORKLOAD_ARTIFACT_DIR"])
        artifact.mkdir(parents=True)
        result = {
            "timings": {"activity_phash": "0123456789abcdef"},
            "profile": {
                "guest_insns_per_s": 100.0,
                "generated_entries_per_s": 25.0,
            },
            "provenance": {
                "workload_identity": identity,
                "host_contention": {
                    "activity_start": {"qualified": True},
                    "activity_end": {"qualified": True},
                },
                "experiment": {
                    "binary_sha256": env["NS_E2E_WORKLOAD_EXPECTED_BINARY_SHA256"],
                    "git_revision": revision,
                },
            },
        }
        (artifact / "result.json").write_text(json.dumps(result))
        return subprocess.CompletedProcess(argv, 0)

    monkeypatch.setattr(workload.subprocess, "run", fake_run)

    assert workload._run_batch(["runner", "pinball-smoke"], 3) == 0
    summary = json.loads(
        (tmp_path / "artifacts" / "newworld-pinball-smoke-pinball-contended-test" /
         "summary.json").read_text())
    assert summary["complete"] is True
    assert summary["host_contention_qualified"] is False
    assert summary["timing_qualified"] is False
    assert "active competing emulator observed" in summary["qualification_reasons"]


def test_newworld_workload_has_zero_run_imports_and_preserves_shims(monkeypatch):
    import ast
    from pathlib import Path
    from sse2e import journey, session

    path = Path(workload.__file__)
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    imported = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                imported.add(alias.name.split(".")[0])
        elif isinstance(node, ast.ImportFrom) and node.module:
            imported.add(node.module.split(".")[0])
    assert not any(name.startswith("run_") for name in imported)

    for sym in (
        "WORKLOADS", "Workload", "DEFAULT_APPS", "DEFAULT_BOOT_922",
        "_build_media", "_capture_state", "_host_contention_snapshot",
        "_launch", "_quit", "_start_profile", "_validate_provenance",
        "_validated_asset_sha", "_profile_summary", "_workload_identity",
        "_parse_active_emulators", "_wait_for_pinball_window",
        "_await_finder_front", "_open_finder_window", "_open_selected",
        "SlotRunner", "LifecycleLeaseError", "classify_lease_refusal",
        "validate_launch_provenance", "file_sha256", "wait_for_port",
        "ab_schedule", "format_slot_outcome", "git_revision",
        "APM_TOOL", "EMULATOR", "SHEEPSHAVER",
    ):
        assert hasattr(workload, sym), f"missing shim symbol {sym}"

    assert workload.Workload is journey.Workload
    assert workload.SlotRunner is session.SlotRunner
    assert workload.LifecycleLeaseError is session.LifecycleLeaseError
    monkeypatch.setattr(workload, "wait_for_port", lambda port, timeout=1.0: True)
    assert session.wait_for_port(5900, timeout=0.01) is True


def _make_uidump_snap(
    windows,
    *,
    owner_name="Finder",
    type_hex="464e4452",
    sig_hex="4d414353",
    menu_titles=("Apple", "File", "Edit", "View", "Special"),
    modal_active=False,
    nonce="n0",
):
    from sse2e import uidump

    return uidump.Snapshot(
        {
            "nonce": nonce,
            "ticks": 100,
            "frontWindowIndex": 0,
            "frontWindowIsDialogRecord": False,
            "screen": {"width": 640, "height": 480},
            "modalActive": modal_active,
            "foregroundProcess": {
                "name": owner_name,
                "typeHex": type_hex,
                "signatureHex": sig_hex,
            },
            "menuBar": {"menus": [{"title": t} for t in menu_titles]},
            "windows": [dict(w, index=i) for i, w in enumerate(windows)],
        }
    )


def _pre_dispatch(snap):
    return workload.uidump.Snapshot({**snap.raw, "nonce": snap.nonce + "-selected"})


def _doc_win(title, *, role="folder", active=True, is_dialog=False, items=()):
    bounds = {"left": 20, "top": 40, "right": 500, "bottom": 360}
    return {
        "index": 0,
        "title": title,
        "ptr": "0x1200",
        "windowClass": "dialog" if is_dialog else "document",
        "role": role,
        "visible": True,
        "active": active,
        "isDialog": is_dialog,
        "contentBounds": bounds,
        "structBounds": bounds,
        "items": list(items),
    }


def _desktop_win(*, active=True):
    return {
        "index": 1,
        "title": "Desktop",
        "ptr": "0x1100",
        "windowClass": "document",
        "role": "desktop",
        "visible": True,
        "active": active,
        "isDialog": False,
        "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
        "structBounds": {"left": 0, "top": 0, "right": 640, "bottom": 480},
        "items": [],
    }


@pytest.mark.parametrize("wl_name", ["pinball-smoke", "classilla-smoke"])
def test_workload_journey_runs_offline_with_fakes(tmp_path, monkeypatch, wl_name):
    from PIL import Image
    from sse2e import driver as driver_mod, journey

    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    clock = SimpleNamespace(now=0.0)

    def sleep(seconds):
        clock.now += max(0.0, seconds)

    wl = workload.WORKLOADS[wl_name]
    folder_title = wl.folders[-1]
    events = []

    class FakeVnc:
        def __init__(self):
            self._guest_geometry = None

        def set_guest_geometry(self, w, h):
            self._guest_geometry = (int(w), int(h)) if w and h else None

        def key(self, k):
            events.append(("key", k))

        def type_text(self, text, delay=0.0):
            events.append(("type", text))

        def held_click(self, x, y):
            events.append(("held_click", x, y))

        def click(self, x, y, settle=0.2):
            events.append(("click", x, y))

        def capture(self, path):
            Image.new("RGB", (640, 480), (20, 40, 60)).save(path)

    desktop_snap = _make_uidump_snap([_desktop_win()], nonce="d1")
    apps_snap = _make_uidump_snap([_doc_win("E2E Apps"), _desktop_win(active=False)], nonce="a1")
    folder_snap = _make_uidump_snap([_doc_win(folder_title), _desktop_win(active=False)], nonce="f1")
    sierra_dialog = _doc_win(
        "Sierra",
        role="dialog",
        is_dialog=True,
        items=[{
            "index": 1,
            "type": "button",
            "text": "OK",
            "enabled": True,
            "hidden": False,
            "actionable": True,
            "rect": {"left": 200, "top": 200, "right": 260, "bottom": 220},
        }],
    )
    pinball_dialog_snap = _make_uidump_snap(
        [sierra_dialog],
        owner_name="3D Pinball Demo",
        type_hex="4150504c",
        sig_hex="50494e42",
        menu_titles=("Apple", "File", "Edit"),
        modal_active=True,
        nonce="p1",
    )
    pinball_game_snap = _make_uidump_snap(
        [_doc_win("Ultra Pinball")],
        owner_name="3D Pinball Demo",
        type_hex="4150504c",
        sig_hex="50494e42",
        menu_titles=("Apple", "File", "Edit"),
        nonce="p2",
    )
    quit_snaps = [
        _make_uidump_snap(
            [
                _doc_win(folder_title, role=None),
                _doc_win("E2E Apps", role=None, active=False),
                _desktop_win(active=False),
            ],
            nonce="q1",
        ),
        _make_uidump_snap(
            [
                _doc_win(folder_title, role=None),
                _doc_win("E2E Apps", role=None, active=False),
                _desktop_win(active=False),
            ],
            nonce="q2",
        ),
        _make_uidump_snap(
            [
                _doc_win(folder_title, role=None),
                _doc_win("E2E Apps", role=None, active=False),
                _desktop_win(active=False),
            ],
            nonce="q3",
        ),
    ]
    if wl_name == "pinball-smoke":
        scripted = [
            _make_uidump_snap([_doc_win("Stale"), _desktop_win(active=False)], nonce="s0"),
            desktop_snap,  # after close_to_desktop super-w
            desktop_snap,  # open_path("E2E Apps") precheck
            _pre_dispatch(desktop_snap),
            apps_snap,     # E2E Apps opened
            apps_snap,     # 01-apps-volume capture
            apps_snap,     # open_path(folder) precheck
            _pre_dispatch(apps_snap),
            folder_snap,   # folder opened
            folder_snap,   # 02-app-folder capture
            _pre_dispatch(folder_snap),  # pre-timing focus
            pinball_dialog_snap,  # pinball Sierra dialog
            pinball_game_snap,    # Ultra Pinball visible
            pinball_game_snap,    # 03-launched capture
            pinball_game_snap,    # 04-activity capture
            *quit_snaps,          # 3 consecutive Finder frames
            desktop_snap,         # 05-quit capture
        ]
    else:
        classilla_snap = _make_uidump_snap(
            [_doc_win("Classilla")],
            owner_name="Classilla",
            type_hex="4150504c",
            sig_hex="434c534c",
            menu_titles=("Apple", "File", "Edit"),
            nonce="c1",
        )
        scripted = [
            desktop_snap,  # close_to_desktop (already desktop)
            desktop_snap,  # open_path("E2E Apps") precheck
            _pre_dispatch(desktop_snap),
            apps_snap,
            apps_snap,     # 01-apps-volume capture
            apps_snap,     # open_path(folder) precheck
            _pre_dispatch(apps_snap),
            folder_snap,
            folder_snap,   # 02-app-folder capture
            _pre_dispatch(folder_snap),  # pre-timing focus
            classilla_snap,  # 03-launched capture
            classilla_snap,  # 04-activity capture
            *quit_snaps,
            desktop_snap,  # 05-quit capture
        ]
    snap_iter = iter(scripted)

    class ScriptedTransport:
        def snapshot(self, timeout=5.0):
            del timeout
            return next(snap_iter)

    class FakeSession:
        def __init__(self):
            self.run_dir = tmp_path
            self.profile = workload.PROFILE

        def verify(self, *, require_live=True):
            del require_live

        def action(self, cb):
            return cb()

        def is_running(self):
            return True

        def log_text(self):
            lines = ["[UI-AUTH] AF0-LIVE to=0000\n"]
            needed = 2 if wl.app in wl.folders else 1
            if events.count(("type", wl.app)) >= needed and events.count(("key", "super-o")) >= 3:
                lines.append(f"[APP] frontApp='{wl.app_signal}' modal=0 ticks=100\n")
            if any(ev == ("key", "super-q") for ev in events):
                lines.append("[APP] frontApp='Finder' modal=0 ticks=200\n")
            return "".join(lines)

        def guarded_client(self, client):
            return client

        def launch_metadata(self):
            return {"binary": "fake", "git_head": "a" * 40}

        def _emulator_pid(self):
            return 12345

    fake_sess = FakeSession()
    fake_vnc = FakeVnc()
    monkeypatch.setattr(workload, "_start_profile", lambda _r: (object(), {"cache_generation": "g1"}))
    monkeypatch.setattr(
        workload,
        "_validate_provenance",
        lambda _r: (tmp_path / "SheepShaver", {"binary_sha256": "abc"}, {"profile": workload.PROFILE}),
    )
    monkeypatch.setattr(workload, "_host_contention_snapshot", lambda _pids=frozenset(): {"qualified": True})
    monkeypatch.setattr(
        workload.phase_profile,
        "request_and_wait",
        lambda *_a, **_k: {"cache_generation": "g1"},
    )
    monkeypatch.setattr(
        workload.phase_profile,
        "read_frozen_profile",
        lambda _c: json.dumps({
            "elapsedSeconds": 10.0,
            "total": 100,
            "guestInsns": 1000,
            "dispatchTotal": 40,
            "chainedTotal": 60,
            "uniqueBlocks": 10,
            "generationStable": True,
            "cpu": {"qualified": True, "inlineFallbackTotal": 5, "interpreterBlockTotal": 1},
        }),
    )

    drv = driver_mod.UiDriver(
        session=fake_sess,
        vnc=fake_vnc,
        snapshot_transport=ScriptedTransport(),
        artifacts_dir=artifacts,
        clock=lambda: clock.now,
        sleep=sleep,
    )
    ctx = journey.JourneyContext(
        session=fake_sess,
        driver=drv,
        artifacts_dir=artifacts,
        workload=wl,
        state={
            "timings": {},
            "profile_summary": {},
            "provenance": {},
            "profile_active": False,
            "profile_error": "",
            "client": None,
            "host_sample": None,
            "workload_identity": "id1",
            "workload_manifest": {},
        },
        clock=lambda: clock.now,
        sleep=sleep,
    )
    res = journey.JourneyRunner().run(workload.build_workload_journey(wl), ctx)
    assert res.ok is True
    assert [s.name for s in res.steps] == [
        "launch", "start_profile", "activity", "stop_profile", "quit"
    ]
    assert ctx.state["profile_error"] == ""
    assert ctx.state["profile_summary"]["guest_insns_per_s"] == 100.0
    for stem in ("01-apps-volume", "02-app-folder", "03-launched", "04-activity", "05-quit"):
        assert (artifacts / f"{stem}.png").is_file()
        assert (artifacts / f"{stem}.txt").is_file()
    if wl_name == "pinball-smoke":
        assert ("held_click", 230, 210) in events
        assert ("key", "esc") in events
    assert ("key", "super-q") in events


def test_workload_journey_trips_immediately_on_nonzero_dserr(tmp_path):
    from sse2e import driver as driver_mod, journey

    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    clock = SimpleNamespace(now=0.0)

    class DSErrSession:
        def verify(self, *, require_live=True):
            del require_live

        def action(self, cb):
            return cb()

        def is_running(self):
            return True

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE to=000a\n"

    class StaticTransport:
        def snapshot(self, timeout=5.0):
            del timeout
            return _make_uidump_snap([_desktop_win()])

    class NoopVnc:
        def set_guest_geometry(self, w, h):
            del w, h

        def key(self, k):
            del k

        def type_text(self, t, delay=0.0):
            del t, delay

        def capture(self, path):
            workload.Path(path).write_bytes(b"\x89PNG\r\n\x1a\nfakepng")

    drv = driver_mod.UiDriver(
        session=DSErrSession(),
        vnc=NoopVnc(),
        snapshot_transport=StaticTransport(),
        artifacts_dir=artifacts,
        clock=lambda: clock.now,
        sleep=lambda s: setattr(clock, "now", clock.now + s),
    )
    wl = workload.WORKLOADS["pinball-smoke"]
    ctx = journey.JourneyContext(
        session=DSErrSession(),
        driver=drv,
        artifacts_dir=artifacts,
        workload=wl,
        clock=lambda: clock.now,
        sleep=lambda s: setattr(clock, "now", clock.now + s),
    )
    res = journey.JourneyRunner().run(workload.build_workload_journey(wl), ctx)
    assert res.verdict == "FAIL"
    assert res.exit_code == 1
    assert res.failed_step == "launch"
    assert "000a" in res.reason
    assert res.bundle_dir is not None and res.bundle_dir.is_dir()


@pytest.mark.parametrize("wl_name", ["pinball-smoke", "classilla-smoke"])
def test_legacy_quit_converges_with_open_finder_folder_windows(tmp_path, monkeypatch, wl_name):
    from sse2e import uidump

    wl = workload.WORKLOADS[wl_name]
    folder_title = wl.folders[-1]
    dump_dir = tmp_path / "ui"
    dump_dir.mkdir()
    clock = SimpleNamespace(now=0.0)
    monkeypatch.setattr(workload.time, "monotonic", lambda: clock.now)
    monkeypatch.setattr(workload.time, "sleep", lambda s: setattr(clock, "now", clock.now + max(0.0, s)))

    events = []

    class FakeVnc:
        def __init__(self):
            self._guest_geometry = None

        def set_guest_geometry(self, w, h):
            self._guest_geometry = (int(w), int(h)) if w and h else None

        def key(self, k):
            events.append(("key", k))

    class FakeRunner:
        def __init__(self):
            self.dump_dir = dump_dir

        def verify(self, *, require_live=True):
            del require_live

        def action(self, cb):
            return cb()

        def is_running(self):
            return True

        def log_text(self):
            lines = [f"[APP] frontApp='{wl.app_signal}' modal=0 ticks=100\n"]
            if ("key", "super-q") in events:
                lines.append("[APP] frontApp='Finder' modal=0 ticks=200\n")
            return "".join(lines)

    snaps = iter([
        _make_uidump_snap(
            [
                _doc_win(folder_title, role=None),
                _doc_win("E2E Apps", role=None, active=False),
                _desktop_win(active=False),
            ],
            nonce=f"q{i}",
        )
        for i in range(1, 4)
    ])
    monkeypatch.setattr(uidump, "snapshot", lambda _d, timeout=5.0: next(snaps))

    elapsed = workload._legacy_quit(FakeRunner(), FakeVnc(), wl)
    assert elapsed >= 0.0
    assert events.count(("key", "super-q")) == 1
    if wl_name == "pinball-smoke":
        assert events[0] == ("key", "esc")


def test_quit_via_finder_waits_for_lagging_app_event(tmp_path):
    from sse2e import driver as driver_mod

    wl = workload.WORKLOADS["pinball-smoke"]
    folder_title = wl.folders[-1]
    clock = SimpleNamespace(now=0.0)
    events = []
    log_polls = {"n": 0}

    def sleep(s):
        clock.now += max(0.0, s)

    class FakeVnc:
        def __init__(self):
            self._guest_geometry = None

        def set_guest_geometry(self, w, h):
            self._guest_geometry = (int(w), int(h)) if w and h else None

        def key(self, k):
            events.append(("key", k))

    class LaggingSession:
        def verify(self, *, require_live=True):
            del require_live

        def action(self, cb):
            return cb()

        def is_running(self):
            return True

        def log_text(self):
            log_polls["n"] += 1
            # During quit_to_finder and the first tail poll, [APP] still reports Pinball.
            # On the first wait_for_app_event poll, Finder appears.
            if log_polls["n"] <= 6:
                return "[APP] frontApp='Pinball' modal=0 ticks=100\n"
            return (
                "[APP] frontApp='Pinball' modal=0 ticks=100\n"
                "[APP] frontApp='Finder' modal=0 ticks=200\n"
            )

    snaps = iter([
        _make_uidump_snap(
            [
                _doc_win(folder_title, role=None),
                _doc_win("E2E Apps", role=None, active=False),
                _desktop_win(active=False),
            ],
            nonce=f"q{i}",
        )
        for i in range(1, 4)
    ])

    class ScriptedTransport:
        def snapshot(self, timeout=5.0):
            del timeout
            return next(snaps)

    sess = LaggingSession()
    drv = driver_mod.UiDriver(
        session=sess,
        vnc=FakeVnc(),
        snapshot_transport=ScriptedTransport(),
        artifacts_dir=tmp_path,
        clock=lambda: clock.now,
        sleep=sleep,
    )
    workload._quit_via_finder(
        drv, sess, drv.vnc, wl, clock=lambda: clock.now, sleep=sleep
    )
    assert log_polls["n"] > 6
    assert events == [("key", "esc"), ("key", "super-q")]


def test_profile_steps_resolve_pid_from_guest_session_lease_identity(tmp_path, monkeypatch):
    from sse2e import journey

    seen_pids = []
    monkeypatch.setattr(workload, "_start_profile", lambda _r: (object(), {"cache_generation": "g1"}))
    monkeypatch.setattr(
        workload,
        "_validate_provenance",
        lambda _r: (tmp_path / "SheepShaver", {"binary_sha256": "abc"}, {"profile": workload.PROFILE}),
    )
    monkeypatch.setattr(
        workload,
        "_host_contention_snapshot",
        lambda pids=frozenset(): seen_pids.append(set(pids)) or {"qualified": True},
    )
    monkeypatch.setattr(
        workload.phase_profile,
        "request_and_wait",
        lambda *_a, **_k: {"cache_generation": "g1"},
    )
    monkeypatch.setattr(
        workload.phase_profile,
        "read_frozen_profile",
        lambda _c: json.dumps({
            "elapsedSeconds": 10.0,
            "total": 100,
            "guestInsns": 1000,
            "dispatchTotal": 40,
            "chainedTotal": 60,
            "uniqueBlocks": 10,
            "generationStable": True,
            "cpu": {"qualified": True, "inlineFallbackTotal": 5, "interpreterBlockTotal": 1},
        }),
    )

    class GuestSessionLike:
        _emulator_pid = False
        lease_identity = SimpleNamespace(emulator_pid=54321)

    wl = workload.WORKLOADS["classilla-smoke"]
    spec = workload.build_workload_journey(wl)
    steps_by_name = {s.name: s for s in spec.steps}
    ctx = journey.JourneyContext(
        session=GuestSessionLike(),
        artifacts_dir=tmp_path,
        workload=wl,
        state={"timings": {}, "provenance": {}, "profile_active": False, "profile_error": ""},
    )
    steps_by_name["start_profile"].action(ctx)
    steps_by_name["stop_profile"].action(ctx)
    assert ctx.state["profile_error"] == ""
    assert seen_pids == [{54321}, {54321}]
    assert ctx.state["profile_summary"]["guest_insns_per_s"] == 100.0


def test_wait_for_app_event_captures_failure_bundle_on_dserr_guard_trip(tmp_path):
    from sse2e import driver as driver_mod, journey

    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    clock = SimpleNamespace(now=0.0)
    events = []
    wl = workload.WORKLOADS["classilla-smoke"]
    folder_title = wl.folders[-1]

    class DSErrDuringLaunchSession:
        def verify(self, *, require_live=True):
            del require_live

        def action(self, cb):
            return cb()

        def is_running(self):
            return True

        def log_text(self):
            if events.count(("key", "super-o")) >= 3 and ("type", wl.app) in events:
                return "[UI-AUTH] AF0-LIVE to=000a\n"
            return "[UI-AUTH] AF0-LIVE to=0000\n"

    desktop_snap = _make_uidump_snap([_desktop_win()], nonce="d1")
    apps_snap = _make_uidump_snap([_doc_win("E2E Apps", role=None), _desktop_win(active=False)], nonce="a1")
    folder_snap = _make_uidump_snap(
        [_doc_win(folder_title, role=None), _doc_win("E2E Apps", role=None, active=False), _desktop_win(active=False)],
        nonce="f1",
    )
    snaps = iter([
        desktop_snap,  # close_to_desktop
        desktop_snap,  # open_path("E2E Apps") precheck
        _pre_dispatch(desktop_snap),
        apps_snap,     # E2E Apps opened
        apps_snap,     # 01-apps-volume capture
        apps_snap,     # open_folder precheck
        _pre_dispatch(apps_snap),
        folder_snap,   # folder opened
        folder_snap,   # 02-app-folder capture
        _pre_dispatch(folder_snap),  # pre-timing focus
    ])

    class ScriptedTransport:
        def snapshot(self, timeout=5.0):
            del timeout
            return next(snaps)

    class FakeVnc:
        def __init__(self):
            self._guest_geometry = None

        def set_guest_geometry(self, w, h):
            self._guest_geometry = (int(w), int(h)) if w and h else None

        def key(self, k):
            events.append(("key", k))

        def type_text(self, text, delay=0.0):
            del delay
            events.append(("type", text))

        def capture(self, path):
            workload.Path(path).write_bytes(b"\x89PNG\r\n\x1a\nfakepng")

    sess = DSErrDuringLaunchSession()
    drv = driver_mod.UiDriver(
        session=sess,
        vnc=FakeVnc(),
        snapshot_transport=ScriptedTransport(),
        artifacts_dir=artifacts,
        capture_bundle_on_failure=True,
        clock=lambda: clock.now,
        sleep=lambda s: setattr(clock, "now", clock.now + max(0.0, s)),
    )
    ctx = journey.JourneyContext(
        session=sess,
        driver=drv,
        artifacts_dir=artifacts,
        workload=wl,
        clock=lambda: clock.now,
        sleep=lambda s: setattr(clock, "now", clock.now + max(0.0, s)),
    )
    res = journey.JourneyRunner(capture_bundle_on_step_error=False).run(
        workload.build_workload_journey(wl), ctx
    )
    assert res.verdict == "FAIL"
    assert res.exit_code == 1
    assert res.failed_step == "launch"
    assert "000a" in res.reason
    assert res.bundle_dir is not None and res.bundle_dir.is_dir()
    assert (res.bundle_dir / "bundle.json").is_file()


@pytest.mark.parametrize("delivered", [False, True])
def test_launch_via_journey_chains_parent_title_across_nested_folders(tmp_path, monkeypatch, delivered):
    from sse2e import driver as driver_mod, journey

    nested_wl = workload.Workload(
        name="nested-smoke",
        folders=("Outer", "Inner"),
        app="NestedApp",
        app_signal="NestedApp",
        activity=((1.0, "noop"),),
        settle_seconds=0.0,
    )
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    clock = SimpleNamespace(now=0.0)
    events = []
    open_folder_calls = []

    real_open_folder = workload.finder_mod.open_folder

    def spy_open_folder(target, folder, **kwargs):
        open_folder_calls.append((folder, kwargs.get("parent_title")))
        return real_open_folder(target, folder, **kwargs)

    monkeypatch.setattr(workload.finder_mod, "open_folder", spy_open_folder)

    desktop_snap = _make_uidump_snap([_desktop_win()], nonce="d1")
    apps_snap = _make_uidump_snap([_doc_win("E2E Apps", role=None), _desktop_win(active=False)], nonce="a1")
    outer_snap = _make_uidump_snap(
        [_doc_win("Outer", role=None), _doc_win("E2E Apps", role=None, active=False), _desktop_win(active=False)],
        nonce="o1",
    )
    inner_snap = _make_uidump_snap(
        [_doc_win("Inner", role=None), _doc_win("Outer", role=None, active=False), _desktop_win(active=False)],
        nonce="i1",
    )
    app_snap = _make_uidump_snap(
        [_doc_win("NestedApp")],
        owner_name="NestedApp",
        type_hex="4150504c",
        sig_hex="4e455354",
        menu_titles=("Apple", "File", "Edit"),
        nonce="n1",
    )
    snaps = iter([
        desktop_snap,  # close_to_desktop
        desktop_snap,  # open_path("E2E Apps") precheck
        _pre_dispatch(desktop_snap),
        apps_snap,     # E2E Apps opened
        apps_snap,     # 01-apps-volume capture
        apps_snap,     # open_folder("Outer") precheck (expects parent_title="E2E Apps")
        _pre_dispatch(apps_snap),
        outer_snap,    # Outer opened
        outer_snap,    # open_folder("Inner") precheck (expects parent_title="Outer")
        _pre_dispatch(outer_snap),
        inner_snap,    # Inner opened
        inner_snap,    # 02-app-folder capture
        _pre_dispatch(inner_snap),  # pre-timing focus
        app_snap,      # 03-launched capture
    ])

    class ScriptedTransport:
        def snapshot(self, timeout=5.0):
            del timeout
            return next(snaps)

    class FakeSession:
        def verify(self, *, require_live=True):
            del require_live

        def action(self, cb):
            return cb()

        def is_running(self):
            return True

        def log_text(self):
            lines = ["[UI-AUTH] AF0-LIVE to=0000\n"]
            if ("type", "NestedApp") in events:
                # A matching event during selection cannot prove Open arrived.
                lines.append("[APP] frontApp='NestedApp' modal=0 ticks=90\n")
            if delivered and ("type", "NestedApp") in events and events.count(("key", "super-o")) >= 4:
                lines.append("[APP] frontApp='NestedApp' modal=0 ticks=100\n")
            return "".join(lines)

    class FakeVnc:
        def __init__(self):
            self._guest_geometry = None

        def set_guest_geometry(self, w, h):
            self._guest_geometry = (int(w), int(h)) if w and h else None

        def key(self, k):
            events.append(("key", k))

        def type_text(self, text, delay=0.0):
            del delay
            events.append(("type", text))

        def capture(self, path):
            workload.Path(path).write_bytes(b"\x89PNG\r\n\x1a\nfakepng")

    sess = FakeSession()
    drv = driver_mod.UiDriver(
        session=sess,
        vnc=FakeVnc(),
        snapshot_transport=ScriptedTransport(),
        artifacts_dir=artifacts,
        clock=lambda: clock.now,
        sleep=lambda s: setattr(clock, "now", clock.now + max(0.0, s)),
    )
    ctx = journey.JourneyContext(
        session=sess,
        driver=drv,
        artifacts_dir=artifacts,
        workload=nested_wl,
        clock=lambda: clock.now,
        sleep=lambda s: setattr(clock, "now", clock.now + max(0.0, s)),
    )
    if delivered:
        workload._launch_via_journey(ctx, nested_wl)
    else:
        with pytest.raises(RuntimeError, match="did not become the front application"):
            workload._launch_via_journey(ctx, nested_wl)
    assert events.count(("key", "super-o")) == 4
    assert open_folder_calls == [("Outer", "E2E Apps"), ("Inner", "Outer")]


@pytest.mark.parametrize(
    ("argv", "expected_slot", "expected_kwargs"),
    [
        (
            ["runner", "pinball-smoke"],
            3,
            {
                "profile": workload.PROFILE,
                "extra_env": {"NS_UI_FOREGROUND_SNAPSHOT": "1"},
                "measured": True,
            },
        ),
        (
            ["runner", "pinball-smoke", "--shared-slot"],
            None,
            {
                "profile": workload.PROFILE,
                "extra_env": {"NS_UI_FOREGROUND_SNAPSHOT": "1"},
                "slot_exclusive": False,
                "functional_admission": True,
                "measured": False,
            },
        ),
        (
            ["runner", "--shared-slot", "classilla-smoke"],
            None,
            {
                "profile": workload.PROFILE,
                "extra_env": {"NS_UI_FOREGROUND_SNAPSHOT": "1"},
                "slot_exclusive": False,
                "functional_admission": True,
                "measured": False,
            },
        ),
    ],
)
def test_single_run_shared_slot_flag_configures_slot_runner_and_preserves_default(
    tmp_path, monkeypatch, argv, expected_slot, expected_kwargs
):
    apps = tmp_path / "apps.dsk"
    apps.write_bytes(b"fixture")
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    monkeypatch.delenv("NS_E2E_SLOT", raising=False)
    monkeypatch.setenv("NS_E2E_PHASE_PROFILE", "0")
    monkeypatch.setenv("NS_E2E_APPSDISK", str(apps))
    monkeypatch.setattr(workload, "_artifact_dir", lambda name: artifacts)
    monkeypatch.setattr(workload, "_build_media", lambda *args: apps)
    monkeypatch.setattr(workload, "_validated_asset_sha", lambda *args: "fixture-sha")
    monkeypatch.setattr(workload, "_workload_identity", lambda *args: ("fixture", {}))

    captured: list[tuple[tuple, dict]] = []

    class RecordingRunner:
        proc = None

        def __init__(self, *args, **kwargs):
            captured.append((args, kwargs))

        def start(self):
            raise workload.LifecycleLeaseError("stop after SlotRunner init")

        def log_text(self):
            return ""

        def terminate(self):
            pass

        def is_running(self):
            return False

    stub_runner_constructor(monkeypatch, workload, RecordingRunner)
    assert workload._single_run(argv) == 4
    assert len(captured) == 1
    args, kwargs = captured[0]
    assert args[2] == expected_slot
    assert kwargs == expected_kwargs


def test_run_batch_refuses_shared_slot_flag(capsys):
    assert workload._run_batch(["runner", "pinball-smoke", "--shared-slot"], 2) == 2
    assert "--shared-slot is functional-only" in capsys.readouterr().out


def test_finder_title_refusal_recovers_only_on_requested_title(monkeypatch, pinball_wait):
    clock, runner, _, inputs, path = pinball_wait
    replies = iter([workload.uidump.SnapshotUnavailable("guest-read-refused"),
                    finder_snapshot("Desktop"), finder_snapshot("E2E Apps", nonce="owned")])

    def snapshot(*args, **kwargs):
        reply = next(replies)
        if isinstance(reply, Exception):
            raise reply
        return reply

    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    evidence = workload._await_finder_front(runner, path, "E2E Apps")
    assert [r["outcome"] for r in evidence["attempts"]] == ["refused", "not-front", "front"]
    assert evidence["outcome"] == "front" and evidence["attempts"][-1]["nonce"] == "owned"
    assert clock.now < 10 and inputs == []


@pytest.mark.parametrize("terminal", ["silence", "lease", "guard"])
def test_audio_finder_title_stops_navigation(monkeypatch, pinball_wait, terminal):
    import run_newworld_audio as audio

    clock, runner, _, inputs, path = pinball_wait
    requests = []
    def snapshot(_path, *, timeout):
        requests.append((clock.now, timeout))
        if len(requests) == 1:
            clock.now += .2
            raise workload.uidump.SnapshotUnavailable("guest-read-refused")
        clock.now += timeout
        raise TimeoutError("no fresh nonce")

    error = (workload.LifecycleLeaseError("lease changed") if terminal == "lease" else
             workload.guards.GuardTrippedError([workload.guards.GuardFinding(
                 "dserr", "fatal", "FAIL", "system-error", "guest error")]))

    def action(callback):
        observation = callback()
        if terminal != "silence":
            raise error  # Post-read check supersedes the pending refused observation.
        return observation

    _setup_focus(monkeypatch, "Desktop", "Desktop", "Desktop")
    runner.action = lambda callback: action(callback) if ("key", "super-o") in inputs else callback()
    monkeypatch.setattr(workload.uidump, "snapshot", snapshot)
    with pytest.raises(RuntimeError) as failure:
        audio._launch(runner, NavigationVnc(inputs), path, path, workload.WORKLOADS["pinball-smoke"])
    # These inputs predate the first post-Open snapshot. No subsequent folder or app is selected.
    assert inputs == [("type", "E2E Apps"), ("key", "super-o")]
    if terminal == "silence":
        assert "guest-read-refused" in str(failure.value) and "no fresh nonce" in str(failure.value)
        evidence, = json.loads((path / "finder-navigation.json").read_text())
        assert [r["outcome"] for r in evidence["attempts"]] == ["refused", "no-reply", "no-reply"]
        assert evidence["elapsed_s"] == 10 and clock.now - requests[0][0] == pytest.approx(10)
        assert requests[-1][1] == pytest.approx(4.75)
    else:
        assert failure.value is error and len(requests) == 1


def test_quit_via_finder_uses_foreground_snapshots_and_qualified_guard(monkeypatch, tmp_path):
    seen = {}

    class Runner:
        extra_env = {"NS_UI_FOREGROUND_SNAPSHOT": "1"}
        dump_dir = tmp_path

        def is_running(self):
            return True

        def log_text(self):
            return "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=20\n"

    def fake_quit(*_a, **kwargs):
        seen["fg"] = bool(workload.uidump._foreground_requests.get())
        seen["qualified"] = kwargs.get("qualified")
        return None

    monkeypatch.setattr(workload.finder_mod, "quit_to_finder", fake_quit)
    workload._quit_via_finder(object(), Runner(), object(), workload.WORKLOADS["pinball-smoke"])
    assert seen == {"fg": True, "qualified": True}

    # Unpatched session extra_env without NS_UI_FOREGROUND_SNAPSHOT=1 fails the real guard.
    monkeypatch.undo()

    class MissingGateRunner(Runner):
        extra_env = {}

    with pytest.raises(ValueError, match="NS_UI_FOREGROUND_SNAPSHOT"):
        workload._quit_via_finder(
            object(), MissingGateRunner(), object(), workload.WORKLOADS["pinball-smoke"]
        )


def test_audio_cursor_excludes_selection_events(pinball_wait):
    clock, runner, _, inputs, path = pinball_wait
    cursor = workload._open_selected(NavigationVnc(inputs), "Demo", delay=0.2,
                                     cursor=lambda: len(inputs))
    assert inputs[:cursor] == [("type", "Demo")]
    assert inputs[cursor:] == [("key", "super-o")]
    assert clock.now == pytest.approx(0.7)


@pytest.mark.parametrize("delivered", [False, True])
def test_legacy_timed_launch_ignores_typing_events(monkeypatch, pinball_wait, delivered):
    clock, runner, _, inputs, path = pinball_wait
    lines = []
    runner.log_text = lambda: "".join(lines)
    spec = workload.Workload(name="demo", folders=(), app="Demo", app_signal="Demo",
                             activity=((1.0, "noop"),), settle_seconds=0.0)
    _setup_focus(monkeypatch, "Desktop", "Desktop", "Desktop")
    monkeypatch.setattr(workload.uidump, "snapshot", lambda *a, **kw: finder_snapshot("E2E Apps"))
    folder = _make_uidump_snap([_doc_win("E2E Apps")], nonce="final")
    monkeypatch.setattr(workload, "_capture_state", lambda *a, **kw: folder)

    class Console(NavigationVnc):
        def type_text(self, text, delay=None):
            super().type_text(text, delay)
            if text == spec.app:
                lines.append("[APP] frontApp='Demo' modal=0 ticks=90\n")

        def key(self, value):
            super().key(value)
            if delivered and lines:
                lines.append("[APP] frontApp='Demo' modal=0 ticks=100\n")

    if delivered:
        assert workload._legacy_launch(runner, Console(inputs), path, path, spec) == pytest.approx(0.7)
    else:
        with pytest.raises(RuntimeError, match="did not become the front application"):
            workload._legacy_launch(runner, Console(inputs), path, path, spec)
    assert inputs[-2:] == [("type", "Demo"), ("key", "super-o")]
