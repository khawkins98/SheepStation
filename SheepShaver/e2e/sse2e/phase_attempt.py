"""Bounded, attempt-local execution receipts for live qualification phases (#1074).

The child phase owns product assertions.  This module owns only host isolation, durable
event ordering, and the narrow retry decision; it cannot turn missing product evidence into a
pass.  See docs/TESTING.md for the readiness boundary.
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import threading
import time
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import IO, Iterable


SCHEMA = 1
RESULT_NAME = "phase-result.json"
VALID_CLASSES = {"product", "infrastructure", "inconclusive"}
SAFE_PHASE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*\Z")


class AttemptError(RuntimeError):
    pass


def _append(receipt: Path, event: str, **fields: object) -> None:
    """Publish one whole event immediately; a crash may truncate only its final line."""
    record = {"schema": SCHEMA, "event": event, "wall_ns": time.time_ns(), **fields}
    encoded = json.dumps(record, sort_keys=True, separators=(",", ":")) + "\n"
    fd = os.open(receipt, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
    try:
        os.write(fd, encoded.encode())
        os.fsync(fd)
    finally:
        os.close(fd)


def read_receipt(receipt: Path) -> list[dict[str, object]]:
    records: list[dict[str, object]] = []
    with receipt.open() as source:
        for number, line in enumerate(source, 1):
            try:
                record = json.loads(line)
            except json.JSONDecodeError as error:
                raise AttemptError(f"receipt line {number} is truncated or invalid") from error
            if not isinstance(record, dict) or record.get("schema") != SCHEMA:
                raise AttemptError(f"receipt line {number} has an unsupported schema")
            records.append(record)
    return records


def _digest(path: Path) -> str:
    checksum = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            checksum.update(chunk)
    return checksum.hexdigest()


def _clone(source: Path, target: Path) -> None:
    if not source.is_file() or source.is_symlink():
        raise AttemptError(f"disk source must be a regular, non-symlink file: {source}")
    shutil.copy2(source, target)
    if os.path.samefile(source, target):
        raise AttemptError(f"disk clone aliases its source: {source}")


def _tree_digest(root: Path) -> str:
    checksum = hashlib.sha256()
    for path in sorted(root.rglob("*")):
        if path.is_symlink():
            raise AttemptError(f"tree source contains a symlink: {path}")
        if not path.is_file():
            continue
        checksum.update(str(path.relative_to(root)).encode() + b"\0")
        checksum.update(_digest(path).encode() + b"\0")
    return checksum.hexdigest()


@dataclass
class Attempt:
    attempt_id: str
    root: Path
    receipt: Path
    artifacts: Path
    app_data: Path
    sockets: Path
    disks: tuple[Path, ...]
    trees: tuple[Path, ...]
    port: int
    _reservation: socket.socket

    def environment(self) -> dict[str, str]:
        return {
            "NS_PHASE_ATTEMPT_ID": self.attempt_id,
            "NS_PHASE_ATTEMPT_ROOT": str(self.root),
            "NS_PHASE_ARTIFACT_ROOT": str(self.artifacts),
            "NS_PHASE_APP_DATA": str(self.app_data),
            "NS_PHASE_SOCKET_ROOT": str(self.sockets),
            "NS_PHASE_PORT": str(self.port),
            "NS_PHASE_LISTENER_FD": str(self._reservation.fileno()),
            "NS_PHASE_DISKS_JSON": json.dumps([str(path) for path in self.disks]),
            "NS_PHASE_TREES_JSON": json.dumps([str(path) for path in self.trees]),
            "NS_PHASE_RESULT": str(self.root / RESULT_NAME),
            "XDG_CACHE_HOME": str(self.app_data / "cache"),
            "XDG_CONFIG_HOME": str(self.app_data / "config"),
            "XDG_DATA_HOME": str(self.app_data / "data"),
            "TMPDIR": str(self.app_data / "tmp"),
        }


def prepare_attempt(run_root: Path, phase: str, ordinal: int,
                    disk_sources: Iterable[Path] = (),
                    tree_sources: Iterable[Path] = ()) -> Attempt:
    # The phase is part of the attempt directory name and receipt identity. Accept only one
    # portable path component so an API caller cannot make an absolute/traversing attempt root
    # escape the run's ownership boundary before any receipt exists.
    # SAFE_PHASE's required leading [A-Za-z0-9] already rejects "." and "..".
    if not SAFE_PHASE.fullmatch(phase):
        raise AttemptError(
            "phase must be one portable path component using letters, digits, '.', '_', or '-'"
        )
    disk_inputs = list(disk_sources)
    tree_inputs = list(tree_sources)
    for source in (*disk_inputs, *tree_inputs):
        # Resolve only after checking the caller-named object. Otherwise a symlink quietly becomes
        # an ordinary target path and preflight loses the alias evidence it exists to reject.
        if source.is_symlink():
            raise AttemptError(f"source must have non-symlink identity: {source}")
    attempt_id = f"{phase}-{ordinal}-{uuid.uuid4().hex}"
    root = run_root / "attempts" / attempt_id
    # Refuse pre-existing paths instead of cleaning them: an old directory has no ownership
    # relationship to this freshly minted ID, and deleting it would make that assumption destructive.
    root.mkdir(parents=True, exist_ok=False)
    artifacts, app_data, sockets, disks_root, trees_root = (
        root / "artifacts", root / "app-data", root / "sockets", root / "disks", root / "trees")
    for path in (artifacts, app_data, sockets, disks_root, trees_root):
        path.mkdir()
    receipt = artifacts / "phase-receipt.jsonl"
    clones: list[Path] = []
    sources: list[dict[str, object]] = []
    for index, source_arg in enumerate(disk_inputs):
        source = source_arg.resolve(strict=True)
        target = disks_root / f"disk-{index}{source.suffix}"
        digest = _digest(source)
        _clone(source, target)
        clone_digest = _digest(target)
        # The source can change after its first digest but before/during copy. Comparing the
        # completed objects is the preflight contract; merely receipting both hashes would let a
        # different writable input enter the product phase under a "private clone" label.
        if digest != clone_digest:
            raise AttemptError(f"disk clone identity mismatch: {source}")
        clones.append(target)
        sources.append({"source": str(source), "source_sha256": digest,
                        "clone": str(target), "clone_sha256": clone_digest})
    tree_clones: list[Path] = []
    trees: list[dict[str, object]] = []
    for index, source_arg in enumerate(tree_inputs):
        source = source_arg.resolve(strict=True)
        if not source.is_dir() or source.is_symlink():
            raise AttemptError(f"tree source must be a directory without symlink identity: {source}")
        target = trees_root / f"tree-{index}"
        digest = _tree_digest(source)
        shutil.copytree(source, target, symlinks=False)
        clone_digest = _tree_digest(target)
        if digest != clone_digest:
            raise AttemptError(f"tree clone identity mismatch: {source}")
        tree_clones.append(target)
        trees.append({"source": str(source), "source_sha256": digest,
                      "clone": str(target), "clone_sha256": clone_digest})
    reservation = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    reservation.bind(("127.0.0.1", 0))
    port = int(reservation.getsockname()[1])
    _append(receipt, "attempt-created", attempt_id=attempt_id, phase=phase, ordinal=ordinal,
            ownership={"root": str(root), "artifacts": str(artifacts),
                       "app_data": str(app_data), "sockets": str(sockets), "port": port},
            disks=sources, trees=trees)
    _append(receipt, "preflight-pass", attempt_id=attempt_id,
            controls={"unique_root": True, "private_disk_clones": True,
                      "reserved_port": True, "private_socket_root": True,
                      "private_app_data": True, "private_artifacts": True})
    return Attempt(attempt_id, root, receipt, artifacts, app_data, sockets,
                   tuple(clones), tuple(tree_clones), port, reservation)


def _child_result(attempt: Attempt, returncode: int) -> tuple[str, bool, str]:
    result_path = attempt.root / RESULT_NAME
    if not result_path.exists():
        return "inconclusive", True, "child produced no structured phase result"
    try:
        result = json.loads(result_path.read_text())
    except (OSError, json.JSONDecodeError):
        return "inconclusive", True, "child phase result is unreadable"
    if (not isinstance(result, dict) or result.get("schema") != SCHEMA or
            result.get("attempt_id") != attempt.attempt_id or
            result.get("failure_class") not in VALID_CLASSES or
            not isinstance(result.get("changed_phase_started"), bool)):
        return "inconclusive", True, "child phase result failed identity/schema controls"
    failure_class = str(result["failure_class"])
    changed = bool(result["changed_phase_started"])
    detail = str(result.get("detail", ""))
    control = result.get("infrastructure_control")
    if failure_class == "infrastructure" and not (
            isinstance(control, dict) and isinstance(control.get("name"), str) and
            bool(control["name"]) and control.get("observed") is True and
            control.get("changed_phase_absent") is True):
        return "inconclusive", changed, "infrastructure classification lacks positive controls"
    if returncode == 0 and failure_class != "product":
        return "inconclusive", changed, "zero exit did not carry the product assertion class"
    if returncode != 0 and failure_class == "product" and not changed:
        return "inconclusive", changed, "product failure claimed before product phase began"
    return failure_class, changed, detail


def _signal_and_wait_dead(pgid: int, sig: int, timeout: float = 10) -> bool:
    """Send `sig` to the process group, then poll until it's dead or `timeout` elapses.
    Returns True if the group is (now, or already was) dead. Guards the kill call itself
    against the group having died between the caller's liveness check and this call -- a
    race that widens once callers chain multiple signals (SIGTERM, then SIGKILL)."""
    try:
        os.killpg(pgid, sig)
    except ProcessLookupError:
        return True
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            os.killpg(pgid, 0)
        except ProcessLookupError:
            return True
        time.sleep(0.05)
    return False


OUTPUT_DRAIN_TIMEOUT_S = 10.0


def execute(attempt: Attempt, command: list[str], *, timeout: float | None = None,
            output: IO[str] | None = None) -> dict[str, object]:
    env = {**os.environ, **attempt.environment()}
    for name in ("cache", "config", "data", "tmp"):
        (attempt.app_data / name).mkdir()
    log_path = attempt.artifacts / "phase-output.log"
    _append(attempt.receipt, "phase-start", attempt_id=attempt.attempt_id, command=command)
    with log_path.open("w") as log:
        listener_fd = attempt._reservation.fileno()
        try:
            proc = subprocess.Popen(command, env=env, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True,
                                    start_new_session=True, pass_fds=(listener_fd,))
        finally:
            # Popen has atomically inherited the already-bound socket or failed. There is no
            # release/rebind window in which a foreign listener can take the receipted port.
            attempt._reservation.close()
        # start_new_session=True makes the child call setsid() before exec, and Popen returns
        # only after that exec (or raises), so the child leads its own session and process
        # group: pgid == pid by construction. Do not ask the kernel: os.getpgid() on a child
        # that already exited raises ProcessLookupError on macOS (it refuses zombies), which
        # failed fast-exiting phases at random under host load. Plain terms: we already know
        # the group id, and asking for it again can race the child's exit.
        pgid = proc.pid
        _append(attempt.receipt, "process-owned", attempt_id=attempt.attempt_id,
                pid=proc.pid, pgid=pgid,
                listener={"host": "127.0.0.1", "port": attempt.port,
                          "handoff": "inherited-bound-fd"})
        assert proc.stdout is not None
        timed_out = False
        def drain() -> None:
            for line in proc.stdout:
                log.write(line)
                log.flush()
                if output is not None:
                    output.write(line)
                    output.flush()

        reader = threading.Thread(target=drain, daemon=True)
        reader.start()
        try:
            proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            timed_out = True
            os.killpg(proc.pid, signal.SIGTERM)
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()
        # A detached descendant can keep the inherited pipe open after the
        # phase leader exits. Bound the reader join and receipt whether it drained.
        reader.join(timeout=OUTPUT_DRAIN_TIMEOUT_S)
        output_drained = not reader.is_alive()
    failure_class, changed, detail = _child_result(attempt, int(proc.returncode))
    if timed_out:
        failure_class, changed, detail = "inconclusive", True, "phase deadline expired"
    verdict = "PASS" if proc.returncode == 0 and failure_class == "product" else (
        "FAIL" if failure_class == "product" else "INCONCLUSIVE")
    _append(attempt.receipt, "phase-result", attempt_id=attempt.attempt_id,
            returncode=proc.returncode, failure_class=failure_class,
            changed_phase_started=changed, verdict=verdict, detail=detail,
            output_drained=output_drained)
    group_alive = False
    try:
        os.killpg(pgid, 0)
        group_alive = True
    except ProcessLookupError:
        pass
    if group_alive:
        # Descendants inherit the attempt's fresh session. Targeting its recorded PGID is exact
        # ownership cleanup; a process-name reap could strike another contributor's emulator.
        group_alive = not _signal_and_wait_dead(pgid, signal.SIGTERM)
        if group_alive:
            # Mirror the execute() timeout path: escalate to SIGKILL rather than leaving an
            # orphan that ignored SIGTERM running indefinitely.
            group_alive = not _signal_and_wait_dead(pgid, signal.SIGKILL)
    _append(attempt.receipt, "cleanup", attempt_id=attempt.attempt_id,
            scope={"pid": proc.pid, "pgid": pgid, "root": str(attempt.root)},
            process_group_alive=group_alive, measured_scope_complete=not group_alive,
            # A command can call setsid() and leave the recorded process group. Without a
            # platform-specific jail that ownership is unknowable, so a clean PGID probe must
            # not be promoted into a claim that every possible descendant was reaped.
            detached_descendant_ownership="UNMEASURED", complete=False)
    _append(attempt.receipt, "terminal", attempt_id=attempt.attempt_id, verdict=verdict)
    return {"attempt_id": attempt.attempt_id, "root": str(attempt.root), "verdict": verdict,
            "failure_class": failure_class, "changed_phase_started": changed,
            "returncode": proc.returncode, "detail": detail}


def run_phase(run_root: Path, phase: str, command: list[str], *,
              disk_sources: Iterable[Path] = (), tree_sources: Iterable[Path] = (),
              timeout: float | None = None,
              output: IO[str] | None = None) -> dict[str, object]:
    """Run once, with one retry only for positive pre-changed-phase infrastructure evidence."""
    run_root.mkdir(parents=True, exist_ok=False)
    attempts: list[dict[str, object]] = []
    for ordinal in (1, 2):
        attempt = prepare_attempt(run_root, phase, ordinal, disk_sources, tree_sources)
        result = execute(attempt, command, timeout=timeout, output=output)
        attempts.append(result)
        retry = (ordinal == 1 and result["failure_class"] == "infrastructure" and
                 result["changed_phase_started"] is False)
        _append(attempt.receipt, "retry-decision", attempt_id=attempt.attempt_id,
                retry=retry, reason=("positive pre-change infrastructure classification"
                                     if retry else "retry contract not satisfied"))
        if not retry:
            break
    # The summary indexes whole attempts; it deliberately carries no composite product verdict.
    summary = {"schema": SCHEMA, "phase": phase, "attempts": attempts,
               "selected_attempt": attempts[-1]["attempt_id"]}
    summary_path = run_root / "attempt-index.json"
    summary_path.write_text(json.dumps(summary, indent=2) + "\n")
    return summary
