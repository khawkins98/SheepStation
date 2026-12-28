"""Exercise the Wave-3 publishers with the real slot lease and synthetic I/O."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
from unittest.mock import Mock

import pytest
from runner_fixture import stub_runner_constructor

import run_appleworks_smoke as appleworks
import run_apps_922 as apps
import run_newworld_workload as workload
import run_photoshop_smoke as photoshop
from sse2e import fast_path, session
import test_newworld_benchmark as benchmark_tests
from test_vm_policy import DEFAULT_ON, PINNED


LIVE = "[JIT-FASTPATH] when=exit state=LIVE held_now=none held_while_off=none"
OFF = "[JIT-FASTPATH] when=exit state=OFF held_now=NM_TRACE held_while_off=JIT_PROFILE"
APP_RUNNERS = pytest.mark.parametrize(
    "module", [apps, appleworks, workload, photoshop],
    ids=["apps-922", "appleworks", "workload", "photoshop"],
)


def _noop(*args, **kwargs):
    pass


@pytest.fixture
def owned_slot(tmp_path, monkeypatch):
    return benchmark_tests.owned_slot.__wrapped__(tmp_path, monkeypatch)


def _run(module, runner, at_launch, source, artifacts, monkeypatch):
    """Stub the UI and private disk only. Keep the runner's publication and cleanup."""
    stub_runner_constructor(monkeypatch, module, lambda *a, **k: runner)
    monkeypatch.setattr(module.time, "sleep", _noop)
    monkeypatch.setattr(module.drive, "clean_shutdown", lambda *a: True)
    if module is apps:
        monkeypatch.setattr(runner, "boot_admission", {}, raising=False)
        monkeypatch.setattr(apps.sheep_assets, "resolve",
                            lambda *_: SimpleNamespace(ok=True, path=source))
        monkeypatch.setattr(apps, "_apply_su_schedule", _noop)
        monkeypatch.setattr(apps, "_clone_disk", _noop)
        monkeypatch.setattr(apps, "_ready", lambda *a, **k: at_launch() or Mock())
        monkeypatch.setattr(apps, "_simpletext_activity", _noop)
        monkeypatch.setattr(apps, "_simpletext_readback",
                            lambda _, result: result.update(saved_document={
                                "path": "fixture", "data_bytes": 4,
                            }))
        return apps.main(["simpletext", "--native-nvram", "off",
                          "--artifact-dir", str(artifacts)])

    monkeypatch.setattr(module, "wait_for_port", lambda *_: True, raising=False)
    monkeypatch.setattr(module, "Vnc", lambda **_: Mock(), raising=False)
    monkeypatch.setattr(runner, "attach_console", lambda *a, **k: Mock(), raising=False)
    monkeypatch.setattr(module.drive, "_await_ready", lambda *a, **k: True)
    if module is appleworks:
        monkeypatch.setenv("NS_E2E_APPLEWORKS_DISK", str(source))
        monkeypatch.setenv("NS_E2E_APPLEWORKS_ARTIFACT_DIR", str(artifacts))
        monkeypatch.setattr(appleworks, "_validate_provenance",
                            lambda *_: at_launch() or (Path("fixture"), {}, {}))
        monkeypatch.setattr(appleworks, "UiDriver", lambda **_: Mock())
        monkeypatch.setattr(appleworks.finder_mod, "dispatch_open", lambda *a, **k: 0)
        for name in ("_clone_disk", "_capture", "_open_finder_path",
                     "_await_region_transition", "_await_save_dialog", "_quit_appleworks_to_finder"):
            monkeypatch.setattr(appleworks, name, _noop)
        for name in ("restore_settle", "wait_for_app_event", "wait_until"):
            monkeypatch.setattr(appleworks.waits, name, _noop)
        for name in ("_await_window_restoration", "_await_finder_answers"):
            monkeypatch.setattr(appleworks, name, lambda *_: 0.1)
        monkeypatch.setattr(appleworks, "_latest_appleworks_modal",
                            lambda *_: SimpleNamespace(win=1))
        monkeypatch.setattr(appleworks, "_await_replacement_result", lambda *_: (1.0, "fixture"))
        monkeypatch.setattr(appleworks, "_replacement_count",
                            lambda *_: appleworks.EXPECTED_REPLACEMENTS)
        monkeypatch.setattr(appleworks, "_host_contention_snapshot", lambda *_: {})
        monkeypatch.setattr(appleworks, "_ocr", lambda *_: "fixture")
        monkeypatch.setattr(appleworks, "_adb_key_summary",
                            lambda *_: {"attempted": 1, "delivered": 1, "overflow": 0})
        monkeypatch.setattr(appleworks, "_read_saved_document",
                            lambda *_: ("fixture", 1, appleworks.SAVED_TEXT_WITNESS, []))
        return appleworks.main()

    artifacts.mkdir()
    if module is photoshop:
        clean_disk = source.parent / "clean.dsk"
        monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(source))
        monkeypatch.setenv("NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT", str(clean_disk))
        monkeypatch.setattr(photoshop, "_artifact_dir", lambda: artifacts)
        monkeypatch.setattr(photoshop, "_clone_disk", lambda _, output: output.touch())
        monkeypatch.setattr(photoshop, "_record_witness_provenance",
                            lambda *a: at_launch())
        monkeypatch.setattr(photoshop, "_capture_state", _noop)
        return photoshop.main([])

    monkeypatch.setenv("NS_E2E_APPSDISK", str(source))
    monkeypatch.setattr(workload, "_artifact_dir", lambda _: artifacts)
    monkeypatch.setattr(workload, "_build_media", lambda *_: source)
    monkeypatch.setattr(workload, "_validated_asset_sha", lambda *_: "fixture")
    monkeypatch.setattr(workload, "_validate_provenance", lambda *_: (None, {}, None))
    monkeypatch.setattr(workload, "_capture_state", _noop)
    monkeypatch.setattr(workload.drive, "_await_boot_ready",
                        lambda *a: SimpleNamespace(modal=False))

    if at_launch is _noop:
        def run_journey(_self, _spec, ctx):
            ctx.state["timings"].update(launch_s=1.0, activity_s=2.0, quit_s=3.0)
            ctx.state["provenance"]["experiment"] = {}
            return SimpleNamespace(lease_refusal=None, ok=True)

        monkeypatch.setattr(workload.JourneyRunner, "run", run_journey)
    else:
        monkeypatch.setattr(workload, "_launch", lambda *a: at_launch())
    return workload._single_run(["runner", "pinball-smoke"])


