"""Fail-closed control helpers for a scored, phase-local JIT profile."""
from __future__ import annotations

import os
import re
import shlex
import signal
import subprocess
import threading
import time
from dataclasses import dataclass
from pathlib import Path

from .rpc import (
    METHOD_GET_PHASE_PROFILE,
    METHOD_GET_STATS,
    METHOD_PROFILE_PHASE,
    RpcClient,
    RpcError,
)


PROFILE_START = 1
PROFILE_STOP = 2
_FIELD = re.compile(r"(?P<key>[A-Za-z_][A-Za-z0-9_]*)=(?P<value>[^ ]+)")


def parse_stats(text: str) -> dict[str, str]:
    return {match.group("key"): match.group("value") for match in _FIELD.finditer(text)}


def request_and_wait(client: RpcClient, action: int, state: str,
                     timeout: float = 5.0, on_wait=None) -> dict[str, str]:
    """Queue a phase action and wait until the CPU thread publishes its epoch."""
    before = parse_stats(client.invoke_get_string(METHOD_GET_STATS))
    prior = int(before.get("profile_applied_epoch", "0"))
    client.invoke_int32(METHOD_PROFILE_PHASE, action)
    if on_wait is not None:
        on_wait()
    deadline = time.monotonic() + timeout
    last: dict[str, str] = before
    while time.monotonic() < deadline:
        last = parse_stats(client.invoke_get_string(METHOD_GET_STATS))
        requested = int(last.get("profile_requested_epoch", "0"))
        applied = int(last.get("profile_applied_epoch", "0"))
        if requested > prior and requested == applied and last.get("profile_state") == state:
            return last
        if on_wait is not None:
            on_wait()
        time.sleep(0.02)
    raise RpcError(
        f"profile phase {action} was not applied as state={state!r}; last stats={last}")


def read_frozen_profile(client: RpcClient) -> str:
    return client.invoke_get_string(METHOD_GET_PHASE_PROFILE)


def validate_emulator_pid(pid: int, binary: Path) -> str:
    """Return the process command after proving the leased PID owns this binary."""
    if pid <= 1 or not binary.is_file():
        raise RuntimeError(f"invalid sampler identity: pid={pid} binary={binary}")
    try:
        os.kill(pid, 0)
    except OSError as exc:
        raise RuntimeError(f"leased emulator PID {pid} is not live: {exc}") from exc
    result = subprocess.run(
        ["/bin/ps", "-p", str(pid), "-o", "command="], capture_output=True, text=True)
    command = result.stdout.strip()
    expected = str(binary.resolve())
    try:
        process_binary = str(Path(shlex.split(command)[0]).resolve()) if command else ""
    except ValueError:
        process_binary = ""
    if result.returncode != 0 or process_binary != expected:
        raise RuntimeError(
            f"leased PID {pid} command does not match launched emulator {expected!r}: {command!r}")
    return command


@dataclass
class HostSample:
    process: subprocess.Popen[str]
    command: list[str]
    started_monotonic: float
    output: Path
    ended_monotonic: float | None = None
    collector: threading.Thread | None = None
    stdout: str = ""
    boundary_stop_requested: bool = False

    @classmethod
    def start(cls, pid: int, seconds: int, output: Path) -> "HostSample":
        sample = Path("/usr/bin/sample")
        if not sample.is_file():
            raise RuntimeError("macOS /usr/bin/sample is unavailable")
        if seconds < 1:
            raise RuntimeError("host sample duration must be at least one second")
        output.parent.mkdir(parents=True, exist_ok=True)
        command = [str(sample), str(pid), str(seconds), "1", "-file", str(output)]
        started = time.monotonic()
        process = subprocess.Popen(
            command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        result = cls(process=process, command=command, started_monotonic=started, output=output)
        result.collector = threading.Thread(target=result._collect, daemon=True)
        result.collector.start()
        return result

    def _collect(self) -> None:
        self.stdout, _ = self.process.communicate()
        self.ended_monotonic = time.monotonic()

    def finish(self, timeout: float = 5.0) -> str:
        assert self.collector is not None
        self.collector.join(timeout=timeout)
        if self.collector.is_alive():
            self.process.terminate()
            try:
                self.process.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=2.0)
            self.collector.join(timeout=2.0)
            raise RuntimeError("host sample exceeded its scored-window deadline")
        if self.process.returncode != 0 or not self.output.is_file():
            raise RuntimeError(
                f"host sample failed (exit={self.process.returncode}): {self.stdout.strip()}")
        return self.stdout

    def request_boundary_stop(self) -> None:
        """Issue the non-blocking semantic-boundary stop request."""
        if not self.boundary_stop_requested:
            if self.process.poll() is None:
                self.process.send_signal(signal.SIGINT)
            self.boundary_stop_requested = True

    def finish_boundary_stop(self, timeout: float = 8.0) -> str:
        """Wait for a requested boundary stop and require a valid report.

        macOS sample handles SIGINT as an early successful completion: it stops
        collecting, symbolizes the frames already captured, writes the requested
        file, and exits zero.  SIGTERM does not provide that contract and is kept
        for failure cleanup only.
        """
        self.request_boundary_stop()
        assert self.collector is not None
        self.collector.join(timeout=timeout)
        if self.collector.is_alive():
            self.terminate()
            raise RuntimeError("host sample did not stop at the semantic boundary")
        if self.process.returncode != 0 or not self.output.is_file():
            raise RuntimeError(
                f"boundary-stopped host sample failed (exit={self.process.returncode}): "
                f"{self.stdout.strip()}")
        return self.stdout

    def stop_at_boundary(self, timeout: float = 8.0) -> str:
        """Request and finish an early sample at a semantic boundary."""
        self.request_boundary_stop()
        return self.finish_boundary_stop(timeout)

    def terminate(self) -> None:
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=2.0)
        if self.collector is not None:
            self.collector.join(timeout=2.0)
