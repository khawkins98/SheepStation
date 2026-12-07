"""Failure evidence from the actual driver; no guest or added input policy."""
import json
from datetime import datetime
from types import SimpleNamespace

import pytest

import run_native_atapi_install as native
import run_siliconsheep_install as installer


def drive_fixture(monkeypatch, labels, *, click_error=False):
    clock = [100.0]
    proc = SimpleNamespace(returncode=None)
    proc.poll = lambda: proc.returncode
    monkeypatch.setattr(installer.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(installer.time, "time", lambda: clock[0] + 1000)
    monkeypatch.setattr(installer.time, "sleep", lambda n: clock.__setitem__(0, clock[0]+n))
    remaining = list(labels)

    def sample(*args, **kwargs):
        label = remaining.pop(0)
        snap = SimpleNamespace(
            front_window=lambda: SimpleNamespace(title="Install Macintosh Software"),
            buttons={label: SimpleNamespace(rect=SimpleNamespace(center=(20, 30)))},
            modal_active=False, raw={"nonce": label, "ticks": 6000},
            render=lambda: label)
        if not remaining:
            proc.returncode = 3
        return snap

    monkeypatch.setattr(installer.uidump, "snapshot", sample)
    monkeypatch.setattr(installer, "visible_buttons", lambda snap: snap.buttons)
    actions = []

    def click(*point):
        actions.append(point)
        if click_error:
            raise installer.siliconsheep.AcceptanceError("original input refused")

    vnc = SimpleNamespace(click_when_converged=click, capture=lambda path: None)
    return proc, vnc, actions


def test_actual_driver_failure_retains_entry_start_transition_last_state(monkeypatch, tmp_path):
    proc, vnc, actions = drive_fixture(monkeypatch, ["Continue", "Start", "Stop"])
    with pytest.raises(native.JourneyError, match="guest exited before copy deadline"):
        native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path)
    data = json.loads((tmp_path / "installer-copy-timeline.json").read_text())
    assert [e["event"] for e in data["events"]] == [
        "phase-entry", "Start-advertised", "Start-action-submitted",
        "post-start-state-observed", "terminal-failure"]
    assert data["lastSemanticState"]["state"]["buttons"] == ["Stop"]
    assert all(e["epoch"]-e["monotonic"] == 1000 for e in data["events"])
    assert data["generation"]["status"] == "UNMEASURED"
    assert len(actions) == 2  # unchanged Continue and Start actions, no diagnostic input


def test_prestart_failure_does_not_invent_start(monkeypatch, tmp_path):
    proc, vnc, _ = drive_fixture(monkeypatch, ["Continue"])
    with pytest.raises(native.JourneyError):
        native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path)
    data = json.loads((tmp_path / "installer-copy-timeline.json").read_text())
    assert [e["event"] for e in data["events"]] == ["phase-entry", "terminal-failure"]
    assert data["lastSemanticState"]["state"]["buttons"] == ["Continue"]


def test_failed_start_submission_is_distinct_from_advertised(monkeypatch, tmp_path):
    proc, vnc, _ = drive_fixture(monkeypatch, ["Start"], click_error=True)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="original input refused"):
        native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path)
    data = json.loads((tmp_path / "installer-copy-timeline.json").read_text())
    assert [e["event"] for e in data["events"]] == [
        "phase-entry", "Start-advertised", "terminal-failure"]


def test_receipt_disk_error_does_not_mask_original_failure(monkeypatch, tmp_path, capsys):
    proc, vnc, _ = drive_fixture(monkeypatch, ["Start"], click_error=True)
    original = type(tmp_path).write_text

    def disk_full(path, *args, **kwargs):
        if path.name in {"installer-copy-timeline.json", "installer-copy-stage-result.json"}:
            raise OSError("disk full")
        return original(path, *args, **kwargs)

    monkeypatch.setattr(type(tmp_path), "write_text", disk_full)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="original input refused"):
        native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path)
    assert "disk full" in capsys.readouterr().err