@APP_RUNNERS
@pytest.mark.parametrize("scenario", [
    "success", "guest_exit", "journey_failure", "missing", "successor", "unbound",
])
def test_result_publication(owned_slot, module, scenario, tmp_path, monkeypatch, capsys):
    runner, proc, fields, processes, publish = owned_slot
    boot_log = Path(fields["rundir"]) / "boot.log"
    source = tmp_path / "source.dsk"
    source.touch()
    artifacts = tmp_path / "artifacts"
    # Keep wrapper output visible as a negative control. It never certifies a receipt.
    runner._lines.append(OFF + "\n")
    proc.stdout = iter([])
    monkeypatch.setenv("NS_E2E_PHASE_PROFILE", "0")  # _single_run changes it in place.

    at_launch = _noop
    if scenario == "success":
        finish = benchmark_tests._wrapper_finishes(runner, proc, fields, processes, code=0)

        def finish_success(timeout):
            policy = DEFAULT_ON if module in (apps, appleworks) else PINNED
            boot_log.write_text(policy + "\n" + LIVE + "\n")
            processes.pop(103)
            return finish(timeout)

        proc.on_wait = finish_success
        monkeypatch.setattr(runner, "request_shutdown", _noop)
        runner._lines.append("BOOT-VERDICT: PASS\n")
    elif scenario == "unbound":
        fields["label"] = "foreign-label"
        publish()
        boot_log.write_text(OFF + "\n")
        proc.code = 1  # One lease-discovery pass. No wait.
    elif scenario == "journey_failure":
        finish = benchmark_tests._wrapper_finishes(runner, proc, fields, processes, code=143)

        def finish_after_terminate(timeout):
            boot_log.write_text(OFF + "\n")
            return finish(timeout)

        monkeypatch.setattr(proc, "terminate", lambda: processes.pop(103))
        proc.on_wait = finish_after_terminate

        def at_launch():
            raise RuntimeError("fixture step failed")
    else:
        trigger, state = benchmark_tests.action_exit_scenario(
            owned_slot, "successor" if scenario == "successor" else "guest_exit", monkeypatch)

        def at_launch():
            def exit_or_replace():
                trigger()
                finish = proc.on_wait

                def finish_with_log(timeout):
                    if scenario == "guest_exit":
                        boot_log.write_text(OFF + "\n")
                    elif scenario == "missing":
                        boot_log.unlink()
                    else:
                        (state["successor"] / "boot.log").write_text(OFF + "\n")
                    return finish(timeout)

                proc.on_wait = finish_with_log

            runner.action(exit_or_replace)

    if scenario != "success":
        monkeypatch.setattr(runner, "request_shutdown",
                            lambda: pytest.fail("failed journey requested guest shutdown"))
    code = _run(module, runner, at_launch, source, artifacts, monkeypatch)
    result_path = artifacts / "result.json"
    captured = capsys.readouterr()
    err = captured.err
    if scenario == "success":
        assert code == 0, captured.out
        result = json.loads(result_path.read_text())
        if module is workload:
            assert "verdict" not in result
        else:
            assert result["verdict"] == "PASS"
        assert result["bootLogReceipts"] == {
            "jitFastPathLine": LIVE, "jitFastPathState": "LIVE", "jitFastPathHeld": [],
        }
        assert "JIT fast path was OFF" not in err
    elif scenario in ("guest_exit", "journey_failure"):
        assert code == 1, captured.out
        result = json.loads(result_path.read_text())
        assert result["verdict"] == "FAIL"
        if scenario == "guest_exit":
            assert result["slot_outcome"]["exit"] == 70
        assert result["bootLogReceipts"] == {
            "jitFastPathLine": OFF, "jitFastPathState": "OFF",
            "jitFastPathHeld": ["JIT_PROFILE", "NM_TRACE"],
        }
        assert err.count("JIT fast path was OFF") == 1
    else:
        expected_code = 1 if scenario == "missing" or (
            scenario == "unbound" and module is photoshop) else 4
        assert code == expected_code, captured.out
        if module is workload:
            assert not result_path.exists()
        else:
            result = json.loads(result_path.read_text())
            assert result["verdict"] == ("FAIL" if code == 1 else "INCONCLUSIVE")
            assert "bootLogReceipts" not in result
        assert "JIT fast path was OFF" not in err
        if scenario == "successor":
            assert state["successor"] / "boot.log" not in state["opened"]


