import errno
import json
import subprocess
from types import SimpleNamespace
from pathlib import Path

import pytest
from runner_fixture import stub_runner_constructor

from sse2e.harness_boot import TEST_BOOT_ARG
import run_newworld_benchmark as benchmark
import run_newworld as lifecycle


@pytest.fixture
def published_lease(tmp_path, monkeypatch):
    """Command-shape tests stub discovery; lease validation is tested below."""
    def discover(proc, **kwargs):
        run = tmp_path / "slot3" / "runs" / "owned"
        run.mkdir(parents=True, exist_ok=True)
        return lifecycle.LifecycleLeaseIdentity(
            run.parents[1] / "lease", run, str(run), 102, 103,
            kwargs["invocation_start"], kwargs["expected_label"], benchmark.EMULATOR)
    monkeypatch.setattr(benchmark, "wait_for_lifecycle_lease", discover)


def test_ab_schedule_is_counterbalanced():
    assert benchmark.ab_schedule(3) == ("A", "B", "B", "A", "A", "B")
    assert benchmark.ab_schedule(2) == ("A", "B", "B", "A")
    with pytest.raises(ValueError):
        benchmark.ab_schedule(0)


def test_validate_launch_provenance_binds_explicit_treatment_and_binary(
        tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"one immutable emulator")
    digest = benchmark.file_sha256(binary)
    revision = "a" * 40
    monkeypatch.setattr(benchmark, "git_revision", lambda: revision)
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "experiment-1")
    monkeypatch.setenv("NS_E2E_ARM", "B")
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_JIT_EXAMPLE")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "1")
    monkeypatch.setenv("NS_E2E_EXPECTED_BINARY_SHA256", digest)
    monkeypatch.setenv("NS_E2E_EXPECTED_GIT_REVISION", revision)
    monkeypatch.setenv(benchmark.REQUIRE_HEARTBEAT_QUIET_ENV, "1")

    resolved, metadata = benchmark.validate_launch_provenance({
        "binary": str(binary),
        "env": "COMMON=1 NS_JIT_EXAMPLE=1 NS_JIT_NO_HEARTBEAT=1",
        "git_head": revision,
    })

    assert resolved == binary.resolve()
    assert metadata == {
        "experiment_id": "experiment-1",
        "arm": "B",
        "treatment_env": "NS_JIT_EXAMPLE",
        "treatment_value": "1",
        "binary_sha256": digest,
        "git_revision": revision,
        "heartbeat_quiet": True,
    }


@pytest.mark.parametrize("launch_quiet", ["", "NS_JIT_NO_HEARTBEAT=0",
                                            "NS_JIT_NO_HEARTBEAT=1 NS_JIT_NO_HEARTBEAT=1"])
def test_validate_launch_provenance_requires_exact_heartbeat_quiet(
        tmp_path, monkeypatch, launch_quiet):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    revision = "f" * 40
    monkeypatch.setattr(benchmark, "git_revision", lambda: revision)
    monkeypatch.setenv(benchmark.REQUIRE_HEARTBEAT_QUIET_ENV, "1")

    with pytest.raises(RuntimeError, match="exact heartbeat-quiet contract"):
        benchmark.validate_launch_provenance({
            "binary": str(binary), "env": launch_quiet, "git_head": revision,
        })


def test_validate_launch_provenance_fails_when_treatment_was_not_launched(
        tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    monkeypatch.setattr(benchmark, "git_revision", lambda: "b" * 40)
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "experiment-1")
    monkeypatch.setenv("NS_E2E_ARM", "A")
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_JIT_EXAMPLE")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "0")
    monkeypatch.setenv("NS_E2E_EXPECTED_BINARY_SHA256", benchmark.file_sha256(binary))
    monkeypatch.setenv("NS_E2E_EXPECTED_GIT_REVISION", "b" * 40)

    with pytest.raises(RuntimeError, match="explicit treatment"):
        benchmark.validate_launch_provenance({
            "binary": str(binary), "env": "COMMON=1", "git_head": "b" * 40,
        })


def test_validate_launch_provenance_binds_an_unset_treatment(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    revision = "e" * 40
    monkeypatch.setattr(benchmark, "git_revision", lambda: revision)
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "experiment-unset")
    monkeypatch.setenv("NS_E2E_ARM", "B")
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_JIT_EXAMPLE")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", benchmark.UNSET_TREATMENT_VALUE)
    monkeypatch.setenv("NS_E2E_EXPECTED_BINARY_SHA256", benchmark.file_sha256(binary))
    monkeypatch.setenv("NS_E2E_EXPECTED_GIT_REVISION", revision)

    resolved, metadata = benchmark.validate_launch_provenance({
        "binary": str(binary), "env": "COMMON=1", "git_head": revision,
    })

    assert resolved == binary.resolve()
    assert metadata["treatment_value"] == benchmark.UNSET_TREATMENT_VALUE

    with pytest.raises(RuntimeError, match="included the unset treatment"):
        benchmark.validate_launch_provenance({
            "binary": str(binary), "env": "COMMON=1 NS_JIT_EXAMPLE=0",
            "git_head": revision,
        })


def test_generic_ab_runner_uses_one_binary_and_writes_bound_summary(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"one immutable emulator")
    history = tmp_path / "history.csv"
    rows: list[dict[str, str]] = []
    child_envs: list[dict[str, str]] = []
    revision = "c" * 40
    digest = benchmark.file_sha256(binary)

    monkeypatch.setattr(benchmark, "HERE", tmp_path)
    monkeypatch.setattr(benchmark, "EMULATOR", binary)
    monkeypatch.setattr(benchmark, "git_revision", lambda: revision)
    monkeypatch.setattr(benchmark.bench_export, "read_history", lambda _path: list(rows))
    monkeypatch.setattr(
        benchmark.bench_export, "summarize",
        lambda arm_rows, metrics: {"cpu": {"median": float(len(arm_rows) or 1)}},
    )
    monkeypatch.setattr(
        benchmark.bench_export, "format_summary", lambda summary, label: label)
    monkeypatch.setenv("NS_E2E_AB_ENV", "NS_JIT_EXAMPLE")
    monkeypatch.setenv("NS_E2E_AB_A", "0")
    monkeypatch.setenv("NS_E2E_AB_B", "1")
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "experiment-1")

    def fake_run(command, *, env):
        child_envs.append(env)
        rows.append({
            "experiment_id": env["NS_E2E_EXPERIMENT_ID"],
            "arm": env["NS_E2E_ARM"],
            "treatment_env": env["NS_E2E_TREATMENT_ENV"],
            "treatment_value": env["NS_E2E_TREATMENT_VALUE"],
            "binary_sha256": env["NS_E2E_EXPECTED_BINARY_SHA256"],
            "git_revision": env["NS_E2E_EXPECTED_GIT_REVISION"],
            "guest_clock_valid": "1", "cpu": "1",
        })
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(benchmark.subprocess, "run", fake_run)

    assert benchmark._run_ab(3) == 0
    summary = json.loads(
        (tmp_path / "artifacts" / "newworld-ab-experiment-1" / "summary.json").read_text())
    assert summary["schedule"] == ["A", "B", "B", "A", "A", "B"]
    assert summary["binary_sha256"] == digest
    assert summary["git_revision"] == revision
    assert summary["complete"] is True
    assert [env["NS_E2E_TREATMENT_VALUE"] for env in child_envs] == ["0", "1", "1", "0", "0", "1"]
    assert all(env["NS_E2E_EXPECTED_BINARY_SHA256"] == digest for env in child_envs)