def test_timeout_receipt_keeps_original_disposition(monkeypatch, tmp_path):
    proc = SimpleNamespace(poll=lambda: None)

    def expire(*args, **kw):
        kw["deadline_observer"](100, 105)
        kw["phase_observer"]({"event": "phase-entry", "monotonic": 100, "epoch": 1100})
        raise installer.siliconsheep.AcceptanceError(native.INSTALLER_COPY_DEADLINE_ERROR)

    monkeypatch.setattr(installer, "drive_installer", expire)
    monkeypatch.setattr(native.time, "monotonic", lambda: 107)
    with pytest.raises(native.JourneyError, match="copy deadline expired"):
        native.run_installer_copy_stage(None, tmp_path, proc, tmp_path)
    data = json.loads((tmp_path / "installer-copy-timeline.json").read_text())
    assert data["deadlineBasis"] == "host-monotonic-wall"
    assert data["events"][-1]["outcome"] == "copy-deadline-expired"
    assert data["events"][-1]["deadlineMonotonic"] == 105


@pytest.mark.parametrize("fault", [None, "wrong-home", "stale-pid"])
def test_generation_reuses_actual_kernel_lease_home_join(monkeypatch, tmp_path, fault):
    run = tmp_path / "slot0/runs/owned"
    run.mkdir(parents=True)
    home = tmp_path / "owned.sheepvm"
    home.mkdir()
    birth = "Wed Oct 14 12:23:44 2026"
    epoch = int(datetime.strptime(birth, "%a %b %d %H:%M:%S %Y").timestamp())
    args = f"/owned/SheepShaver --config {run}/prefs"
    (run / "launch").write_text(
        f"binary=/owned/SheepShaver\nprefs={run}/prefs\nenv=HOME={home if fault != 'wrong-home' else tmp_path}\n")
    (run.parents[1] / "lease").write_text(
        f"emu_pid={777 if fault != 'stale-pid' else 778}\nwrapper_pid=776\n"
        f"label=siliconsheep\nstart={epoch}\nemu_start={epoch}\nrundir={run}\n")

    def ps(argv, **kwargs):
        return SimpleNamespace(returncode=0, stdout=birth if argv[-1] == "lstart=" else args)

    monkeypatch.setattr(native.subprocess, "run", ps)
    receipt = native.installer_copy_generation(home, 777)
    assert receipt["status"] == ("BOUND_BEFORE_PHASE_ENTRY" if fault is None else "UNMEASURED")
    if fault is None:
        assert receipt["guest"]["run_dir"] == str(run)
        assert receipt["guest"]["emu_start"] == epoch


def test_observer_exception_does_not_change_actual_driver_error(monkeypatch, tmp_path):
    proc, vnc, actions = drive_fixture(monkeypatch, ["Continue", "Start", "Stop"])

    def broken(_event):
        raise RuntimeError("optional observer refused")

    with pytest.raises(installer.siliconsheep.AcceptanceError,
                       match="Mac OS installer did not complete within the timeout"):
        installer.drive_installer(vnc, tmp_path, proc, tmp_path, phase_observer=broken)
    assert len(actions) == 2


def test_unexpected_host_error_keeps_exception_identity_and_last_sample(monkeypatch, tmp_path):
    proc, vnc, _ = drive_fixture(monkeypatch, ["Start"])
    original = ValueError("host input failed")

    def failed(*_point):
        raise original

    vnc.click_when_converged = failed
    with pytest.raises(ValueError) as caught:
        native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path)
    assert caught.value is original
    data = json.loads((tmp_path / "installer-copy-timeline.json").read_text())
    assert data["terminal"]["event"] == "terminal-host-error"
    assert data["lastSemanticState"]["state"]["buttons"] == ["Start"]


def test_actual_driver_success_has_explicit_terminal_and_last_sample(monkeypatch, tmp_path):
    proc, vnc, _ = drive_fixture(monkeypatch, ["Start", "Quit"])
    proc.poll = lambda: None
    monkeypatch.setattr(installer, "wait_for_installer_quit", lambda *_args: None)
    result = native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path)
    assert result["deadlineBasis"] == "host-monotonic-wall"
    stage = json.loads((tmp_path / "installer-copy-stage-result.json").read_text())
    phase = json.loads((tmp_path / "installer-copy-phase.json").read_text())
    assert stage["deadlineBasis"] == phase["deadlineBasis"] == result["deadlineBasis"]
    assert result["effectiveTimeoutSeconds"] == installer.INSTALLER_COPY_TIMEOUT
    data = json.loads((tmp_path / "installer-copy-timeline.json").read_text())
    assert data["terminal"]["event"] == "terminal-success"
    assert data["terminal"]["outcome"] == "completed"
    assert data["lastSemanticState"]["state"]["buttons"] == ["Quit"]