@pytest.fixture
def failed_app(owned_slot, tmp_path, monkeypatch):
    """The guest log and retained lease become complete during cleanup."""
    runner, proc, fields, processes, publish = owned_slot
    boot_log = Path(fields["rundir"]) / "boot.log"
    snapshot = boot_log.with_name("lease.snapshot")
    source = tmp_path / "source.dsk"
    source.touch()
    artifacts = tmp_path / "artifacts"
    monkeypatch.setenv("NS_E2E_PHASE_PROFILE", "0")
    monkeypatch.setattr(runner, "request_shutdown", lambda: pytest.fail("guest shutdown"))
    monkeypatch.setattr(proc, "terminate", lambda: processes.pop(103))
    proc.stdout = iter([])
    finish = benchmark_tests._wrapper_finishes(runner, proc, fields, processes, code=143)
    work_dirs = []
    mkdtemp = tempfile.mkdtemp

    def track_work_dir(suffix=None, prefix=None, dir=None):
        if prefix and prefix.startswith("ns-") and dir is None:
            dir = tmp_path
        path = mkdtemp(suffix=suffix, prefix=prefix, dir=dir)
        if prefix and prefix.startswith("ns-"):
            work_dirs.append(Path(path))
        return path

    monkeypatch.setattr(tempfile, "mkdtemp", track_work_dir)

    def finish_with_snapshot(timeout):
        boot_log.write_text(OFF + "\n")
        code = finish(timeout)
        snapshot.write_bytes(runner.guard.identity.lease_path.read_bytes())
        return code

    proc.on_wait = finish_with_snapshot

    def reuse_slot():
        successor = boot_log.parent.with_name("successor")
        successor.mkdir()
        (successor / "boot.log").write_text(LIVE + "\n")
        fields.update(wrapper_pid="202", emu_pid="203", start="101", rundir=str(successor))
        publish()
        return successor

    def run(module, *, retained=False):
        def at_launch():
            raise RuntimeError("original journey failure")

        assert _run(module, runner, at_launch, source, artifacts, monkeypatch) == 1
        assert work_dirs and all(path.exists() == retained for path in work_dirs)
        return artifacts / "result.json"

    return SimpleNamespace(run=run, runner=runner, proc=proc, processes=processes,
                           reuse_slot=reuse_slot, boot_log=boot_log, snapshot=snapshot)