def test_generic_ab_runner_fails_closed_on_history_mismatch(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    rows: list[dict[str, str]] = []
    monkeypatch.setattr(benchmark, "HERE", tmp_path)
    monkeypatch.setattr(benchmark, "EMULATOR", binary)
    monkeypatch.setattr(benchmark, "git_revision", lambda: "d" * 40)
    monkeypatch.setattr(benchmark.bench_export, "read_history", lambda _path: list(rows))
    monkeypatch.setattr(benchmark.bench_export, "summarize", lambda rows, metrics: {})
    monkeypatch.setattr(benchmark.bench_export, "format_summary", lambda summary, label: label)
    monkeypatch.setenv("NS_E2E_AB_ENV", "NS_JIT_EXAMPLE")
    monkeypatch.setenv("NS_E2E_AB_A", "0")
    monkeypatch.setenv("NS_E2E_AB_B", "1")
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "mismatch")

    def fake_run(command, *, env):
        rows.append({
            "experiment_id": "wrong", "arm": env["NS_E2E_ARM"],
            "treatment_env": "NS_JIT_EXAMPLE",
            "treatment_value": env["NS_E2E_TREATMENT_VALUE"],
            "binary_sha256": env["NS_E2E_EXPECTED_BINARY_SHA256"],
            "git_revision": env["NS_E2E_EXPECTED_GIT_REVISION"],
        })
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(benchmark.subprocess, "run", fake_run)
    assert benchmark._run_ab(3) == 1
    summary = json.loads(
        (tmp_path / "artifacts" / "newworld-ab-mismatch" / "summary.json").read_text())
    assert summary["complete"] is False
    assert len(summary["runs"]) == 1
    assert "history provenance" in summary["failure"]


def test_slot_runner_places_emulator_args_after_slot_wrapper_args(tmp_path, monkeypatch, published_lease):
    captured: list[str] = []

    class FakeProcess:
        pid = 101
        stdout = iter([
            "ss-slot-boot: launching (timeout=360s label=test) "
            "→ /tmp/ss-slots/slot3/runs/test/boot.log\n",
        ])

        @staticmethod
        def poll():
            return None

    def fake_popen(command, **_kwargs):
        captured.extend(command)
        return FakeProcess()

    monkeypatch.setattr(benchmark.subprocess, "Popen", fake_popen)
    runner = benchmark.SlotRunner(
        tmp_path / "system.dsk", tmp_path / "ui", 3,
        extra_env={"NS_TEST_PROBE": "1"},
        emulator_args=("--mousebus", "adb"),
    )
    runner.start()

    first_separator = captured.index("--")
    assert captured[first_separator - 6:first_separator] == [
        "--env", "NS_TEST_PROBE=1",
        "--env", f"NS_CONSOLE_OWNER_PID={benchmark.os.getpid()}",
        "--env", "NS_CONSOLE_MANAGED=1",
    ]
    assert captured[first_separator:] == [
        "--", TEST_BOOT_ARG, "--slot", "3", "--exclusive", "--", "--mousebus", "adb",
    ]


def test_slot_runner_adds_quiet_only_for_measured_workload_child(tmp_path, monkeypatch, published_lease):
    commands: list[list[str]] = []

    class FakeProcess:
        pid = 101
        def __init__(self):
            self.stdout = iter([
                "ss-slot-boot: launching (timeout=360s label=test) "
                "→ /tmp/ss-slots/slot3/runs/test/boot.log\n",
            ])

        @staticmethod
        def poll():
            return None

    monkeypatch.setattr(
        benchmark.subprocess, "Popen",
        lambda command, **_kwargs: (commands.append(command), FakeProcess())[1])

    benchmark.SlotRunner(tmp_path / "ordinary.dsk", tmp_path / "ui-a", 3).start()
    monkeypatch.setenv(benchmark.REQUIRE_HEARTBEAT_QUIET_ENV, "1")
    benchmark.SlotRunner(tmp_path / "measured.dsk", tmp_path / "ui-b", 4).start()

    assert "NS_JIT_NO_HEARTBEAT=1" not in commands[0]
    assert commands[1].count("NS_JIT_NO_HEARTBEAT=1") == 1


def test_slot_runner_removes_unset_treatment_from_launch(tmp_path, monkeypatch, published_lease):
    captured_command: list[str] = []
    captured_env: dict[str, str] = {}

    class FakeProcess:
        pid = 101
        stdout = iter([
            "ss-slot-boot: launching (timeout=360s label=test) "
            "→ /tmp/ss-slots/slot3/runs/test/boot.log\n",
        ])

        @staticmethod
        def poll():
            return None

    def fake_popen(command, **kwargs):
        captured_command.extend(command)
        captured_env.update(kwargs["env"])
        return FakeProcess()

    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_JIT_EXAMPLE")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", benchmark.UNSET_TREATMENT_VALUE)
    monkeypatch.setenv("NS_JIT_EXAMPLE", "inherited-bad-value")
    monkeypatch.setattr(benchmark.subprocess, "Popen", fake_popen)

    benchmark.SlotRunner(tmp_path / "system.dsk", tmp_path / "ui", 3).start()

    assert not any(item == "NS_JIT_EXAMPLE=__UNSET__" for item in captured_command)
    assert "NS_JIT_EXAMPLE" not in captured_env


def test_slot_runner_preserves_wrapper_output_before_boot_log(tmp_path):
    runner = benchmark.SlotRunner(tmp_path / "system.dsk", tmp_path / "ui", 3)
    runner._lines.extend([
        "ss-slot-boot: machine-wide benchmark lease is active\n",
        "ss-slot-boot: waiting\n",
    ])

    assert runner.log_text() == (
        "ss-slot-boot: machine-wide benchmark lease is active\n"
        "ss-slot-boot: waiting\n"
    )
    with pytest.raises(RuntimeError, match="slot run has no boot log"):
        _ = runner.boot_log


