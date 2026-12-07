#!/usr/bin/env python3
"""Q1a-only real-arm glue for the QEMU Memory-persistence feasibility run.

This module deliberately cannot run the three-arm acceptance campaign.  It
connects the banked rig, QMP, identity, capture, navigation and shutdown pieces
for Q1a only, then seals a manifest that says ``acceptance_eligible=false``.
The semantic Finder/Memory recipe is injected as a typed navigator; this layer
never guesses coordinates or invents guest observations.
"""
from __future__ import annotations

import argparse
import json
import os
import signal
import shlex
import subprocess
import sys
import time
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Protocol

from run_qemu_memory_persistence import (
    Arm, ArmRunResult, CampaignError, Exit, IdentityError, ProcessIdentity,
    ProvenanceError,
    canonical_qmp_events, file_identity, require_process_gone, require_stable_identity,
    sample_process_identity, seal_manifest,
)
from sse2e.classic_ui_visual import VmStateEvidence
from sse2e.qemu_ui import (
    EpochTracker, QmpClient, QmpError, Screendump, ScreendumpRecorder,
    verify_qmp_request_reply_frames,
)
from sse2e.qmp_frame_evidence import verify_qmp_frame_set
from sse2e.qemu_simpletrace_evidence import collect_qmp_bound_input_receipt
from sse2e.memory_navigation_evidence import (
    MINIMUM_QEMU_MEMORY_CALIBRATION, ReviewedRegion, assess_calibration,
)


Q1A_IDENTITY_BOUNDARIES = ("post-launch", "pre-qmp", "post-qmp", "pre-shutdown")
Q1A_SCHEMA = "qemu-memory-q1a-feasibility/1"


def _require_q1a_frame_roles(frames) -> None:
    expected = tuple(role for need in MINIMUM_QEMU_MEMORY_CALIBRATION
                     for role in (need.role,) * need.count)
    actual = tuple(frame.step for frame in frames)
    if actual != expected:
        raise ProvenanceError(
            f"Q1a navigator frame roles are {actual}, expected {expected}")


def _consume_visuals(verified_frames, visuals) -> tuple[dict, ...]:
    """Join VM readings only to the two settled Memory-panel frames."""
    rows = tuple(visuals)
    targets = tuple(frame for frame in verified_frames
                    if frame.step == "memory-panel-settled")
    if len(targets) != 2:
        raise ProvenanceError(
            f"Q1a has {len(targets)} settled Memory-panel frame(s), expected 2")
    if len(rows) != len(targets):
        raise ProvenanceError(
            f"Q1a visual count {len(rows)} does not consume "
            f"the 2 settled Memory-panel frames")
    by_key = {}
    for index, visual in enumerate(rows):
        if not isinstance(visual, VmStateEvidence):
            raise ProvenanceError(f"Q1a visual {index} is not typed VM evidence")
        key = (visual.frame_nonce, visual.frame_seq)
        if key in by_key:
            raise ProvenanceError(f"Q1a visuals reuse frame {key}")
        by_key[key] = visual
    consumed = []
    for frame in targets:
        key = (frame.nonce, frame.seq)
        visual = by_key.get(key)
        if visual is None:
            raise ProvenanceError(f"Q1a verified frame {key} has no visual consumer")
        if visual.frame_normalized_sha256 != frame.normalized_sha256:
            raise ProvenanceError(f"Q1a visual for frame {key} has a different hash")
        if visual.state != frame.vm_state or tuple(visual.region) != frame.vm_region:
            raise ProvenanceError(
                f"Q1a visual for frame {key} contradicts verifier classification")
        consumed.append({"frame_nonce": frame.nonce, "frame_seq": frame.seq,
                         "state": frame.vm_state,
                         "normalized_sha256": frame.normalized_sha256})
    return tuple(consumed)