@APP_RUNNERS
@pytest.mark.parametrize("reuse_during_wait", [False, True])
def test_guest_exit_before_cleanup_settles_receipt(
        failed_app, module, reuse_during_wait, monkeypatch):
    terminate = failed_app.runner.terminate
    finish = failed_app.proc.on_wait
    waits = []

    def guest_exits_before_terminate():
        failed_app.boot_log.write_text(OFF + "\n")
        failed_app.processes.pop(103)
        assert failed_app.proc.poll() is None
        assert not failed_app.snapshot.exists()
        terminate()

    def record_wait(timeout):
        waits.append(timeout)
        code = finish(timeout)
        if reuse_during_wait:
            failed_app.reuse_slot()
        return code

    monkeypatch.setattr(failed_app.runner, "terminate", guest_exits_before_terminate)
    monkeypatch.setattr(failed_app.proc, "on_wait", record_wait)
    # Apps has already recorded pending cleanup when the receipt path settles.
    result = json.loads(failed_app.run(module, retained=module is apps).read_text())
    assert waits == [failed_app.runner.settle_timeout]
    assert result["verdict"] == "FAIL"
    assert result["bootLogReceipts"]["jitFastPathLine"] == OFF


@pytest.mark.parametrize("lease_case", [
    "changed-start", "orphan-wrapper", "successor", "missing", "ambiguous",
])
def test_half_live_receipt_refuses_wait_without_exact_ownership(owned_slot, lease_case, monkeypatch):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    processes.pop(103)
    if lease_case == "changed-start":
        fields["start"] = "101"
    elif lease_case == "orphan-wrapper":
        processes[102]["ppid"] = 1
    elif lease_case == "successor":
        # A half-live successor with the same label would also raise Exited
        # before the guard could compare its identity to the pinned one.
        successor = runner.run_dir.with_name("successor")
        successor.mkdir()
        fields.update(wrapper_pid="202", emu_pid="203", start="101", rundir=str(successor))
        processes[202] = {"ppid": 101, "command": "slot-wrapper"}
    publish()
    lease = runner.guard.identity.lease_path
    if lease_case == "missing":
        lease.unlink()
    elif lease_case == "ambiguous":
        with lease.open("a") as out:
            out.write("start=100\n")
    monkeypatch.setattr(proc, "on_wait", lambda _: pytest.fail("waited without ownership"))

    assert fast_path.journey_receipts(runner, runner="fixture") is None


def test_half_live_receipt_settle_is_bounded(owned_slot, monkeypatch):
    runner, proc, _fields, processes, _publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    processes.pop(103)
    waits = []

    def time_out(timeout):
        waits.append(timeout)
        raise subprocess.TimeoutExpired("fixture relay", timeout)

    monkeypatch.setattr(proc, "on_wait", time_out)
    assert fast_path.journey_receipts(runner, runner="fixture") is None
    assert waits == [runner.settle_timeout]


@APP_RUNNERS
@pytest.mark.parametrize("snapshot_case", ["valid", "missing", "mismatched", "ambiguous", "linked-log"])
def test_completed_receipt_after_slot_reuse(failed_app, module, snapshot_case, monkeypatch):
    finish = failed_app.proc.on_wait

    def finish_then_reuse(timeout):
        code = finish(timeout)
        successor = failed_app.reuse_slot()
        snapshot = failed_app.snapshot
        if snapshot_case == "missing":
            snapshot.unlink()
        elif snapshot_case == "mismatched":
            snapshot.write_text(snapshot.read_text().replace("emu_pid=103", "emu_pid=203"))
        elif snapshot_case == "ambiguous":
            snapshot.write_text(snapshot.read_text() + "emu_pid=103\n")
        elif snapshot_case == "linked-log":
            failed_app.boot_log.unlink()
            failed_app.boot_log.symlink_to(successor / "boot.log")
        return code

    monkeypatch.setattr(failed_app.proc, "on_wait", finish_then_reuse)
    result_path = failed_app.run(module)
    result = json.loads(result_path.read_text()) if result_path.exists() else {}
    if snapshot_case == "valid":
        assert result["verdict"] == "FAIL"
        assert result["bootLogReceipts"]["jitFastPathLine"] == OFF
    else:
        assert "bootLogReceipts" not in result
        assert not result or result["verdict"] == "FAIL"