@pytest.mark.parametrize("receipt", ["{truncated", "[]", "null", '"not a phase"'])
def test_bad_phase_receipt_preserves_original_input_failure(monkeypatch, tmp_path, capsys, receipt):
    proc, vnc, _ = drive_fixture(monkeypatch, ["Start"], click_error=True)
    (tmp_path / "installer-copy-phase.json").write_text(receipt)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="original input refused"):
        native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path)
    result = json.loads((tmp_path / "installer-copy-stage-result.json").read_text())
    assert result["error"] == "original input refused"
    assert "copyPhase" not in result
    assert "installer copy phase unavailable" in capsys.readouterr().err


def test_unreadable_phase_receipt_preserves_guest_exit(monkeypatch, tmp_path, capsys):
    phase = tmp_path / "installer-copy-phase.json"
    phase.write_text("{}")
    read_text = type(tmp_path).read_text

    def denied(path, *args, **kwargs):
        if path == phase:
            raise PermissionError("phase access denied")
        return read_text(path, *args, **kwargs)

    monkeypatch.setattr(type(tmp_path), "read_text", denied)
    monkeypatch.setattr(native.time, "monotonic", lambda: 120.0)

    def exited(*args, **kwargs):
        kwargs["deadline_observer"](100.0, 4300.0)
        raise installer.siliconsheep.AcceptanceError(native.INSTALLER_COPY_DEADLINE_ERROR)

    monkeypatch.setattr(installer, "drive_installer", exited)
    with pytest.raises(native.JourneyError, match="guest exited before copy deadline"):
        native.run_installer_copy_stage(None, tmp_path, SimpleNamespace(poll=lambda: 70), tmp_path)
    result = json.loads((tmp_path / "installer-copy-stage-result.json").read_text())
    assert result["outcome"] == "guest-exited-before-copy-deadline"
    assert result["guestProcessExitCode"] == 70
    assert "copyPhase" not in result
    assert "phase access denied" in capsys.readouterr().err


def lifecycle_record(path):
    return json.loads((path / "lifecycle.json").read_text())


def test_lifecycle_rollup_uses_actual_driver_boundaries(monkeypatch, tmp_path):
    proc, vnc, actions = drive_fixture(monkeypatch, ["Start", "Quit"])
    proc.poll = lambda: None
    monkeypatch.setattr(installer, "wait_for_installer_quit", lambda *_args: None)
    lifecycle = native.LifecycleObservations(tmp_path)
    log = tmp_path / "boot.log"
    log.write_text("[READY] desktop settled\n")
    lifecycle.installer_ready(log, None)
    native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path,
                                    boot_log=log, lifecycle=lifecycle)
    lifecycle.observe("target-boot", "launch-requested")
    lifecycle.finish({"verdict": "PASS", "originalField": "preserved"})
    record = lifecycle_record(tmp_path)
    assert record["verdict"] == "PASS" and record["originalField"] == "preserved"
    observed = record["phaseObservations"]
    assert observed["clockBasis"] == "host-monotonic-wall"
    assert observed["attemptId"]
    assert [(e["phase"], e["boundary"]) for e in observed["events"]] == [
        ("installer-boot", "READY-observed"), ("copy", "phase-entry"),
        ("copy", "Start-action-submitted"), ("copy", "copy-completed"),
        ("target-boot", "launch-requested")]
    stamps = [e["observedMonotonic"] for e in observed["events"]]
    assert stamps == sorted(stamps)
    assert all(e["generation"]["status"] == "UNMEASURED" for e in observed["events"])
    assert len(actions) == 2  # Start and Quit only; the observer authorizes no input.