@dataclass(frozen=True)
class Q1aNavigationSession:
    client: QmpClient
    recorder: ScreendumpRecorder
    identity: ProcessIdentity
    run_dir: Path
    vnc_host: str
    vnc_port: int


@dataclass(frozen=True)
class Q1aNavigationObservation:
    """Raw typed artifacts produced by the separately reviewed semantic recipe.

    It deliberately carries no list of canonical steps. A navigator may return
    captures and classifier results, but may not assert that those artifacts
    prove Finder settlement, guest input consumption or a completed Q1a plan.
    Reviewed regions are claims bound to exact frame hashes; the orchestrator
    revalidates their labels, stages and bounds through ``assess_calibration``.
    """

    frames: tuple[Screendump, ...]
    visuals: tuple[VmStateEvidence, ...]
    reviewed_regions: tuple[ReviewedRegion, ...]


class Q1aNavigator(Protocol):
    def observe_q1a(self, session: Q1aNavigationSession) -> Q1aNavigationObservation:
        """Return raw typed artifacts from the reviewed semantic recipe."""

    def request_guest_shutdown(self, session: Q1aNavigationSession) -> None:
        """Request the authenticated guest shutdown; never stop the host process."""


def _read_kv(path: Path) -> dict[str, str]:
    if not path.is_file():
        raise ProvenanceError(f"missing rig record: {path}")
    fields: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if "=" in line:
            key, _, value = line.partition("=")
            fields[key] = value
    return fields


def _validated_vnc_endpoint(fields: dict[str, str]) -> tuple[str, int]:
    if fields.get("vnc_enabled") != "yes" or fields.get("vnc_host") != "127.0.0.1":
        raise ProvenanceError("paused derive record has no loopback VNC endpoint")
    try:
        port = int(fields.get("vnc_port", ""), 10)
        display = int(fields.get("vnc_display", ""), 10)
    except ValueError as exc:
        raise ProvenanceError("paused derive record has malformed VNC coordinates") from exc
    if not 5900 <= port <= 65535 or display != port - 5900:
        raise ProvenanceError("paused derive record has unsafe or inconsistent VNC port")
    try:
        argv = shlex.split(fields.get("qemu_command_composed", ""))
    except ValueError as exc:
        raise ProvenanceError("paused derive command has malformed quoting") from exc
    positions = [index for index, value in enumerate(argv) if value == "-vnc"]
    if len(positions) != 1 or positions[0] + 1 >= len(argv) or \
            argv[positions[0] + 1] != f"127.0.0.1:{display}":
        raise ProvenanceError("paused derive command does not bind the VNC endpoint")
    return "127.0.0.1", port