@pytest.fixture
def owned_slot(tmp_path, monkeypatch):
    """Exercise real discovery/guard code with a controlled process table."""
    run = tmp_path / "slot3" / "runs" / "owned"
    run.mkdir(parents=True)
    lease = run.parents[1] / "lease"
    runner = benchmark.SlotRunner(tmp_path / "media", tmp_path / "ui", 3)
    fields = dict(wrapper_pid="102", emu_pid="103", start="100",
                  rundir=str(run), label=runner.label, binary=str(benchmark.EMULATOR))
    processes = {
        101: {"ppid": 1, "command": "sheep"},
        102: {"ppid": 101, "command": "slot-wrapper"},
        103: {"ppid": 102, "command": str(benchmark.EMULATOR)},
    }
    class Process:
        pid = 101
        # Even a syntactically valid foreign log path cannot select the run.
        stdout = iter(["ss-slot-boot: launching → /tmp/foreign/boot.log\n"])
        code = None
        # A test that exercises the post-exit settle installs this hook; any
        # other wait is a bug (e.g. a rollover must refuse without settling).
        on_wait = None
        def poll(self):
            return self.code
        def wait(self, timeout=None):
            if self.on_wait is None:
                raise AssertionError(f"unexpected relay wait (timeout={timeout})")
            return self.on_wait(timeout)
        def terminate(self):
            raise AssertionError("must not terminate a replacement relay")
    proc = Process()
    def publish():
        lease.write_text("".join(f"{key}={value}\n" for key, value in fields.items()))
    publish()
    (run / "boot.log").write_text("owned log\n")
    (run / "prefs").write_text("vncport 5903\n")
    (run / "launch").write_text("binary=owned\n")
    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path))
    monkeypatch.setattr(benchmark.time, "time", lambda: 100)
    monkeypatch.setattr(benchmark.subprocess, "Popen", lambda *a, **k: proc)
    monkeypatch.setattr(lifecycle, "_host_processes", lambda: processes)
    monkeypatch.setattr(lifecycle.HostExclusiveLease, "_pid_alive", lambda pid: pid in processes)
    return runner, proc, fields, processes, publish