@APP_RUNNERS
def test_rollover_during_guarded_read_discards_receipt(failed_app, module, monkeypatch):
    real_read = Path.read_text
    rolled_over = False

    def read_then_reuse(path, *args, **kwargs):
        nonlocal rolled_over
        text = real_read(path, *args, **kwargs)
        if path == failed_app.boot_log and failed_app.proc.poll() is not None and not rolled_over:
            rolled_over = True
            failed_app.reuse_slot()
        return text

    monkeypatch.setattr(Path, "read_text", read_then_reuse)
    result_path = failed_app.run(module)
    assert rolled_over
    assert not result_path.exists() or "bootLogReceipts" not in json.loads(result_path.read_text())


@pytest.mark.parametrize("when", ["before-read", "during-read"])
def test_snapshot_at_slot_release_while_relay_is_alive(owned_slot, when, monkeypatch):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    boot_log = runner.run_dir / "boot.log"
    boot_log.write_text(OFF + "\n")
    lease = runner.guard.identity.lease_path

    def release_then_reuse():
        # The wrapper publishes the snapshot before unlock, while its parent
        # relay can still be active and have a pending wait status.
        lease_snapshot = lease.read_text() + "exit_status=143\nend=200\n"
        boot_log.with_name("lease.snapshot").write_text(lease_snapshot)
        processes.pop(103)
        successor = boot_log.parent.with_name("successor")
        successor.mkdir()
        fields.update(wrapper_pid="202", emu_pid="203", start="101", rundir=str(successor))
        publish()

    if when == "before-read":
        release_then_reuse()
        assert proc.poll() is None
        assert runner.read_boot_log_for_receipts() == OFF + "\n"
    else:
        real_read = Path.read_text

        def read_then_reuse(path, *args, **kwargs):
            text = real_read(path, *args, **kwargs)
            if path == boot_log:
                release_then_reuse()
            return text

        monkeypatch.setattr(Path, "read_text", read_then_reuse)
        with pytest.raises(session.LifecycleLeaseError):
            runner.read_boot_log_for_receipts()


@APP_RUNNERS
def test_unavailable_warning_stream_preserves_receipt(failed_app, module, monkeypatch):
    stderr = sys.stderr
    rejected = []

    class BrokenWarningStream:
        def write(self, text):
            if " JIT fast path was OFF " in text:
                rejected.append(text)
                raise BrokenPipeError("fixture rejected the warning")
            return stderr.write(text)

        def flush(self):
            stderr.flush()

    with monkeypatch.context() as patch:
        patch.setattr(sys, "stderr", BrokenWarningStream())
        result_path = failed_app.run(module)
    assert len(rejected) == 1
    result = json.loads(result_path.read_text())
    assert result["verdict"] == "FAIL"
    assert result["bootLogReceipts"]["jitFastPathLine"] == OFF


@APP_RUNNERS
@pytest.mark.parametrize("fault", ["short-write", "replace"])
def test_receipt_publish_failure_preserves_primary_result(failed_app, module, fault, monkeypatch):
    write = Path.write_text
    replace = Path.replace
    primary = []

    def capture_primary(target):
        primary.append(target.read_bytes() if target.exists() else None)

    def short_write(path, data, *args, **kwargs):
        if path.parent.name.startswith(".boot-log-receipts-"):
            capture_primary(path.parent.parent / "result.json")
            write(path, data[:20], *args, **kwargs)
            raise OSError("fixture stopped the staged result write")
        return write(path, data, *args, **kwargs)

    def reject_replace(path, target):
        if path.parent.name.startswith(".boot-log-receipts-"):
            capture_primary(target)
            raise OSError("fixture stopped the result rename")
        return replace(path, target)

    if fault == "short-write":
        monkeypatch.setattr(Path, "write_text", short_write)
    else:
        monkeypatch.setattr(Path, "replace", reject_replace)
    result_path = failed_app.run(module)
    assert len(primary) == 1
    if module is workload:
        assert primary[0] is None
        assert not result_path.exists()
    else:
        assert result_path.read_bytes() == primary[0]
        assert json.loads(result_path.read_text())["verdict"] == "FAIL"
    assert not list(result_path.parent.glob(".boot-log-receipts-*"))
