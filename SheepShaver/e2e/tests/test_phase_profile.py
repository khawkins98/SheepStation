import subprocess
import signal
from pathlib import Path

import pytest

from sse2e import phase_profile


class FakeClient:
    def __init__(self, replies):
        self.replies = iter(replies)
        self.calls = []

    def invoke_get_string(self, method):
        self.calls.append(("get", method))
        return next(self.replies)

    def invoke_int32(self, method, value):
        self.calls.append(("int", method, value))


def test_parse_stats_preserves_profile_and_cache_generation():
    got = phase_profile.parse_stats(
        "blocks=42 cache=10/20K profile_state=frozen profile_requested_epoch=7 "
        "profile_applied_epoch=7 cache_generation=2")
    assert got["profile_state"] == "frozen"
    assert got["profile_applied_epoch"] == "7"
    assert got["cache_generation"] == "2"


def test_request_waits_for_cpu_thread_epoch(monkeypatch):
    monkeypatch.setattr(phase_profile.time, "sleep", lambda _seconds: None)
    client = FakeClient([
        "profile_state=idle profile_requested_epoch=2 profile_applied_epoch=2",
        "profile_state=idle profile_requested_epoch=3 profile_applied_epoch=2",
        "profile_state=active profile_requested_epoch=3 profile_applied_epoch=3",
    ])
    got = phase_profile.request_and_wait(
        client, phase_profile.PROFILE_START, "active", timeout=1.0)
    assert got["profile_applied_epoch"] == "3"
    assert ("int", phase_profile.METHOD_PROFILE_PHASE, phase_profile.PROFILE_START) in client.calls


def test_request_can_nudge_an_idle_cpu_while_waiting(monkeypatch):
    monkeypatch.setattr(phase_profile.time, "sleep", lambda _seconds: None)
    client = FakeClient([
        "profile_state=frozen profile_requested_epoch=1 profile_applied_epoch=1",
        "profile_state=frozen profile_requested_epoch=2 profile_applied_epoch=1",
        "profile_state=active profile_requested_epoch=2 profile_applied_epoch=2",
    ])
    nudges = []
    phase_profile.request_and_wait(
        client, phase_profile.PROFILE_START, "active", timeout=1.0,
        on_wait=lambda: nudges.append(True))
    assert nudges


def test_request_times_out_without_applied_ack(monkeypatch):
    values = iter((0.0, 0.1, 2.0))
    monkeypatch.setattr(phase_profile.time, "monotonic", lambda: next(values))
    client = FakeClient([
        "profile_state=idle profile_requested_epoch=1 profile_applied_epoch=1",
        "profile_state=idle profile_requested_epoch=2 profile_applied_epoch=1",
    ])
    with pytest.raises(phase_profile.RpcError, match="not applied"):
        phase_profile.request_and_wait(client, phase_profile.PROFILE_START, "active", timeout=1.0)


def test_validate_emulator_pid_rejects_wrong_process(monkeypatch, tmp_path):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    monkeypatch.setattr(phase_profile.os, "kill", lambda _pid, _sig: None)
    monkeypatch.setattr(
        phase_profile.subprocess, "run",
        lambda *_args, **_kwargs: subprocess.CompletedProcess([], 0, "/other/program\n", ""))
    with pytest.raises(RuntimeError, match="does not match"):
        phase_profile.validate_emulator_pid(123, binary)


def test_validate_emulator_pid_resolves_dotdot_spelling(monkeypatch, tmp_path):
    tools = tmp_path / "tools"
    tools.mkdir()
    binary = tmp_path / "src" / "Unix" / "SheepShaver"
    binary.parent.mkdir(parents=True)
    binary.write_bytes(b"binary")
    command = f"{tools}/../src/Unix/SheepShaver --config /tmp/prefs\n"
    monkeypatch.setattr(phase_profile.os, "kill", lambda _pid, _sig: None)
    monkeypatch.setattr(
        phase_profile.subprocess, "run",
        lambda *_args, **_kwargs: subprocess.CompletedProcess([], 0, command, ""))
    assert phase_profile.validate_emulator_pid(123, binary).strip() == command.strip()


def test_host_sample_missing_fails_closed(monkeypatch, tmp_path):
    monkeypatch.setattr(Path, "is_file", lambda _self: False)
    with pytest.raises(RuntimeError, match="unavailable"):
        phase_profile.HostSample.start(123, 5, tmp_path / "sample.txt")


def test_host_sample_stops_cleanly_at_semantic_boundary(tmp_path):
    class Process:
        returncode = 0

        def __init__(self):
            self.sent = []

        def poll(self):
            return None

        def send_signal(self, value):
            self.sent.append(value)

    class Collector:
        def join(self, timeout=None):
            pass

        def is_alive(self):
            return False

    output = tmp_path / "sample.txt"
    output.write_text("sample report\n")
    process = Process()
    sample = phase_profile.HostSample(
        process=process, command=["sample"], started_monotonic=1.0,
        output=output, collector=Collector())
    sample.stop_at_boundary()
    assert process.sent == [signal.SIGINT]


def test_host_sample_boundary_request_is_nonblocking_and_idempotent(tmp_path):
    class Process:
        returncode = None

        def __init__(self):
            self.sent = []

        def poll(self):
            return None

        def send_signal(self, value):
            self.sent.append(value)

    process = Process()
    sample = phase_profile.HostSample(
        process=process, command=["sample"], started_monotonic=1.0,
        output=tmp_path / "sample.txt")
    sample.request_boundary_stop()
    sample.request_boundary_stop()
    assert process.sent == [signal.SIGINT]