class PausedDeriveHandshake:
    """A file handshake that keeps the rig's authorizer callback blocked.

    The generated callback does not authorize anything itself.  It publishes
    the exact derive-record pathname, waits for this process to capture the
    clone and paused process identity, and exits zero only after an exclusive
    decision file says ``authorize``.
    """

    def __init__(self, root: Path, *, timeout: float = 30.0) -> None:
        self.root = Path(root)
        self.timeout = timeout
        self.request = self.root / "authorizer-request.json"
        self.decision = self.root / "authorizer-decision.txt"
        self.executable = self.root / "derive-authorizer"

    def prepare(self) -> dict[str, str]:
        source = '''#!/usr/bin/env python3
import json, os, sys, tempfile, time
record = os.path.abspath(sys.argv[1])
request = os.environ["Q1A_AUTH_REQUEST"]
decision = os.environ["Q1A_AUTH_DECISION"]
deadline = time.monotonic() + float(os.environ["Q1A_AUTH_TIMEOUT"])
fd, temporary = tempfile.mkstemp(prefix=".auth-request.", dir=os.path.dirname(request), text=True)
with os.fdopen(fd, "w", encoding="utf-8") as stream:
    json.dump({"schema": "q1a-derive-request/1", "derive_record": record}, stream, sort_keys=True)
    stream.write("\\n")
os.replace(temporary, request)
while time.monotonic() < deadline:
    try:
        if open(decision, encoding="utf-8").read() == "authorize\\n":
            raise SystemExit(0)
        raise SystemExit(9)
    except FileNotFoundError:
        time.sleep(0.02)
raise SystemExit(10)
'''
        flags = os.O_CREAT | os.O_EXCL | os.O_WRONLY
        fd = os.open(self.executable, flags, 0o500)
        with os.fdopen(fd, "w", encoding="utf-8") as stream:
            stream.write(source)
        return {"Q1A_AUTH_REQUEST": str(self.request),
                "Q1A_AUTH_DECISION": str(self.decision),
                "Q1A_AUTH_TIMEOUT": str(self.timeout)}

    def wait_for_request(self, run_dir: Path) -> Path:
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            if self.request.is_file():
                payload = json.loads(self.request.read_text(encoding="utf-8"))
                expected = (Path(run_dir) / "derive-record.txt").resolve()
                if payload.get("schema") != "q1a-derive-request/1" or \
                        Path(payload.get("derive_record", "")).resolve() != expected:
                    raise ProvenanceError("derive authorizer request names another record")
                return expected
            time.sleep(0.02)
        raise CampaignError(Exit.INCONCLUSIVE, "derive authorizer did not request a decision")

    def authorize(self) -> None:
        fd = os.open(self.decision, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o400)
        with os.fdopen(fd, "w", encoding="utf-8") as stream:
            stream.write("authorize\n")