def test_slot_runner_binds_without_launch_output_and_retains_owned_exit(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    assert runner.run_dir == benchmark.Path(fields["rundir"])
    assert runner.log_text() == "owned log\n"
    assert runner.vnc_port() == 5903
    assert runner.launch_metadata() == {"binary": "owned"}
    assert json.loads((runner.dump_dir / "slot-identity.json").read_text())["emu_pid"] == 103
    proc.code = 0
    processes.clear()
    assert runner.log_text() == "owned log\n"
    runner.copy_artifacts(runner.dump_dir)
    assert (runner.dump_dir / "boot.log").read_text() == "owned log\n"


@pytest.mark.parametrize("field,value", [
    ("start", "99"), ("label", "foreign"), ("emu_pid", "999"),
    ("binary", "/foreign/SheepShaver"), ("rundir", "/tmp/foreign"),
    ("wrapper_pid", "999"),
])
def test_slot_runner_refuses_unowned_lease_despite_console_path(owned_slot, field, value):
    runner, proc, fields, processes, publish = owned_slot
    fields[field] = value
    publish()
    proc.code = 1  # One discovery pass, no 25-second test wait.
    with pytest.raises(benchmark.LifecycleLeaseError):
        runner.start()
    assert runner.run_dir is None


@pytest.mark.parametrize("operation", ["log", "prefs", "launch", "shutdown", "copy", "client"])
def test_slot_runner_refuses_replacement_before_reads_and_actions(owned_slot, monkeypatch, operation):
    runner, proc, fields, processes, publish = owned_slot
    runner.start()
    fields["start"] = "101"
    publish()
    monkeypatch.setattr(benchmark.os, "kill", lambda *args: pytest.fail("signaled successor"))
    class Client:
        def key(self, key):
            pytest.fail("delivered input to successor")
    actions = {
        "log": runner.log_text, "prefs": runner.vnc_port,
        "launch": runner.launch_metadata, "shutdown": runner.request_shutdown,
        "copy": lambda: runner.copy_artifacts(runner.dump_dir),
        "client": lambda: runner.guarded_client(Client()).key("enter"),
    }
    with pytest.raises(benchmark.LifecycleLeaseError, match="rolled over"):
        actions[operation]()
    runner.terminate()  # Refuses to signal the relay too.


def test_slot_runner_shutdown_signals_only_bound_pid(owned_slot, monkeypatch):
    runner, proc, fields, processes, publish = owned_slot
    runner.start()
    calls = []
    monkeypatch.setattr(benchmark.os, "kill", lambda *args: calls.append(args))
    runner.request_shutdown()
    assert calls == [(103, benchmark.signal.SIGUSR1)]


def test_slot_runner_rechecks_lease_after_client_call(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    runner.start()
    class Client:
        def capture(self):
            fields["start"] = "101"
            publish()
            return "must not score"
    with pytest.raises(benchmark.LifecycleLeaseError, match="rolled over"):
        runner.guarded_client(Client()).capture()


def test_slot_runner_preserves_explicit_binary_override(owned_slot, monkeypatch, tmp_path):
    runner, proc, fields, processes, publish = owned_slot
    binary = tmp_path / "SDL2-SheepShaver"
    monkeypatch.setenv("NS_SLOT_BINARY", str(binary))
    fields["binary"] = str(binary)
    processes[103]["command"] = str(binary)
    publish()
    runner.start()
    assert runner.guard.expected_binary == binary
    assert runner.log_text() == "owned log\n"


def test_slot_runner_refuses_foreign_live_process_tree(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    processes[102]["ppid"] = 999
    proc.code = 1
    with pytest.raises(benchmark.LifecycleLeaseError, match="not a descendant"):
        runner.start()


# --- #1876: the guest/emulator exits before the relay and wrapper -----------
#
# ss-slot-boot.sh reaps its emulator, then spends a bounded teardown (crash
# report scan, host conditions, lease release) before printing SLOT=/EXIT= and
# exiting; `sheep boot` exits after it.  In that window the lease is half-live:
# wrapper present, emulator gone.  These tests pin the settle contract: a
# finished run is read against the ORIGINAL pinned identity once the relay has
# exited, and every identity refusal survives the wait.

def _slot_line(fields, code=70, timed_out=0):
    run = fields["rundir"]
    return (f"SLOT=3 RUNDIR={run} EXIT={code} TIMED_OUT={timed_out} "
            f"LOG={run}/boot.log DIAG={run}/jit_diag.log\n")


def _guest_exits_first(owned_slot):
    """Start live, then remove only the emulator: the #1876 half-live window."""
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    processes.pop(103)
    return runner, proc, fields, processes, publish


def _wrapper_finishes(runner, proc, fields, processes, *, code=70, timed_out=0):
    """What the wrapper's own teardown leaves behind when the relay exits."""
    def finish(_timeout):
        processes.pop(102, None)
        processes.pop(101, None)
        note = f"{code} (timed out)" if timed_out else str(code)
        lease = runner.guard.identity.lease_path
        lease.write_text(lease.read_text() + f"exit_status={note}\nend=200\n")
        runner._lines.append(_slot_line(fields, code, timed_out))
        proc.code = code
        return code
    return finish


def test_slot_runner_reads_finished_run_when_guest_exits_first(owned_slot):
    runner, proc, fields, processes, publish = _guest_exits_first(owned_slot)
    waits = []
    finish = _wrapper_finishes(runner, proc, fields, processes)
    proc.on_wait = lambda timeout: (waits.append(timeout), finish(timeout))[1]

    # Before #1876: relay alive => require_live => "names an exited wrapper or
    # emulator" and a traceback.  Now the read settles once, then succeeds.
    assert runner.log_text() == "owned log\n"
    assert waits == [runner.settle_timeout]
    assert runner.slot_outcome() == {
        "exit": 70, "timed_out": False, "relay_exit": 70, "lease_exit_status": "70",
    }
    # Later reads are non-live against the pinned identity; no second settle.
    runner.copy_artifacts(runner.dump_dir)
    assert waits == [runner.settle_timeout]


def test_slot_runner_report_log_records_timed_out_outcome(owned_slot):
    runner, proc, fields, processes, publish = _guest_exits_first(owned_slot)
    proc.on_wait = _wrapper_finishes(runner, proc, fields, processes,
                                     code=124, timed_out=1)
    result = {}
    assert runner.report_log(result) == "owned log\n"
    assert result == {"slot_outcome": {
        "exit": 124, "timed_out": True, "relay_exit": 124,
        "lease_exit_status": "124 (timed out)"}}


def test_slot_runner_refuses_when_wrapper_never_settles(owned_slot):
    runner, proc, fields, processes, publish = _guest_exits_first(owned_slot)
    def never(timeout):
        raise subprocess.TimeoutExpired("sheep", timeout)
    proc.on_wait = never
    with pytest.raises(benchmark.LifecycleLeaseError, match="did not exit within"):
        runner.log_text()
    # The report path turns the same refusal into a typed verdict, never a traceback.
    result = {"verdict": "FAIL"}
    assert runner.report_log(result) is None
    assert result["verdict"] == "INCONCLUSIVE"
    assert result["lease_refusal"].startswith(
        "lifecycle lease refusal during failure artifacts: slot wrapper did not exit within")
    assert "slot_outcome" not in result


def test_slot_runner_refuses_rollover_during_settle(owned_slot):
    runner, proc, fields, processes, publish = _guest_exits_first(owned_slot)
    def successor_generation(_timeout):
        processes.pop(102)
        processes.pop(101)
        fields["start"] = "101"   # same label/rundir, different generation
        publish()
        proc.code = 70
        return 70
    proc.on_wait = successor_generation
    with pytest.raises(benchmark.LifecycleLeaseError, match="rolled over"):
        runner.log_text()


def test_slot_runner_never_reads_successor_files_after_settle(owned_slot, monkeypatch):
    runner, proc, fields, processes, publish = _guest_exits_first(owned_slot)
    ours = benchmark.Path(fields["rundir"])
    successor = ours.parent / "successor"
    successor.mkdir()
    (successor / "boot.log").write_text("successor log\n")
    def successor_claims_slot(_timeout):
        processes.clear()
        processes.update({
            201: {"ppid": 1, "command": "sheep"},
            202: {"ppid": 201, "command": "slot-wrapper"},
            203: {"ppid": 202, "command": str(benchmark.EMULATOR)},
        })
        fields.update(wrapper_pid="202", emu_pid="203", start="150",
                      rundir=str(successor))
        publish()
        runner._lines.append(_slot_line(fields, 0))
        proc.code = 70
        return 70
    proc.on_wait = successor_claims_slot
    opened = []
    real_read_text = benchmark.Path.read_text
    def spy(self, *args, **kwargs):
        opened.append(self)
        return real_read_text(self, *args, **kwargs)
    monkeypatch.setattr(benchmark.Path, "read_text", spy)

    result = {"verdict": "FAIL"}
    assert runner.report_log(result) is None
    assert result["verdict"] == "INCONCLUSIVE"
    assert "slot_outcome" not in result
    assert not [path for path in opened if successor in (path, *path.parents)]
    # The successor's SLOT= line names a different rundir, and the lease
    # itself refuses first, so it can never become this run's outcome.
    with pytest.raises(benchmark.LifecycleLeaseError):
        runner.slot_outcome()


def test_slot_runner_half_live_after_relay_exit_is_still_refused(owned_slot):
    # Guard preservation: once the relay has exited there is nothing left to
    # settle, and a present wrapper beside an absent emulator remains a
    # possible PID-reuse/rollover race.  No wait may be attempted.
    runner, proc, fields, processes, publish = _guest_exits_first(owned_slot)
    proc.code = 0
    with pytest.raises(benchmark.LifecycleLeaseError, match="exited wrapper or emulator"):
        runner.log_text()
    result = {"verdict": "FAIL"}
    assert runner.report_log(result) is None
    assert result["verdict"] == "INCONCLUSIVE"


def test_slot_runner_live_rollover_refuses_without_settling(owned_slot):
    # Negative control for the settle trigger: only "our own processes
    # exited" waits.  A rollover while everything is live refuses at once
    # (the fixture's relay fails the test if it is waited on).
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    fields["start"] = "101"
    publish()
    result = {"verdict": "FAIL"}
    assert runner.report_log(result) is None
    assert "rolled over" in result["lease_refusal"]


def test_slot_outcome_is_unmeasured_until_relay_exits_or_for_foreign_line(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    runner._lines.append(_slot_line(fields))
    assert runner.slot_outcome() is None          # relay still running
    processes.clear()
    proc.code = 70
    runner._lines[:] = [_slot_line(dict(fields, rundir="/tmp/ss-slots/slot3/runs/other"))]
    assert runner.slot_outcome() is None          # names another run


def test_slot_outcome_refuses_disagreement_with_lease(owned_slot):
    runner, proc, fields, processes, publish = _guest_exits_first(owned_slot)
    proc.on_wait = _wrapper_finishes(runner, proc, fields, processes, code=70)
    runner.log_text()
    runner._lines.append(_slot_line(fields, code=0))
    with pytest.raises(benchmark.LifecycleLeaseError, match="disagrees"):
        runner.slot_outcome()


def test_settle_bound_follows_wrapper_crash_report_wait():
    margin = benchmark.SLOT_TEARDOWN_MARGIN_S
    assert benchmark.slot_teardown_settle_s({}) == 10 + margin
    assert benchmark.slot_teardown_settle_s({"NS_SLOT_CRASH_REPORT_WAIT": ""}) == 10 + margin
    assert benchmark.slot_teardown_settle_s({"NS_SLOT_CRASH_REPORT_WAIT": "30"}) == 30 + margin
    # ss-slot-boot.sh falls back to 10 for a non-integer value, so must we.
    assert benchmark.slot_teardown_settle_s({"NS_SLOT_CRASH_REPORT_WAIT": "5s"}) == 10 + margin


# --- #1876 follow-up: the unreaped (zombie) emulator window --------------
#
# Measured on the #1877 live arm A: between the emulator's exit and the
# wrapper's wait(), `ps` still lists the emulator PID with state Z and command
# `<defunct>`.  That must classify as "exited" (settle, then re-validate),
# never as a binary mismatch, and never as live.

def _zombie_emulator(processes):
    processes[103] = {"ppid": 102, "command": "<defunct>", "stat": "Z"}


def test_slot_runner_settles_through_zombie_emulator_window(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    _zombie_emulator(processes)
    waits = []
    finish = _wrapper_finishes(runner, proc, fields, processes)
    def reap_then_finish(timeout):
        processes.pop(103, None)
        waits.append(timeout)
        return finish(timeout)
    proc.on_wait = reap_then_finish
    # Before: "slot lease emulator command differs from the expected binary",
    # with no settle -- the misleading arm-A error string.
    assert runner.log_text() == "owned log\n"
    assert waits == [runner.settle_timeout]
    result = {"verdict": "FAIL"}
    assert runner.report_log(result) == "owned log\n"
    assert result["slot_outcome"]["exit"] == 70


def test_zombie_emulator_is_never_live(owned_slot, monkeypatch):
    # Even with the expected binary still in the command column, a Z state
    # must refuse a live action: kill -0 succeeds on a zombie, so liveness
    # cannot rest on _pid_alive alone.
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    processes[103]["stat"] = "Z"
    monkeypatch.setattr(benchmark.os, "kill", lambda *args: pytest.fail("signaled a zombie"))
    with pytest.raises(lifecycle.LifecycleLeaseExited):
        runner.request_shutdown()
    with pytest.raises(lifecycle.LifecycleLeaseExited):
        runner.action(lambda: pytest.fail("acted on a zombie"))


def test_mac_exiting_emulator_settles_instead_of_foreign_binary_refusal(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    # Harmless macOS child reproduction saw transient ?E/(sleep) before the
    # process vanished. The original campaign's exact ps row is unmeasured.
    processes[103].update(stat="?E", command="(sleep)")
    waits = []
    finish = _wrapper_finishes(runner, proc, fields, processes)

    def reap_then_finish(timeout):
        processes.pop(103, None)
        waits.append(timeout)
        return finish(timeout)

    proc.on_wait = reap_then_finish
    assert runner.log_text() == "owned log\n"
    assert waits == [runner.settle_timeout]
    result = {"verdict": "FAIL"}
    assert runner.report_log(result) == "owned log\n"
    assert result["slot_outcome"]["exit"] == 70


def test_mac_exiting_emulator_never_licenses_live_action(owned_slot, monkeypatch):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    processes[103].update(stat="?E", command="(sleep)")
    monkeypatch.setattr(benchmark.os, "kill", lambda *args: pytest.fail("signaled exiting process"))
    with pytest.raises(lifecycle.LifecycleLeaseExited):
        runner.request_shutdown()
    with pytest.raises(lifecycle.LifecycleLeaseExited):
        runner.action(lambda: pytest.fail("acted on exiting process"))


def test_live_foreign_binary_is_still_a_mismatch_without_settle(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    processes[103].update(command="/foreign/SheepShaver", stat="S")
    # The fixture relay fails the test if this path waits.
    with pytest.raises(benchmark.LifecycleLeaseError,
                       match="command differs from the expected binary"):
        runner.log_text()


def test_zombie_wrapper_beside_live_emulator_is_refused(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    proc.code = 0  # nothing left to settle
    processes[102]["stat"] = "Z"
    with pytest.raises(lifecycle.LifecycleLeaseExited):
        runner.log_text()


def test_exiting_wrapper_beside_live_emulator_is_refused(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    proc.code = 0
    processes[102].update(stat="?E", command="(sh)")
    with pytest.raises(lifecycle.LifecycleLeaseExited):
        runner.log_text()


# --- #1879: a guest exit first noticed by a live ACTION ------------------
#
# Actions never settle or retry (#1877): they refuse with LifecycleLeaseExited
# the moment our pinned emulator is gone.  These tests pin how a runner
# CLASSIFIES that refusal afterwards: only LifecycleLeaseExited on our own
# pinned identity, re-validated non-live after the relay settles, and carrying
# the wrapper's own EXIT=/TIMED_OUT= for this rundir, becomes a guest FAIL.
# Everything else -- rollover, a foreign binary, a successor, an unsettled
# wrapper, a missing outcome -- stays FATAL-HARNESS (#1861).

def _successor_claims_slot(runner, proc, fields, processes, publish):
    """During the settle, a successor run takes the slot and lease."""
    ours = benchmark.Path(fields["rundir"])
    successor = ours.parent / "successor"
    successor.mkdir(exist_ok=True)
    (successor / "boot.log").write_text("successor log\n")
    def claim(_timeout):
        processes.clear()
        processes.update({
            201: {"ppid": 1, "command": "sheep"},
            202: {"ppid": 201, "command": "slot-wrapper"},
            203: {"ppid": 202, "command": str(benchmark.EMULATOR)},
        })
        fields.update(wrapper_pid="202", emu_pid="203", start="150",
                      rundir=str(successor))
        publish()
        runner._lines.append(_slot_line(fields, 0))
        proc.code = 70
        return 70
    return successor, claim


def action_exit_scenario(owned_slot, scenario, monkeypatch=None):
    """Return ``(trigger, state)``; call ``trigger`` INSIDE a live action.

    Shared with the workload and audio runner tests so the three runners are
    held to one classification contract.  ``state["successor"]`` is the
    successor run dir for that scenario; with ``monkeypatch``,
    ``state["opened"]`` lists every Path.read_text target, so a test can prove
    no successor file was read.
    """
    runner, proc, fields, processes, publish = owned_slot
    state = {"opened": [], "successor": None}
    if monkeypatch is not None:
        real_read_text = benchmark.Path.read_text
        def spy(self, *args, **kwargs):
            state["opened"].append(self)
            return real_read_text(self, *args, **kwargs)
        monkeypatch.setattr(benchmark.Path, "read_text", spy)
    def trigger():
        if scenario == "guest_exit":
            processes.pop(103)
            proc.on_wait = _wrapper_finishes(runner, proc, fields, processes)
        elif scenario == "guest_timeout":
            processes.pop(103)
            proc.on_wait = _wrapper_finishes(runner, proc, fields, processes,
                                             code=124, timed_out=1)
        elif scenario == "rollover":
            fields["start"] = "101"
            publish()
        elif scenario == "foreign_binary":
            processes[103].update(command="/foreign/SheepShaver")
        elif scenario == "successor":
            processes.pop(103)
            successor, claim = _successor_claims_slot(runner, proc, fields, processes, publish)
            state["successor"] = successor
            proc.on_wait = claim
        else:
            raise AssertionError(scenario)
    return trigger, state


def _started(owned_slot):
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    runner.start()
    return owned_slot


def _refused_action(owned_slot, scenario, monkeypatch=None):
    runner = owned_slot[0]
    trigger, state = action_exit_scenario(owned_slot, scenario, monkeypatch)
    with pytest.raises(benchmark.LifecycleLeaseError) as refused:
        runner.action(trigger)
    return refused.value, state


def test_guest_exit_seen_by_action_classifies_as_fail_with_slot_outcome(owned_slot):
    runner = _started(owned_slot)[0]
    exc, _ = _refused_action(owned_slot, "guest_exit")
    # The action itself still refuses, and refuses as "exited", without waiting.
    assert isinstance(exc, lifecycle.LifecycleLeaseExited)
    record = benchmark.classify_lease_refusal(runner, exc)
    assert record == {
        "verdict": "FAIL",
        "reason": f"guest exited during the run: {exc}",
        "slot_outcome": {"exit": 70, "timed_out": False, "relay_exit": 70,
                         "lease_exit_status": "70"},
    }


def test_guest_timeout_seen_by_action_carries_timed_out(owned_slot):
    runner = _started(owned_slot)[0]
    exc, _ = _refused_action(owned_slot, "guest_timeout")
    record = benchmark.classify_lease_refusal(runner, exc)
    assert record["verdict"] == "FAIL"
    assert record["slot_outcome"]["exit"] == 124
    assert record["slot_outcome"]["timed_out"] is True


@pytest.mark.parametrize("scenario,match", [
    ("rollover", "rolled over"),
    ("foreign_binary", "command differs from the expected binary"),
])
def test_identity_loss_during_action_stays_fatal_harness_without_settle(
        owned_slot, scenario, match):
    # The fixture relay fails the test if anything waits on it: identity loss
    # is never settled, and never becomes a guest outcome.
    runner = _started(owned_slot)[0]
    exc, _ = _refused_action(owned_slot, scenario)
    assert not isinstance(exc, lifecycle.LifecycleLeaseExited)
    assert match in str(exc)
    assert benchmark.classify_lease_refusal(runner, exc) == {
        "verdict": "FATAL-HARNESS", "reason": str(exc)}


def test_successor_during_settle_stays_fatal_and_is_never_read(owned_slot, monkeypatch):
    runner = _started(owned_slot)[0]
    exc, state = _refused_action(owned_slot, "successor", monkeypatch)
    assert isinstance(exc, lifecycle.LifecycleLeaseExited)
    record = benchmark.classify_lease_refusal(runner, exc)
    assert record["verdict"] == "FATAL-HARNESS"
    assert record["reason"] == str(exc)
    assert "slot_outcome" not in record
    assert record["guest_exit_refusal"]
    successor = state["successor"]
    assert not [path for path in state["opened"] if successor in (path, *path.parents)]


def test_unsettled_wrapper_after_action_exit_stays_fatal(owned_slot):
    runner, proc, fields, processes, publish = _started(owned_slot)
    exc, _ = _refused_action(owned_slot, "guest_exit")
    def never(timeout):
        raise subprocess.TimeoutExpired("sheep", timeout)
    proc.on_wait = never
    record = benchmark.classify_lease_refusal(runner, exc)
    assert record["verdict"] == "FATAL-HARNESS"
    assert "did not exit within" in record["guest_exit_refusal"]


def test_action_exit_without_an_owned_slot_line_stays_fatal(owned_slot):
    # Relay and pair both exited, but the wrapper printed no SLOT= line for
    # this rundir (e.g. it was interrupted): the outcome is unmeasured, so it
    # is not scored as a guest FAIL.
    runner, proc, fields, processes, publish = _started(owned_slot)
    exc, _ = _refused_action(owned_slot, "guest_exit")
    finish = proc.on_wait
    def finish_without_line(timeout):
        code = finish(timeout)
        runner._lines.clear()
        return code
    proc.on_wait = finish_without_line
    record = benchmark.classify_lease_refusal(runner, exc)
    assert record["verdict"] == "FATAL-HARNESS"
    assert "no slot EXIT= line" in record["guest_exit_refusal"]


def test_half_live_after_relay_exit_is_not_a_guest_outcome(owned_slot):
    # The relay has gone but a wrapper remains beside an absent emulator:
    # nothing is left to settle, and a half-live pair stays refused.
    runner, proc, fields, processes, publish = _started(owned_slot)
    processes.pop(103)
    proc.code = 0
    with pytest.raises(lifecycle.LifecycleLeaseExited) as refused:
        runner.action(lambda: pytest.fail("acted on an exited run"))
    record = benchmark.classify_lease_refusal(runner, refused.value)
    assert record["verdict"] == "FATAL-HARNESS"
    assert "exited wrapper or emulator" in record["guest_exit_refusal"]


def test_classify_without_runner_is_fatal():
    exc = lifecycle.LifecycleLeaseExited("slot lease names an exited wrapper or emulator")
    record = benchmark.classify_lease_refusal(None, exc)
    assert record["verdict"] == "FATAL-HARNESS"
    assert record["reason"] == str(exc)


@pytest.fixture
def benchmark_run(owned_slot, monkeypatch, tmp_path):
    """Drive the real benchmark _single_run up to its first live VNC action."""
    runner, proc, fields, processes, publish = owned_slot
    proc.stdout = iter([])
    monkeypatch.setattr(benchmark, "HERE", tmp_path / "here")
    def private_work(**kwargs):
        (tmp_path / "work").mkdir()
        return str(tmp_path / "work")
    monkeypatch.setattr(benchmark, "tempfile", SimpleNamespace(
        mkdtemp=private_work, TemporaryDirectory=benchmark.tempfile.TemporaryDirectory))
    monkeypatch.setattr(benchmark, "build_media",
                        lambda media: (tmp_path / "boot.dsk", tmp_path / "bench.dsk"))
    monkeypatch.setattr(benchmark.bench_export, "seed_text_file", lambda *a, **k: True)
    stub_runner_constructor(monkeypatch, benchmark, lambda *a, **k: runner)
    monkeypatch.setattr(benchmark.drive, "_await_ready", lambda *a, **k: True)
    monkeypatch.setattr(benchmark.drive, "reactor_shutdown", lambda: None)
    monkeypatch.setattr(benchmark, "wait_for_port", lambda *a, **k: True)
    def artifacts():
        (found,) = (tmp_path / "here" / "artifacts").iterdir()
        return found
    return SimpleNamespace(runner=runner, proc=proc, artifacts=artifacts)


@pytest.mark.parametrize("scenario,code,verdict", [
    ("guest_exit", 1, "FAIL"),
    ("rollover", 4, "FATAL-HARNESS"),
    ("foreign_binary", 4, "FATAL-HARNESS"),
    ("successor", 4, "FATAL-HARNESS"),
])
@pytest.mark.parametrize("fail_receipt", [False, True])
def test_benchmark_runner_classifies_action_refusal(
        benchmark_run, owned_slot, monkeypatch, capsys, scenario, code, verdict, fail_receipt):
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "vnc")
    monkeypatch.setattr(benchmark_run.runner, "console_transport", "vnc")
    trigger, state = action_exit_scenario(owned_slot, scenario, monkeypatch)
    connects = []
    def vnc(port):
        connects.append(port)
        trigger()
        return SimpleNamespace(close=lambda: None)
    monkeypatch.setattr(benchmark, "Vnc", vnc)
    if fail_receipt:
        original_write = Path.write_text
        short_writes = []

        def partial_write(path, data, *args, **kwargs):
            if path.name in ("guest-exit.json", "refusal.json"):
                short_writes.append(original_write(path, data[:7], *args, **kwargs))
                raise OSError(errno.ENOSPC, "benchmark receipt disk full", str(path))
            return original_write(path, data, *args, **kwargs)

        monkeypatch.setattr(Path, "write_text", partial_write)
    assert benchmark._single_run() == code
    # One connect, never retried; nothing further was sent to the run.
    assert connects == [5903]
    logs = capsys.readouterr()
    out = logs.out
    artifacts = benchmark_run.artifacts()
    if fail_receipt:
        assert short_writes == [7]
        assert f"{verdict}: " in out
        assert "benchmark receipt disk full" in logs.err
        assert not (artifacts / "guest-exit.json").exists()
        assert not (artifacts / "refusal.json").exists()
    elif verdict == "FAIL":
        record = json.loads((artifacts / "guest-exit.json").read_text())
        assert record["verdict"] == "FAIL"
        assert record["slot_outcome"]["exit"] == 70
        assert "(slot EXIT=70 TIMED_OUT=0)" in out
        assert not (artifacts / "refusal.json").exists()
        assert "FATAL-HARNESS" not in out
    else:
        assert json.loads((artifacts / "refusal.json").read_text())["verdict"] == verdict
        assert not (artifacts / "guest-exit.json").exists()
        assert "FATAL-HARNESS:" in out
    if state["successor"] is not None:
        assert not [p for p in state["opened"] if state["successor"] in (p, *p.parents)]


def test_benchmark_runner_returns_one_for_non_lease_failure(benchmark_run, monkeypatch, capsys):
    def no_ready(*_args):
        benchmark_run.proc.code = 0
        return False

    monkeypatch.setattr(benchmark.drive, "_await_ready", no_ready)

    assert benchmark._single_run() == 1
    assert "FAIL: NewWorld boot did not reach settled Finder" in capsys.readouterr().out
    assert not (benchmark_run.artifacts() / "guest-exit.json").exists()


def test_slot_runner_native_inputs_reach_argv_env_and_pass_fds(tmp_path, monkeypatch, published_lease):
    from sse2e import native_nvram
    seen: dict = {}

    class FakeProcess:
        pid = 101
        stdout = iter(["ss-slot-boot: launching (timeout=360s label=test) "
                       "→ /tmp/ss-slots/slot3/runs/test/boot.log\n"])

        @staticmethod
        def poll():
            return None

    def fake_popen(command, **kwargs):
        seen.update(command=list(command), pass_fds=kwargs.get("pass_fds"))
        return FakeProcess()

    monkeypatch.setattr(benchmark.subprocess, "Popen", fake_popen)
    native = native_nvram.LaunchInputs("on", ["NS_NVRAM_NATIVE_WIRE=1", "NS_NEWWORLD_RESTART=0"],
                                       ["--nvram-id", "a" * 32, "--nvram-transition-fd", "77"], (77,))
    benchmark.SlotRunner(tmp_path / "system.dsk", tmp_path / "ui", 3,
                         emulator_args=("--mousebus", "adb"), native=native).start()
    command = seen["command"]
    first = command.index("--")
    assert "NS_NVRAM_NATIVE_WIRE=1" in command[:first] and "NS_NEWWORLD_RESTART=0" in command[:first]
    assert command[-6:] == ["--mousebus", "adb", "--nvram-id", "a" * 32, "--nvram-transition-fd", "77"]
    assert seen["pass_fds"] == (77,)
    seen.clear()
    benchmark.SlotRunner(tmp_path / "system.dsk", tmp_path / "ui2", 3).start()
    assert seen["pass_fds"] == () and not any("NVRAM" in token for token in seen["command"])


def test_lease_binary_matches_handles_spaces_in_binary_path(tmp_path):
    binary = tmp_path / "Application Support" / "checkout" / "SheepShaver"
    binary.parent.mkdir(parents=True)
    binary.write_text("#!/bin/sh\n")
    resolved = binary.resolve()
    assert lifecycle._lease_binary_matches({"command": str(binary)}, binary)
    assert lifecycle._lease_binary_matches({"command": str(resolved)}, binary)
    assert lifecycle._lease_binary_matches({"command": f"{resolved} --config /tmp/p"}, binary)
    assert lifecycle._lease_binary_matches({"command": f"{resolved} --mousebus adb"}, binary)
    assert lifecycle._lease_binary_matches({"command": f"{resolved}\t--config /tmp/p"}, binary)
    assert not lifecycle._lease_binary_matches({"command": f"{resolved}2 --config /tmp/p"}, binary)
    assert not lifecycle._lease_binary_matches({"command": "/bin/sleep 60"}, binary)


def test_slot_runner_pins_hybrid_vm_only_on_measured_launches(tmp_path, monkeypatch, published_lease):
    """#3451: A/B, A/A, quiet-timing and measured=True launches pin NS_M18_GUEST_VM_OFF=1;
    functional launches, declared VM arms and VM-declaring profiles are left alone."""
    commands: list[list[str]] = []

    class FakeProcess:
        pid = 101

        def __init__(self):
            self.stdout = iter([
                "ss-slot-boot: launching (timeout=360s label=test) "
                "→ /tmp/ss-slots/slot3/runs/test/boot.log\n",
            ])

        @staticmethod
        def poll():
            return None

    monkeypatch.setattr(
        benchmark.subprocess, "Popen",
        lambda command, **_kwargs: (commands.append(command), FakeProcess())[1])
    pin = "NS_M18_GUEST_VM_OFF=1"

    def launch(**kwargs):
        benchmark.SlotRunner(tmp_path / "d.dsk", tmp_path / "ui", 3, **kwargs).start()
        return commands[-1]

    assert pin not in launch()                                   # functional: default policy
    assert launch(measured=True).count(pin) == 1                 # benchmark / workload
    assert pin not in launch(measured=True, extra_env={"NS_M18_GUEST_VM_OFF": "0"})
    assert pin not in launch(measured=True, profile="heavy-finder-v0227-vmon")
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_JIT_EXAMPLE")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "1")
    assert launch().count(pin) == 1                              # an A/B arm
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_M18_GUEST_VM_OFF")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "0")
    assert pin not in launch()                                   # the A/B gate is VM itself
    monkeypatch.delenv("NS_E2E_TREATMENT_ENV")
    monkeypatch.delenv("NS_E2E_TREATMENT_VALUE")
    monkeypatch.setenv(benchmark.REQUIRE_HEARTBEAT_QUIET_ENV, "1")
    assert launch().count(pin) == 1                              # timing child


def _slot_command(tmp_path, monkeypatch, **runner_kwargs):
    captured: list[str] = []

    class FakeProcess:
        pid = 101
        stdout = iter([
            "ss-slot-boot: launching (timeout=360s label=test) "
            "\u2192 /tmp/ss-slots/slot3/runs/test/boot.log\n",
        ])

        @staticmethod
        def poll():
            return None

    monkeypatch.setattr(benchmark.subprocess, "Popen",
                        lambda command, **_kw: captured.extend(command) or FakeProcess())
    benchmark.SlotRunner(tmp_path / "system.dsk", tmp_path / "ui", 3, **runner_kwargs).start()
    return captured[:captured.index("--")]


def test_slot_runner_consumes_the_hide_request_before_the_child(tmp_path, monkeypatch,
                                                                published_lease):
    # #3672 (PK-14 parity): the request becomes the guest overlay; the emulator child's
    # environment no longer carries the consumed host request.
    envs: list[dict[str, str]] = []

    class FakeProcess:
        pid = 101
        stdout = iter([
            "ss-slot-boot: launching (timeout=360s label=test) "
            "\u2192 /tmp/ss-slots/slot3/runs/test/boot.log\n",
        ])

        @staticmethod
        def poll():
            return None

    def popen(command, **kwargs):
        envs.append(kwargs["env"])
        assert "NS_SDL_HIDE_WINDOW=1" in command
        return FakeProcess()

    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    monkeypatch.setattr(benchmark.subprocess, "Popen", popen)
    benchmark.SlotRunner(tmp_path / "system.dsk", tmp_path / "ui", 3).start()
    assert envs and "NS_E2E_HIDE_WINDOW" not in envs[0]


def test_slot_runner_hides_the_window_only_on_opt_in(tmp_path, monkeypatch, published_lease):
    # #3656: default unchanged; the opt-in adds only the window flag, never the
    # console variable that would also change the VNC modifier profile.
    monkeypatch.delenv("NS_E2E_HIDE_WINDOW", raising=False)
    default = _slot_command(tmp_path, monkeypatch)
    assert not any("NS_SDL_HIDE_WINDOW" in arg for arg in default)
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    hidden = _slot_command(tmp_path, monkeypatch)
    assert ["--env", "NS_SDL_HIDE_WINDOW=1"] == hidden[hidden.index("NS_SDL_HIDE_WINDOW=1") - 1:][:2]
    assert hidden.count("NS_SDL_HIDE_WINDOW=1") == 1
    assert not any(arg.startswith(("NS_SILICONSHEEP_CONSOLE", "NS_SILICONSHEEP_SHOW_SDL"))
                   for arg in hidden)
    # A caller that already set the guest flag keeps a single owner.
    owned = _slot_command(tmp_path, monkeypatch, extra_env={"NS_SDL_HIDE_WINDOW": "1"})
    assert owned.count("NS_SDL_HIDE_WINDOW=1") == 1


@pytest.mark.parametrize("value", ["0", "yes", "1 "])
def test_slot_runner_refuses_a_malformed_hide_request(tmp_path, monkeypatch, published_lease, value):
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", value)
    with pytest.raises(RuntimeError, match="NS_E2E_HIDE_WINDOW must be 1 or unset"):
        _slot_command(tmp_path, monkeypatch)


def test_slot_runner_refuses_hide_on_measured_or_conflicting_launch(tmp_path, monkeypatch,
                                                                     published_lease):
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    with pytest.raises(RuntimeError, match="not allowed on a measured launch"):
        _slot_command(tmp_path, monkeypatch, measured=True)
    with pytest.raises(RuntimeError, match="conflicts with caller NS_SDL_HIDE_WINDOW=0"):
        _slot_command(tmp_path, monkeypatch, extra_env={"NS_SDL_HIDE_WINDOW": "0"})


def test_lifecycle_lease_exiting_parenthesized_comm_is_exited_not_foreign(tmp_path):
    binary = tmp_path / "SheepShaver"
    binary.write_text("#!/bin/sh\n")
    resolved = binary.resolve()
    lease_path = tmp_path / "slots" / "slot3" / "lease"
    run_dir = lease_path.parent / "runs" / "run-1"
    run_dir.mkdir(parents=True)
    lease_path.write_text(
        "\n".join([
            f"rundir={run_dir}",
            "wrapper_pid=102",
            "emu_pid=103",
            "start=100",
            "label=test-label",
            f"binary={resolved}",
        ]) + "\n",
        encoding="utf-8",
    )
    processes = {
        101: {"ppid": 1, "stat": "S", "command": "python3"},
        102: {"ppid": 101, "stat": "S", "command": "ss-slot-wrapper"},
        103: {"ppid": 102, "stat": "S", "command": "(SheepShaver)"},
    }
    with pytest.raises(lifecycle.LifecycleLeaseExited):
        lifecycle.lifecycle_lease_identity(
            lease_path,
            invocation_pid=101,
            invocation_start=100,
            expected_binary=binary,
            expected_label="test-label",
            processes=processes,
            require_live=False,
        )
    # Foreign binary must still raise plain LifecycleLeaseError (never LifecycleLeaseExited).
    processes[103]["command"] = "/foreign/SheepShaver"
    with pytest.raises(lifecycle.LifecycleLeaseError, match="differs from the expected binary") as exc_info:
        lifecycle.lifecycle_lease_identity(
            lease_path,
            invocation_pid=101,
            invocation_start=100,
            expected_binary=binary,
            expected_label="test-label",
            processes=processes,
            require_live=False,
        )
    assert not isinstance(exc_info.value, lifecycle.LifecycleLeaseExited)
    processes[103]["command"] = "(OtherBinary)"
    with pytest.raises(lifecycle.LifecycleLeaseError, match="differs from the expected binary") as other_exc:
        lifecycle.lifecycle_lease_identity(
            lease_path,
            invocation_pid=101,
            invocation_start=100,
            expected_binary=binary,
            expected_label="test-label",
            processes=processes,
            require_live=False,
        )
    assert not isinstance(other_exc.value, lifecycle.LifecycleLeaseExited)