def test_lifecycle_partial_failure_never_invents_completion(monkeypatch, tmp_path):
    proc, vnc, _ = drive_fixture(monkeypatch, ["Start"], click_error=True)
    lifecycle = native.LifecycleObservations(tmp_path)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="original input refused"):
        native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path, lifecycle=lifecycle)
    record = lifecycle_record(tmp_path)
    assert record["observationStatus"] == "partial" and "verdict" not in record
    assert [e["boundary"] for e in record["phaseObservations"]["events"]] == ["phase-entry"]
    assert native.LifecycleObservations(tmp_path).record["attemptId"] != \
        record["phaseObservations"]["attemptId"]


@pytest.mark.parametrize("contents", [None, "[SYSV] osVersion=0x0922\n", "[READY] desktop settled\n"])
def test_installer_ready_missing_inputs_are_explicit(monkeypatch, tmp_path, contents):
    lifecycle = native.LifecycleObservations(tmp_path)
    log = tmp_path / "boot.log"
    if contents is not None:
        log.write_text(contents)
    # An unavailable PID is optional instrumentation, not a new journey failure.
    monkeypatch.setattr(installer, "managed_emulator_pid", lambda _: (_ for _ in ()).throw(
        ValueError("no owned PID")))
    lifecycle.installer_ready(log, tmp_path)
    event = lifecycle_record(tmp_path)["phaseObservations"]["events"][0]
    assert event["boundary"] == ("READY-observed" if contents and "[READY]" in contents
                                  else "READY-unmeasured")
    assert event["generation"]["status"] == "UNMEASURED"


@pytest.mark.parametrize("fault", [None, "other-run", "pre-attempt"])
def test_lifecycle_generation_must_match_boot_and_attempt(monkeypatch, tmp_path, fault):
    monkeypatch.setattr(native.time, "time", lambda: 1000.5)
    lifecycle = native.LifecycleObservations(tmp_path)
    (tmp_path / "boot.log").write_text("[READY] desktop settled\n")
    (tmp_path / "foreign").mkdir()
    generation = {"status": "BOUND_BEFORE_PHASE_ENTRY", "guest": {
        "run_dir": str(tmp_path if fault != "other-run" else tmp_path / "foreign"),
        "start": 999 if fault == "pre-attempt" else 1000}}
    lifecycle.observe("restart-boot", "READY-observed", generation=generation,
                      boot_log=tmp_path / "boot.log")
    event = lifecycle_record(tmp_path)["phaseObservations"]["events"][0]
    assert event["generation"]["status"] == (
        "BOUND_BEFORE_PHASE_ENTRY" if fault is None else "UNMEASURED")


@pytest.mark.parametrize("bad", [{}, {"monotonic": "bad"}, {"monotonic": float("nan")}])
def test_malformed_optional_event_does_not_add_fake_time(tmp_path, bad):
    lifecycle = native.LifecycleObservations(tmp_path)
    lifecycle.observe("copy", "copy-completed", event=bad)
    assert lifecycle.record["events"] == []


def test_lifecycle_disk_full_preserves_original_driver_failure(monkeypatch, tmp_path):
    proc, vnc, _ = drive_fixture(monkeypatch, ["Start"], click_error=True)
    lifecycle = native.LifecycleObservations(tmp_path)
    original = type(tmp_path).write_text

    def full(path, *args, **kwargs):
        if path.name == "lifecycle.json":
            raise OSError("disk full")
        return original(path, *args, **kwargs)

    monkeypatch.setattr(type(tmp_path), "write_text", full)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="original input refused"):
        native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path, lifecycle=lifecycle)


@pytest.mark.parametrize("fault", [None, "other-directory", "missing-directory",
                                   "missing-log", "pre-attempt", "unbound"])