class RealArmDriver:
    """The real two-phase driver implementation, restricted to Q1a."""

    def __init__(self, *, qemu_rig: Path, source: Path, root: Path, nonce: str,
                 qemu_binary: dict, navigator: Q1aNavigator, timeout: float = 180.0,
                 trace_authority: dict | None = None,
                 popen=subprocess.Popen, identity_sampler=sample_process_identity,
                 gone_checker=require_process_gone, sleep=time.sleep) -> None:
        self.qemu_rig = Path(qemu_rig).resolve()
        self.source = Path(source).resolve()
        self.root = Path(root).resolve()
        self.nonce = nonce
        self.qemu_binary = dict(qemu_binary)
        self.navigator = navigator
        self.trace_authority = dict(trace_authority or {})
        self.timeout = timeout
        self._popen = popen
        self._identity_sampler = identity_sampler
        self._gone_checker = gone_checker
        self._sleep = sleep
        self.run_dir = self.root / "runs" / Arm.Q1A.value
        self.handshake = PausedDeriveHandshake(self.root / "control", timeout=timeout)
        self.process = None
        self.rig_argv: tuple[str, ...] = ()
        self.rig_env: dict[str, str] = {}
        self._stdout_handle = None
        self._stderr_handle = None
        self._partial_identities: list[tuple[str, ProcessIdentity]] = []
        self._partial_transcript: tuple[dict, ...] = ()
        self._partial_request_record: dict = {
            "schema": "qmp-request-ledger/1", "requests": []}
        self._partial_frames: tuple[Screendump, ...] = ()
        self._partial_visuals: tuple[VmStateEvidence, ...] = ()
        self._partial_reviewed_regions: tuple[ReviewedRegion, ...] = ()

    def _trace_config(self) -> tuple[Path, Path]:
        required = {"backend", "schema_path", "schema_sha256", "events_path",
                    "events_sha256", "qemu_sha256", "adb_addr", "adb_handler"}
        if set(self.trace_authority) != required or self.trace_authority.get("backend") != "simple":
            raise ProvenanceError("Q1a native trace authority is incomplete or not simpletrace")
        schema = Path(self.trace_authority["schema_path"]).resolve()
        events = Path(self.trace_authority["events_path"]).resolve()
        if file_identity(schema)["sha256"] != self.trace_authority["schema_sha256"] or \
                file_identity(events)["sha256"] != self.trace_authority["events_sha256"]:
            raise ProvenanceError("Q1a trace schema or enable-list differs from preregistration")
        if self.qemu_binary.get("sha256") != self.trace_authority["qemu_sha256"]:
            raise ProvenanceError("Q1a trace authority names another QEMU binary")
        if not 0 <= self.trace_authority["adb_addr"] <= 15 or \
                self.trace_authority["adb_handler"] not in (1, 2):
            raise ProvenanceError("Q1a ADB topology is not preregistered exactly")
        return events, self.run_dir / "trace.log"

    def _only_q1a(self, arm: Arm) -> None:
        if arm is not Arm.Q1A:
            raise ProvenanceError("RealArmDriver is Q1a-only")

    def derive(self, arm: Arm, context: dict) -> Path:
        self._only_q1a(arm)
        if Path(context["root"]).resolve() != self.root:
            raise ProvenanceError("Q1a driver root differs from its injection context")
        if self.run_dir.exists():
            raise ProvenanceError(f"refusing to reuse Q1a run directory: {self.run_dir}")
        (self.root / "control").mkdir(exist_ok=False)
        auth_env = self.handshake.prepare()
        self.rig_argv = (str(self.qemu_rig), "--rundir", str(self.run_dir),
                         "--timeout", str(int(self.timeout)), "--vnc", "--qmp",
                         "--trace", str(Path(self.trace_authority.get("events_path", ""))),
                         "--derive-authorizer", str(self.handshake.executable))
        trace_events, trace_output = self._trace_config()
        self.rig_env = {
            "QEMU_DISK_DERIVE": str(self.source),
            **auth_env,
        }
        env = {**os.environ, **self.rig_env}
        self._stdout_handle = open(self.root / "control" / "rig.stdout", "xb")
        self._stderr_handle = open(self.root / "control" / "rig.stderr", "xb")
        self.process = self._popen(self.rig_argv, env=env,
                                   stdout=self._stdout_handle,
                                   stderr=self._stderr_handle,
                                   start_new_session=True)
        record_path = self.handshake.wait_for_request(self.run_dir)
        fields = _read_kv(record_path)
        required = {"clone_method": "cp-c", "clone_snapshot": "off",
                    "launch_paused": "yes", "authorization_required": "yes"}
        for key, expected in required.items():
            if fields.get(key) != expected:
                raise ProvenanceError(f"paused derive record has {key}={fields.get(key)!r}")
        clone = Path(fields.get("clone_path", ""))
        if not clone.is_file() or self.run_dir.resolve() not in clone.resolve().parents:
            raise ProvenanceError("derive record does not name a rig-owned clone")
        source_identity = file_identity(self.source)
        clone_identity = file_identity(clone)
        if Path(fields.get("source_path_resolved", "")).resolve() != self.source or \
                fields.get("source_sha256") != source_identity["sha256"] or \
                fields.get("source_ident") != source_identity["ident"] or \
                fields.get("clone_sha256") != clone_identity["sha256"] or \
                fields.get("clone_ident") != clone_identity["ident"] or \
                fields.get("clone_size") != str(clone_identity["size"]) or \
                clone_identity["sha256"] != source_identity["sha256"]:
            raise ProvenanceError("paused derive record does not authenticate the source clone")
        drive = f"file={clone},format=raw,media=disk,snapshot=off"
        trace_arg = f"-trace events={trace_events},file={trace_output}"
        self._vnc_host, self._vnc_port = _validated_vnc_endpoint(fields)
        if fields.get("qmp_socket") != str(self.run_dir / "qmp.sock") or \
                Path(fields.get("authorizer_path", "")).resolve() != \
                self.handshake.executable.resolve() or \
                Path(fields.get("qemu_bin", "")).resolve() != \
                Path(self.qemu_binary.get("path", "")).resolve() or \
                drive not in fields.get("qemu_command_composed", "") or \
                trace_arg not in fields.get("qemu_command_composed", ""):
            raise ProvenanceError("paused derive record does not bind the actual writable drive")
        return clone

    def _identity(self) -> ProcessIdentity:
        return self._identity_sampler(self.run_dir, self.qemu_binary, self.nonce)

    def _wait_file(self, path: Path, purpose: str) -> None:
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            if path.is_file():
                return
            if self.process is not None and self.process.poll() is not None:
                raise CampaignError(Exit.INCONCLUSIVE,
                                    f"rig exited before {purpose}")
            self._sleep(0.02)
        raise CampaignError(Exit.INCONCLUSIVE, f"timed out waiting for {purpose}")

    def _wait_process_gone(self, identity: ProcessIdentity) -> dict:
        deadline = time.monotonic() + self.timeout
        last_error: IdentityError | None = None
        while time.monotonic() < deadline:
            try:
                return self._gone_checker(identity, self.run_dir)
            except IdentityError as exc:
                last_error = exc
                self._sleep(0.02)
        raise CampaignError(
            Exit.INCONCLUSIVE,
            f"exact Q1a process did not disappear: {last_error or 'unobserved'}")

    def abort(self) -> None:
        """Stop only this driver's private process group after a failed arm."""
        if self.process is not None and self.process.poll() is None:
            try:
                os.killpg(self.process.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                self.process.wait(timeout=min(self.timeout, 30))
            except subprocess.TimeoutExpired:
                raise CampaignError(
                    Exit.INCONCLUSIVE,
                    "private Q1a process group remained live after SIGTERM")
        for handle in (self._stdout_handle, self._stderr_handle):
            if handle is not None and not handle.closed:
                handle.close()

    def run(self, arm: Arm, context: dict) -> ArmRunResult:
        self._only_q1a(arm)
        if self.process is None:
            raise ProvenanceError("Q1a run called before derive")
        identities: list[tuple[str, ProcessIdentity]] = []
        post_launch = self._identity()
        identities.append(("post-launch", post_launch))
        self._partial_identities = list(identities)
        identities.append(("pre-qmp", self._identity()))
        self._partial_identities = list(identities)
        require_stable_identity(post_launch, identities[-1][1], moment="Q1a pre-qmp")

        self.handshake.authorize()
        receipt_path = self.run_dir / "derive-cont-receipt.txt"
        self._wait_file(receipt_path, "authorized QMP cont receipt")
        receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
        expected_receipt = {
            "schema": "qemu-rig-derive-cont/1", "authorization": "accepted",
            "command": "cont", "qmp_command_id": "cmd-2",
            "qmp_socket": str(self.run_dir / "qmp.sock"),
            "qemu_pid": post_launch.pid,
            "derive_record_sha256": file_identity(
                self.run_dir / "derive-record.txt")["sha256"],
            "authorization_stdout_sha256": file_identity(
                self.run_dir / "derive-authorization.out")["sha256"],
            "authorization_stderr_sha256": file_identity(
                self.run_dir / "derive-authorization.err")["sha256"],
        }
        if receipt != expected_receipt:
            raise ProvenanceError("derive cont receipt has an unexpected shape")

        post_qmp = self._identity()
        identities.append(("post-qmp", post_qmp))
        self._partial_identities = list(identities)
        require_stable_identity(post_launch, post_qmp, moment="Q1a post-qmp")
        with QmpClient(self.run_dir / "qmp.sock", timeout=self.timeout).connect() as client:
            try:
                recorder = ScreendumpRecorder(
                    client, self.run_dir, self.nonce, pid=post_launch.pid,
                    start_token=post_launch.start_token)
                session = Q1aNavigationSession(
                    client, recorder, post_launch, self.run_dir,
                    self._vnc_host, self._vnc_port)
                observation = self.navigator.observe_q1a(session)
                if not isinstance(observation, Q1aNavigationObservation):
                    raise ProvenanceError("navigator did not return typed Q1a artifacts")
                _require_q1a_frame_roles(observation.frames)
                self._partial_frames = tuple(observation.frames)
                self._partial_visuals = tuple(observation.visuals)
                self._partial_reviewed_regions = tuple(observation.reviewed_regions)
                pre_shutdown = self._identity()
                identities.append(("pre-shutdown", pre_shutdown))
                self._partial_identities = list(identities)
                require_stable_identity(post_launch, pre_shutdown,
                                        moment="Q1a pre-shutdown")
                self.navigator.request_guest_shutdown(session)
                deadline = time.monotonic() + self.timeout
                while time.monotonic() < deadline:
                    try:
                        client.poll_events(timeout=0.05)
                    except QmpError:
                        if not any(event.name == "SHUTDOWN" for event in client.events):
                            raise
                    if any(event.name == "SHUTDOWN" for event in client.events):
                        break
                else:
                    raise CampaignError(Exit.INCONCLUSIVE,
                                        "Q1a produced no QMP SHUTDOWN event")
                transcript = client.transcript
                events = canonical_qmp_events(transcript)
            finally:
                self._partial_transcript = tuple(client.transcript)
                self._partial_request_record = client.sealed_request_record()

        tracker = EpochTracker(post_launch.pid, post_launch.start_token)
        tracker.consume(events)
        verdict = tracker.verdict(expected_epochs=1)
        if not verdict.admissible:
            raise ProvenanceError(f"Q1a lifecycle is inadmissible: {verdict.reason}")
        gone = self._wait_process_gone(post_launch)
        try:
            self.process.wait(timeout=self.timeout)
        except subprocess.TimeoutExpired as exc:
            raise CampaignError(Exit.INCONCLUSIVE,
                                "rig did not finish after guest shutdown") from exc
        for handle in (self._stdout_handle, self._stderr_handle):
            if handle is not None and not handle.closed:
                handle.close()
        self._wait_file(self.run_dir / "derive-post-record.txt", "rig post record")
        _events, trace_output = self._trace_config()
        if not trace_output.is_file():
            raise ProvenanceError("Q1a native simpletrace receipt is missing")
        trace_receipt = file_identity(trace_output)
        schema_receipt = file_identity(Path(self.trace_authority["schema_path"]))
        native_receipt = collect_qmp_bound_input_receipt(
            trace_output, Path(self.trace_authority["schema_path"]),
            expected_pid=post_launch.pid,
            expected_schema_sha256=self.trace_authority["schema_sha256"],
            expected_adb_addr=self.trace_authority["adb_addr"],
            expected_adb_handler=self.trace_authority["adb_handler"],
            request_record=self._partial_request_record,
            frames=observation.frames)
        post = _read_kv(self.run_dir / "derive-post-record.txt")
        source = file_identity(self.source)
        if post.get("schema") != "qemu-rig-derive-post/1" or \
                post.get("record_phase") != "post-exit" or \
                post.get("pre_record") != "derive-record.txt" or \
                post.get("post_check") != "completed" or \
                post.get("source_unchanged") != "yes" or \
                Path(post.get("source_path", "")).resolve() != self.source or \
                post.get("source_post_sha256") != source["sha256"] or \
                post.get("source_post_ident") != source["ident"]:
            raise ProvenanceError("rig post record does not preserve the source")
        return ArmRunResult(
            run_dir=self.run_dir, rig_argv=self.rig_argv, rig_env=self.rig_env,
            qmp_messages=tuple(transcript), frames=tuple(observation.frames),
            identities=tuple(identities), visuals=tuple(observation.visuals),
            exit_info={"rig_exit": self.process.returncode, "process_gone": gone,
                       "post_record": file_identity(self.run_dir / "derive-post-record.txt"),
                       "native_simpletrace": trace_receipt,
                       "native_trace_schema": schema_receipt,
                       "native_trace_backend": "simple",
                       "native_input_frame_receipt": asdict(native_receipt),
                       "stdout": file_identity(self.root / "control" / "rig.stdout"),
                       "stderr": file_identity(self.root / "control" / "rig.stderr")},
            clean=self.process.returncode == 0,
            cleanup_note="" if self.process.returncode == 0 else "rig exited nonzero")

    def partial_record(self) -> dict:
        """Return only artifacts already observed; never infer missing stages."""
        return {
            "identities": [{"boundary": name, **identity.as_record()}
                           for name, identity in self._partial_identities],
            "qmp_transcript": list(self._partial_transcript),
            "qmp_request_record": json.loads(json.dumps(self._partial_request_record)),
            "frames": [frame.as_record() for frame in self._partial_frames],
            "visuals": [visual.as_record() for visual in self._partial_visuals],
            "reviewed_regions": [asdict(region)
                                 for region in self._partial_reviewed_regions],
        }

    def request_record(self) -> dict:
        """Return a copy of the outbound ledger captured from the live client."""
        return json.loads(json.dumps(self._partial_request_record))

    def reviewed_regions(self) -> tuple[ReviewedRegion, ...]:
        return tuple(self._partial_reviewed_regions)


def execute_q1a_feasibility(config: dict, driver: RealArmDriver) -> dict:
    """Run and seal Q1a only; every failure still produces a non-acceptance seal."""
    root = Path(config["root"])
    root.mkdir(parents=False, exist_ok=False)
    for name in ("runs", "control"):
        # The driver's control directory must remain absent until derive, while
        # the runs parent is the only pre-created run location.
        if name == "runs":
            (root / name).mkdir()
    payload = {"schema": Q1A_SCHEMA, "scope": "Q1a feasibility only",
               "acceptance_eligible": False, "campaign_verdict": "NOT_RUN",
               "driver_completed": False, "q1a_readiness": "INCONCLUSIVE",
               "readiness_reason": ("an authenticated guest-input consumer receipt is not "
                                    "yet integrated"),
               "error": None, "artifacts": None}
    inbound_records: list[dict] = []
    outbound_record: dict = {"schema": "qmp-request-ledger/1", "requests": []}
    try:
        source_before = file_identity(config["source"])
        context = {"root": root, "source": Path(config["source"]),
                   "nonce": config["nonce"], "config": dict(config)}
        clone = driver.derive(Arm.Q1A, context)
        before = file_identity(clone)
        if before["sha256"] != source_before["sha256"]:
            raise ProvenanceError("Q1a clone does not match the source before execution")
        result = driver.run(Arm.Q1A, context)
        if not result.clean:
            raise CampaignError(Exit.INCONCLUSIVE,
                                f"Q1a did not end cleanly: {result.cleanup_note}")
        names = tuple(name for name, _identity in result.identities)
        if names != Q1A_IDENTITY_BOUNDARIES:
            raise ProvenanceError(f"Q1a identity boundaries are {names}")
        first = result.identities[0][1]
        for name, identity in result.identities[1:]:
            require_stable_identity(first, identity, moment=f"Q1a {name}")
        events = canonical_qmp_events(result.qmp_messages)
        inbound_records = list(result.qmp_messages)
        request_record = getattr(driver, "request_record", None)
        if not callable(request_record):
            raise ProvenanceError("Q1a driver carries no outbound QMP ledger")
        outbound_record = request_record()
        request_joins = verify_qmp_request_reply_frames(
            outbound_record, result.qmp_messages, result.frames)
        native_receipt = result.exit_info.get("native_input_frame_receipt")
        if isinstance(driver, RealArmDriver):
            if not isinstance(native_receipt, dict) or native_receipt.get("verdict") != "AUTHENTIC":
                raise ProvenanceError("Q1a has no authentic native input/frame receipt")
            frame_ids = {frame.qmp_command_id for frame in result.frames}
            request_ids = {row.get("id") for row in outbound_record["requests"]}
            if native_receipt.get("frame_command_id") not in frame_ids or \
                    native_receipt.get("input_command_id") not in request_ids or \
                    native_receipt.get("frame_step") != "apple-menu-held":
                raise ProvenanceError("Q1a native receipt is not bound to live ledgers")
        tracker = EpochTracker(first.pid, first.start_token)
        tracker.consume(events)
        lifecycle = tracker.verdict(expected_epochs=1)
        if not lifecycle.admissible:
            raise ProvenanceError(f"Q1a lifecycle is inadmissible: {lifecycle.reason}")
        if result.exit_info.get("process_gone", {}).get("gone") is not True:
            raise ProvenanceError("Q1a has no exact process-disappearance receipt")
        verified_frames = verify_qmp_frame_set(
            result.run_dir, result.frames,
            ((frame.epoch, frame.step) for frame in result.frames))
        region_provider = getattr(driver, "reviewed_regions", None)
        if not callable(region_provider):
            raise ProvenanceError("Q1a driver carries no reviewed-region ledger")
        reviewed_regions = tuple(region_provider())
        calibration = assess_calibration(result.frames, reviewed_regions)
        if not calibration.ready:
            raise ProvenanceError(
                f"Q1a semantic calibration is inadmissible: {calibration.missing_roles}")
        visual_consumption = _consume_visuals(verified_frames, result.visuals)
        after = file_identity(clone)
        payload["driver_completed"] = True
        payload["artifacts"] = {
            "clone": {"before": before, "after": after},
            "run_dir": str(result.run_dir),
            "qmp_request_reply_frame_joins": request_joins,
            "native_input_frame_receipt": native_receipt,
            "frames": [frame.as_record() for frame in result.frames],
            "verified_frames": [asdict(frame) for frame in verified_frames],
            "visuals": [visual.as_record() for visual in result.visuals],
            "visual_consumption": list(visual_consumption),
            "semantic_calibration": asdict(calibration),
            "reviewed_regions": [asdict(region) for region in reviewed_regions],
            "identities": [{"boundary": name, **identity.as_record()}
                           for name, identity in result.identities],
            "exit": result.exit_info,
            "lifecycle": tracker.as_record(),
        }
    except BaseException as exc:
        payload["error"] = {"type": type(exc).__name__, "message": str(exc)}
        partial = getattr(driver, "partial_record", None)
        if callable(partial):
            payload["artifacts"] = partial()
            inbound_records = list(payload["artifacts"].get("qmp_transcript", []))
            outbound_record = payload["artifacts"].get(
                "qmp_request_record", outbound_record)
        abort = getattr(driver, "abort", None)
        if callable(abort):
            abort()
        raise
    finally:
        inbound_seal = seal_manifest(
            root, {"schema": "q1a-qmp-inbound/1", "records": inbound_records},
            name="q1a-qmp-inbound.json")
        outbound_seal = seal_manifest(
            root, outbound_record, name="q1a-qmp-outbound.json")
        payload["qmp_artifacts"] = {
            "inbound": inbound_seal, "outbound": outbound_seal}
        seal_manifest(root, payload, name="q1a-feasibility-manifest.json")
    return payload


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--print-contract", action="store_true")
    args = parser.parse_args(argv)
    if not args.print_contract:
        parser.error("live Q1a requires an injected reviewed navigator; CLI execution is disabled")
    json.dump({"schema": Q1A_SCHEMA, "arm": "q1a", "acceptance_eligible": False,
               "full_campaign_enabled": False,
               "q1a_readiness": "INCONCLUSIVE",
               "missing_authority": ["guest input consumer receipt"]},
              sys.stdout, indent=2, sort_keys=True)
    sys.stdout.write("\n")
    return int(Exit.PASS)


if __name__ == "__main__":
    raise SystemExit(main())