def test_existing_directory_alias_never_substitutes_for_owner_identity(
        monkeypatch, tmp_path, fault):
    monkeypatch.setattr(native.time, "time", lambda: 1000.5)
    lifecycle = native.LifecycleObservations(tmp_path)
    run = tmp_path / "real-run"
    run.mkdir()
    log = run / "boot.log"
    if fault != "missing-log":
        log.write_text("[READY] desktop settled\n")
    alias = tmp_path / "alias-run"
    alias.symlink_to(run, target_is_directory=True)
    other = tmp_path / "other-run"
    other.mkdir()
    run_dir = (other if fault == "other-directory" else tmp_path / "absent"
               if fault == "missing-directory" else alias)
    generation = {"status": "UNMEASURED" if fault == "unbound" else
                  "BOUND_BEFORE_PHASE_ENTRY", "guest": {
                      "run_dir": str(run_dir),
                      "start": 999 if fault == "pre-attempt" else 1000}}
    lifecycle.observe("target-boot", "READY-observed", generation=generation, boot_log=log)
    event = lifecycle_record(tmp_path)["phaseObservations"]["events"][0]
    assert event["generation"]["status"] == (
        "BOUND_BEFORE_PHASE_ENTRY" if fault is None else "UNMEASURED")
    if fault is None:
        # Keep the raw owner's token; accepting an existing alias does not rewrite it.
        assert event["generation"]["guest"]["run_dir"] == str(alias)


def test_directory_join_io_error_is_unmeasured_not_a_new_journey_error(monkeypatch, tmp_path):
    lifecycle = native.LifecycleObservations(tmp_path)
    log = tmp_path / "boot.log"
    log.write_text("[READY] desktop settled\n")

    def unavailable(*args):
        raise OSError("directory disappeared")

    monkeypatch.setattr(type(tmp_path), "samefile", unavailable)
    lifecycle.observe("target-boot", "READY-observed", boot_log=log, generation={
        "status": "BOUND_BEFORE_PHASE_ENTRY", "guest": {
            "run_dir": str(tmp_path), "start": int(lifecycle.record["startedEpoch"])}})
    event = lifecycle_record(tmp_path)["phaseObservations"]["events"][0]
    assert event["generation"]["status"] == "UNMEASURED"


def test_actual_copy_entry_rechecks_later_ready_without_backdating(monkeypatch, tmp_path):
    proc, vnc, actions = drive_fixture(monkeypatch, ["Start", "Quit"])
    proc.poll = lambda: None
    monkeypatch.setattr(installer, "wait_for_installer_quit", lambda *_args: None)
    lifecycle = native.LifecycleObservations(tmp_path)
    log = tmp_path / "boot.log"
    log.write_text("[SYSV] osVersion=0x0922\n")
    lifecycle.installer_ready(log, None)
    monkeypatch.setattr(native.time, "monotonic", lambda: 110.0)
    log.write_text("[SYSV] osVersion=0x0922\n[READY] desktop settled\n")
    native.run_installer_copy_stage(vnc, tmp_path, proc, tmp_path,
                                    boot_log=log, lifecycle=lifecycle)
    # A third probe neither backdates nor repeats an already observed READY.
    monkeypatch.setattr(native.time, "monotonic", lambda: 120.0)
    lifecycle.installer_ready(log, None)
    events = lifecycle_record(tmp_path)["phaseObservations"]["events"]
    assert [(e["boundary"], e["observedMonotonic"]) for e in events[:3]] == [
        ("READY-unmeasured", 100.0), ("READY-observed", 110.0), ("phase-entry", 110.0)]
    assert sum(e["boundary"] == "READY-observed" for e in events) == 1
    assert len(actions) == 2


def test_required_core_write_keeps_original_io_failure(monkeypatch, tmp_path):
    lifecycle = native.LifecycleObservations(tmp_path)
    original = OSError("required lifecycle evidence disk full")

    def full(*args, **kwargs):
        raise original

    monkeypatch.setattr(type(tmp_path), "write_text", full)
    with pytest.raises(OSError) as caught:
        lifecycle.finish({"verdict": "PASS", "coreField": "kept"}, required=True)
    assert caught.value is original


@pytest.mark.parametrize("malformed", [object(), float("nan")])
def test_malformed_added_metadata_preserves_required_core_record(tmp_path, capsys, malformed):
    lifecycle = native.LifecycleObservations(tmp_path)
    lifecycle.record["events"].append(malformed)
    core = {"verdict": "PASS", "coreField": {"kept": True}}
    lifecycle.finish(core, required=True)
    assert lifecycle_record(tmp_path) == core
    assert "lifecycle observation unavailable" in capsys.readouterr().err
