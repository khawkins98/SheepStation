#!/usr/bin/env python3
"""QEMU Virtual-Memory persistence campaign: 3 processes, 4 guest epochs.

The question is whether turning Virtual Memory Off in the Memory control panel
persists across an authentic guest restart, and what that leaves on disk. Two
independent controls establish what an untouched lifecycle costs, the analyzer
gate is frozen against them, and only then does the treatment run.

Shape, fixed and not outcome-dependent:

    Q1a  DERIVE from S -> Finder settled, C-INPUT, Memory visibly On,
         NO Off action, Special > Shut Down, guest SHUTDOWN event, self-exit
    Q1b  identical to Q1a, independently DERIVEd from the same unchanged S
    ---- freeze: analyzer gate + sealed manifest, before Q2 exists at all ----
    Q2   DERIVE from S (never from a Q1 disk)
         epoch 0: On -> Off, immediate Off evidence, Special > Restart
                  (same PID, same start token, NO shutdown, epoch increments)
         epoch 1: newly settled Finder, C-INPUT, still Off, then guest shutdown

There is no Q3 and no rerun on an unwelcome outcome. If the campaign has to end
a QEMU with a monitor `quit`, SIGTERM or SIGKILL, the run is INCONCLUSIVE and
its disk is inadmissible -- the guest did not reach a settled final state by
itself, so its bytes prove nothing about guest agency.

This orchestrator never synthesizes UI state, events, or verdicts. QEMU is a
behavioral oracle only. The analyzer's disk verdict and this campaign's
transcript are kept in separate manifest sections on purpose: a disk delta says
what changed, never who changed it or in what order.
"""
from __future__ import annotations

import argparse
import errno
import json
import os
import stat as stat_module
import subprocess
import sys
from dataclasses import dataclass, field
from enum import Enum
from hashlib import sha256
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from sse2e.qemu_ui import Exit, QmpError  # noqa: E402


# ---------------------------------------------------------------------------
# Campaign artifact tree and sealed manifest
#
# Evidence is only worth what its provenance is worth, so every artifact lands
# in a no-clobber tree and the manifest that binds them is published
# immutably. The manifest is the join: the analyzer's gate carries no campaign
# identity, and a disk delta says what changed but never who changed it or in
# what order, so the transcript, the frames, the process lifecycle and the gate
# are only one campaign because this file says they are -- and says it under a
# hash that cannot be edited afterwards.
# ---------------------------------------------------------------------------

#: Fixed tree. Every path is created exclusively; a pre-existing entry is a
#: collision with another campaign and is refused rather than reused.
RAW_ENDPOINTS = ("source", "q1a", "q1b", "q2")
TREE_DIRS = ("raw", "runs", "gate", "check")


class ProvenanceError(Exception):
    """Malformed configuration or artifact provenance. Maps to REJECT."""


def canonical_json(payload) -> bytes:
    """One byte-for-byte encoding, so a manifest hash is reproducible."""
    return json.dumps(payload, sort_keys=True, separators=(",", ":"),
                      ensure_ascii=True).encode("utf-8")


def publish_immutable(path: Path, blob: bytes) -> str:
    """Publish bytes so they cannot be silently replaced, and return their hash.

    Written to an O_EXCL temp in the same directory, fsync'd (data then
    directory), then linked into place with ``os.link``: link fails if the name
    already exists, so publication is atomic AND no-clobber.

    The write loops until every byte is out, because a short write would publish
    a truncated document under a hash computed from the full one. The published
    bytes are read back and re-hashed before the name is considered taken.
    """
    path = Path(path)
    if not blob:
        raise ProvenanceError(f"refusing to publish an empty artifact: {path}")
    digest = sha256(blob).hexdigest()
    tmp = path.with_name(f".{path.name}.{os.getpid()}.tmp")
    fd = os.open(tmp, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o444)
    try:
        written = 0
        while written < len(blob):
            count = os.write(fd, blob[written:])
            if count <= 0:
                raise ProvenanceError(
                    f"short write publishing {path}: {written} of {len(blob)} bytes")
            written += count
        os.fsync(fd)
    except BaseException:
        os.close(fd)
        os.unlink(tmp)
        raise
    os.close(fd)
    try:
        os.link(tmp, path)
    except FileExistsError as exc:
        os.unlink(tmp)
        raise ProvenanceError(f"refusing to replace an existing artifact: {path}") from exc
    except BaseException:
        os.unlink(tmp)
        raise
    os.unlink(tmp)
    dir_fd = os.open(path.parent, os.O_RDONLY)
    try:
        os.fsync(dir_fd)
    finally:
        os.close(dir_fd)
    published = path.read_bytes()
    if published != blob or sha256(published).hexdigest() != digest:
        raise ProvenanceError(f"published bytes do not match what was written: {path}")
    return digest


def _stable_fd_identity(path: str | Path, *, want: str = "regular") -> tuple[dict, bytes]:
    """Read an artifact through ONE no-follow descriptor and identify it.

    Opening by path twice invites a swap between the stat and the read, and
    following a symlink would identify something other than the artifact named.
    The descriptor is stat'd before and after, and a short read is refused, so
    the returned hash provably describes the bytes that were stat'd.
    """
    path = Path(path)
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
    except OSError as exc:
        raise ProvenanceError(f"cannot open artifact {path}: {exc}") from exc
    try:
        before = os.fstat(fd)
        if not stat_module.S_ISREG(before.st_mode):
            raise ProvenanceError(f"artifact is not a regular file: {path}")
        chunks: list[bytes] = []
        while True:
            chunk = os.read(fd, 1 << 20)
            if not chunk:
                break
            chunks.append(chunk)
        after = os.fstat(fd)
    finally:
        os.close(fd)
    blob = b"".join(chunks)
    if (before.st_dev, before.st_ino, before.st_size, before.st_mtime_ns) != \
       (after.st_dev, after.st_ino, after.st_size, after.st_mtime_ns):
        raise ProvenanceError(f"artifact changed while being identified: {path}")
    if len(blob) != after.st_size:
        raise ProvenanceError(
            f"short read of {path}: {len(blob)} of {after.st_size} bytes")
    return ({"path": str(path), "size": after.st_size,
             "mtime_ns": after.st_mtime_ns,
             "ident": f"{after.st_dev}:{after.st_ino}",
             "sha256": sha256(blob).hexdigest()}, blob)


def file_identity(path: str | Path) -> dict:
    """Full identity of an artifact, read through one stable no-follow fd."""
    return _stable_fd_identity(path)[0]


def same_artifact(first: dict, second: dict) -> bool:
    """Exact identity, not merely equal content.

    A replaced file with identical bytes is a different artifact, and for source
    media that distinction is the whole point: content-only comparison would let
    a swapped medium pass as unchanged.
    """
    keys = ("ident", "size", "mtime_ns", "sha256")
    return all(first.get(k) == second.get(k) for k in keys)


def create_campaign_tree(root: str | Path) -> Path:
    """Create the campaign tree exclusively. An existing root is a collision."""
    root = Path(root)
    try:
        root.mkdir(parents=True)
    except FileExistsError as exc:
        raise ProvenanceError(
            f"campaign root already exists: {root}; each campaign owns a fresh tree") from exc
    for name in TREE_DIRS:
        (root / name).mkdir()
    return root


class Arm(str, Enum):
    Q1A = "q1a"
    Q1B = "q1b"
    Q2 = "q2"


#: The campaign's fixed shape. Three processes; four guest boot epochs.
ARMS: tuple[Arm, ...] = (Arm.Q1A, Arm.Q1B, Arm.Q2)
EXPECTED_EPOCHS: dict[Arm, int] = {Arm.Q1A: 1, Arm.Q1B: 1, Arm.Q2: 2}
TOTAL_EPOCHS = sum(EXPECTED_EPOCHS.values())


class Step(str, Enum):
    """Every observation the campaign is allowed to require, by name."""

    FINDER_SETTLED = "finder-settled"
    INPUT_LIVENESS = "c-input"
    MEMORY_ON = "memory-on"
    MEMORY_OFF = "memory-off"
    SET_OFF = "set-off"
    RESTART = "restart"
    SHUTDOWN = "shutdown"
    SELF_EXIT = "self-exit"


#: Ordered required steps per arm and epoch. Q1a/Q1b deliberately have no
#: SET_OFF: a control that touched the setting would not be a control.
PLAN: dict[tuple[Arm, int], tuple[Step, ...]] = {
    (Arm.Q1A, 0): (Step.FINDER_SETTLED, Step.INPUT_LIVENESS, Step.MEMORY_ON,
                   Step.SHUTDOWN, Step.SELF_EXIT),
    (Arm.Q1B, 0): (Step.FINDER_SETTLED, Step.INPUT_LIVENESS, Step.MEMORY_ON,
                   Step.SHUTDOWN, Step.SELF_EXIT),
    (Arm.Q2, 0): (Step.FINDER_SETTLED, Step.INPUT_LIVENESS, Step.MEMORY_ON,
                  Step.SET_OFF, Step.MEMORY_OFF, Step.RESTART),
    (Arm.Q2, 1): (Step.FINDER_SETTLED, Step.INPUT_LIVENESS, Step.MEMORY_OFF,
                  Step.SHUTDOWN, Step.SELF_EXIT),
}


class CampaignError(Exception):
    """Carries the campaign exit code alongside the reason."""

    def __init__(self, code: Exit, reason: str) -> None:
        super().__init__(reason)
        self.code = code
        self.reason = reason


@dataclass
class ArmRecord:
    arm: Arm
    epochs_completed: int = 0
    steps: list[tuple[int, Step]] = field(default_factory=list)
    admissible: bool = True
    reason: str = ""

    def note(self, epoch: int, step: Step) -> None:
        self.steps.append((epoch, step))

    def as_record(self) -> dict:
        return {"arm": self.arm.value, "epochs_completed": self.epochs_completed,
                "steps": [{"epoch": e, "step": s.value} for e, s in self.steps],
                "admissible": self.admissible, "reason": self.reason}


class CampaignState:
    """Enforces the fixed arm/epoch/step order without running anything.

    Kept free of I/O so the whole shape is testable offline: a wrong order, a
    skipped observation, an extra arm, or a forced cleanup all resolve here.
    """

    def __init__(self) -> None:
        self.records: dict[Arm, ArmRecord] = {a: ArmRecord(a) for a in ARMS}
        self.frozen = False
        self.completed: list[Arm] = []
        self._current: tuple[Arm, int] | None = None
        self._done: set[tuple[Arm, int]] = set()
        self._pending: list[Step] = []

    # -- ordering ----------------------------------------------------------

    #: The campaign's order is fixed in advance, not chosen as it runs.
    ORDER: tuple[tuple[Arm, int], ...] = ((Arm.Q1A, 0), (Arm.Q1B, 0),
                                          (Arm.Q2, 0), (Arm.Q2, 1))

    def begin(self, arm: Arm, epoch: int) -> None:
        if self._current is not None:
            active_arm, active_epoch = self._current
            raise CampaignError(
                Exit.REJECT,
                f"cannot begin {arm.value} epoch {epoch}: {active_arm.value} epoch "
                f"{active_epoch} is still active; an unfinished epoch must never be "
                "silently overwritten")
        expected = self.ORDER[len(self._done)] if len(self._done) < len(self.ORDER) else None
        if expected is None:
            raise CampaignError(Exit.REJECT,
                                f"the campaign is complete; {arm.value} epoch {epoch} is extra")
        if (arm, epoch) != expected:
            raise CampaignError(
                Exit.REJECT,
                f"fixed order violated: expected {expected[0].value} epoch {expected[1]}, "
                f"got {arm.value} epoch {epoch}")
        if arm is Arm.Q2 and not self.frozen:
            raise CampaignError(
                Exit.REJECT,
                "Q2 may not begin before the analyzer gate is frozen; the freeze "
                "must happen while Q2 does not yet exist")
        if arm is not Arm.Q2 and self.frozen:
            raise CampaignError(Exit.REJECT,
                                f"{arm.value} may not run after the freeze")
        if (arm, epoch) in self._done:
            raise CampaignError(Exit.REJECT,
                                f"{arm.value} epoch {epoch} already ran; no rerun")
        if (arm, epoch) not in PLAN:
            raise CampaignError(Exit.REJECT,
                                f"{arm.value} epoch {epoch} is not in the fixed plan")
        if epoch > 0 and (arm, epoch - 1) not in self._done:
            raise CampaignError(Exit.REJECT,
                                f"{arm.value} epoch {epoch} began before epoch {epoch - 1}")
        self._current = (arm, epoch)
        self._pending = list(PLAN[(arm, epoch)])

    def observe(self, step: Step) -> None:
        if self._current is None:
            raise CampaignError(Exit.REJECT, f"{step.value} observed outside an epoch")
        arm, epoch = self._current
        if not self._pending:
            raise CampaignError(Exit.REJECT,
                                f"{arm.value} epoch {epoch}: unexpected extra {step.value}")
        expected = self._pending[0]
        if step is not expected:
            raise CampaignError(
                Exit.FAIL,
                f"{arm.value} epoch {epoch}: expected {expected.value}, observed {step.value}")
        self._pending.pop(0)
        self.records[arm].note(epoch, step)

    def end_epoch(self) -> None:
        if self._current is None:
            raise CampaignError(Exit.REJECT, "no epoch is in progress")
        arm, epoch = self._current
        if self._pending:
            missing = ", ".join(s.value for s in self._pending)
            raise CampaignError(
                Exit.INCONCLUSIVE,
                f"{arm.value} epoch {epoch} ended with unobserved steps: {missing}")
        self._done.add((arm, epoch))
        self.records[arm].epochs_completed += 1
        self._current = None
        if self.records[arm].epochs_completed == EXPECTED_EPOCHS[arm]:
            self.completed.append(arm)

    # -- gate --------------------------------------------------------------

    def freeze(self, *, q2_tree_exists: bool) -> None:
        """Freeze the analyzer gate. Only legal after BOTH controls, and only
        while Q2's run directory and clone do not exist."""
        if self.frozen:
            raise CampaignError(Exit.REJECT, "the gate is already frozen")
        missing = [a.value for a in (Arm.Q1A, Arm.Q1B) if a not in self.completed]
        if missing:
            raise CampaignError(
                Exit.REJECT,
                f"cannot freeze before both controls complete; missing: {', '.join(missing)}")
        if q2_tree_exists:
            raise CampaignError(
                Exit.REJECT,
                "Q2 rundir/clone already exists at freeze time; the gate would not "
                "predate the treatment")
        self.frozen = True

    # -- terminal states ---------------------------------------------------

    def forced_cleanup(self, arm: Arm, how: str) -> None:
        """A monitor quit, SIGTERM or SIGKILL. Disk becomes inadmissible."""
        record = self.records[arm]
        record.admissible = False
        record.reason = f"ended by harness ({how}); disk inadmissible"
        raise CampaignError(
            Exit.INCONCLUSIVE,
            f"{arm.value} was ended by the harness ({how}), not by the guest; "
            "its disk is not admissible evidence")

    def verdict(self) -> tuple[Exit, str]:
        if not self.frozen:
            return Exit.INCONCLUSIVE, "the analyzer gate was never frozen"
        for arm in ARMS:
            record = self.records[arm]
            if not record.admissible:
                return Exit.INCONCLUSIVE, f"{arm.value}: {record.reason}"
            if record.epochs_completed != EXPECTED_EPOCHS[arm]:
                return (Exit.INCONCLUSIVE,
                        f"{arm.value} completed {record.epochs_completed} of "
                        f"{EXPECTED_EPOCHS[arm]} epoch(s)")
        return Exit.PASS, (f"{len(ARMS)} processes and {TOTAL_EPOCHS} guest epochs "
                           "completed in the fixed order")

    def as_record(self) -> dict:
        code, reason = self.verdict()
        return {"arms": [self.records[a].as_record() for a in ARMS],
                "frozen": self.frozen, "verdict": code.name,
                "exit": int(code), "reason": reason,
                "expected_epochs": TOTAL_EPOCHS}


# ---------------------------------------------------------------------------
# Process identity: the verifier derives it, the rig does not publish it
#
# A PID alone cannot say "the same process": PIDs are reused, and `kill -0`
# only reports that SOMETHING answers to a number. Across a guest Restart the
# campaign must show the QEMU process never changed, so identity is built here
# from OS facts sampled independently of anything the rig wrote, and hashed into
# a start token that is compared for exact equality at each sampling point.
#
# The QMP greeting is deliberately NOT part of this token. Another process could
# speak the protocol perfectly well; the greeting is transcript evidence about
# the channel, not authority about which process is on the other end.
# ---------------------------------------------------------------------------

class IdentityError(Exception):
    """Process identity could not be established. Maps to INCONCLUSIVE."""


class IdentityObservationError(IdentityError):
    """The observation itself failed -- permission, ambiguity, transience.

    Distinct from absence on purpose. A failed look is not a sighting of
    nothing, so this can never be counted as evidence that QEMU exited.
    """


class NoSuchProcess(IdentityError):
    """The OS definitively reports no such process (ENOENT / no ps row)."""


@dataclass(frozen=True)
class ProcessIdentity:
    pid: int
    facts: dict
    start_token: str

    def as_record(self) -> dict:
        return {"pid": self.pid, "start_token": self.start_token,
                "facts": self.facts}


def _read_pid_file(run_dir: Path) -> int:
    """Parse qemu.pid as exactly one positive PID.

    A malformed pid file is a broken artifact rather than a failed observation,
    so it is a ProvenanceError (REJECT), not INCONCLUSIVE.
    """
    pid_file = Path(run_dir) / "qemu.pid"
    if not pid_file.is_file():
        raise ProvenanceError(f"run directory has no qemu.pid: {pid_file}")
    raw = pid_file.read_text(encoding="utf-8").split()
    if len(raw) != 1:
        raise ProvenanceError(f"qemu.pid does not contain exactly one token: {raw!r}")
    try:
        pid = int(raw[0])
    except ValueError as exc:
        raise ProvenanceError(f"qemu.pid is not an integer: {raw[0]!r}") from exc
    if pid <= 0:
        raise ProvenanceError(f"qemu.pid is not a positive PID: {pid}")
    return pid


def _lookup_after_failed_observation(pid: int, process_probe, detail: str) -> None:
    """Classify only an OS-certified ESRCH as absence.

    A failed ``ps`` or ``/proc`` read is not itself proof that a process exited:
    permissions, a broken tool, and transient observation races have the same
    surface. Signal 0 asks the kernel about that exact PID without changing it.
    """
    try:
        process_probe(pid, 0)
    except ProcessLookupError as exc:
        raise NoSuchProcess(f"pid {pid} no longer exists ({detail})") from exc
    except OSError as exc:
        if exc.errno == errno.ESRCH:
            raise NoSuchProcess(f"pid {pid} no longer exists ({detail})") from exc
        raise IdentityObservationError(
            f"cannot determine whether pid {pid} exists after {detail}: {exc}") from exc
    raise IdentityObservationError(
        f"pid {pid} still exists but its identity could not be observed: {detail}")


def _one_ps_row(runner, field: str, pid: int, process_probe) -> str:
    """Read exactly one ``ps`` row; ask the kernel to classify an empty look."""
    completed = runner(["ps", "-o", field, "-p", str(pid)],
                       capture_output=True, text=True, check=False)
    if completed.returncode != 0:
        _lookup_after_failed_observation(
            pid, process_probe,
            f"ps -o {field} failed with exit {completed.returncode}")
    rows = [line.strip() for line in (completed.stdout or "").splitlines() if line.strip()]
    if not rows:
        _lookup_after_failed_observation(pid, process_probe,
                                         f"ps -o {field} returned no row")
    if len(rows) != 1:
        raise IdentityObservationError(
            f"ps -o {field} returned {len(rows)} rows for pid {pid}; identity is ambiguous")
    return rows[0]


def _socket_identity(path: Path, run_dir: Path) -> dict:
    """Identify a live socket, refusing anything that is not one.

    A regular file or a symlink at this path is not the channel the campaign
    negotiated over, and a path outside the run directory is not this run's, so
    each is refused rather than identified. Stat'd twice to catch a replacement
    mid-sample.
    """
    try:
        before = os.lstat(path)
    except OSError as exc:
        raise IdentityError(f"expected socket is missing: {path} ({exc})") from exc
    if stat_module.S_ISLNK(before.st_mode):
        raise IdentityError(f"socket path is a symlink: {path}")
    if not stat_module.S_ISSOCK(before.st_mode):
        raise IdentityError(f"path is not a socket: {path}")
    resolved = Path(path).resolve()
    if run_dir.resolve() not in resolved.parents:
        raise IdentityError(f"socket lies outside the run directory: {resolved}")
    after = os.lstat(path)
    if (before.st_dev, before.st_ino) != (after.st_dev, after.st_ino):
        raise IdentityError(f"socket was replaced while being identified: {path}")
    return {"path": str(resolved), "ident": f"{after.st_dev}:{after.st_ino}"}


def _observed_binary(command_path: str, expected: dict) -> dict:
    """Identify the binary the process is actually running, then compare.

    The expected facts are never copied into the record: the observed identity is
    measured independently through a stable no-follow descriptor, and only then
    checked against what was preregistered. Copying would make the manifest agree
    with itself by construction.
    """
    try:
        observed, _blob = _stable_fd_identity(command_path)
    except ProvenanceError as exc:
        raise IdentityError(f"cannot identify the running binary: {exc}") from exc
    expected_path = str(Path(expected["path"]).resolve())
    if str(Path(observed["path"]).resolve()) != expected_path:
        raise IdentityError(
            f"process binary {observed['path']!r} is not the preregistered "
            f"{expected_path!r}")
    for field in ("ident", "sha256"):
        if observed[field] != expected[field]:
            raise IdentityError(
                f"running binary {field} {observed[field]!r} does not match the "
                f"preregistered {expected[field]!r}; the binary was replaced")
    return observed


def _os_process_facts(pid: int, platform: str, runner, proc_root,
                      process_probe=os.kill) -> tuple[dict, str]:
    """Sample only the OS's own process facts. No sockets, no artifacts."""
    if platform == "darwin":
        start = _one_ps_row(runner, "lstart=", pid, process_probe)
        command = _one_ps_row(runner, "command=", pid, process_probe)
        if not start:
            raise IdentityObservationError(f"empty process start time for pid {pid}")
        argv = command.split()
        if not argv:
            raise IdentityObservationError(f"empty process command for pid {pid}")
        return {"kind": "darwin-ps", "lstart": start, "command": command}, argv[0]
    if platform.startswith("linux"):
        stat_path = Path(proc_root) / str(pid) / "stat"
        exe_path = Path(proc_root) / str(pid) / "exe"
        try:
            fields = stat_path.read_text(encoding="utf-8").rsplit(")", 1)[-1].split()
            starttime = fields[19]
        except OSError as exc:
            _lookup_after_failed_observation(pid, process_probe,
                                             f"cannot read {stat_path}: {exc}")
        except IndexError as exc:
            raise IdentityObservationError(
                f"malformed process facts in {stat_path}: {exc}") from exc
        try:
            resolved = str(Path(os.readlink(exe_path)))
        except OSError as exc:
            _lookup_after_failed_observation(pid, process_probe,
                                             f"cannot read {exe_path}: {exc}")
        return {"kind": "linux-proc", "starttime": starttime, "exe": resolved}, resolved
    raise IdentityObservationError(
        f"unsupported platform for process identity: {platform}")


def sample_process_identity(run_dir: str | Path, expected_binary: dict, nonce: str, *,
                            platform: str = sys.platform,
                            runner=subprocess.run,
                            proc_root: str | Path = "/proc",
                            process_probe=os.kill) -> ProcessIdentity:
    """Sample OS process facts and hash them into a start token.

    Every input is read fresh at call time and the binary is measured rather
    than assumed, so comparing two samples genuinely re-observes the process
    instead of re-reading a cached label.
    """
    run_dir = Path(run_dir)
    pid = _read_pid_file(run_dir)
    os_facts, command_path = _os_process_facts(
        pid, platform, runner, proc_root, process_probe)
    binary = _observed_binary(command_path, expected_binary)
    facts = {
        "pid": pid,
        "os": os_facts,
        "binary": binary,
        "sockets": {"qmp": _socket_identity(run_dir / "qmp.sock", run_dir),
                    "mon": _socket_identity(run_dir / "mon.sock", run_dir)},
        "run_dir": {"path": str(run_dir.resolve()),
                    "ident": f"{run_dir.stat().st_dev}:{run_dir.stat().st_ino}"},
        "campaign_nonce": nonce,
    }
    return ProcessIdentity(pid, facts,
                           sha256(canonical_json(facts)).hexdigest())


def require_stable_identity(first: ProcessIdentity, second: ProcessIdentity,
                            *, moment: str) -> None:
    """Two samples must describe the same live process, exactly."""
    if first.pid != second.pid:
        raise IdentityError(
            f"{moment}: pid changed {first.pid} -> {second.pid}; not the same process")
    if first.start_token != second.start_token:
        differing = sorted(k for k in first.facts
                           if first.facts.get(k) != second.facts.get(k))
        raise IdentityError(
            f"{moment}: start token changed while the pid stayed {first.pid}; "
            f"differing facts: {', '.join(differing) or 'unknown'}")


def require_process_gone(identity: ProcessIdentity, run_dir: str | Path,
                         *, platform: str = sys.platform, runner=subprocess.run,
                         proc_root: str | Path = "/proc",
                         process_probe=os.kill) -> dict:
    """Prove the exact process exited, from OS facts alone.

    Deliberately consults only the pid file and the OS. A missing or swapped
    socket says nothing about whether QEMU exited, and treating an IdentityError
    as proof of absence would let any sampling failure masquerade as a clean
    shutdown -- so socket loss is handled separately by the caller and never
    counted here. A malformed pid file is a broken artifact and propagates as a
    ProvenanceError (REJECT).

    Absence is established one of two ways: a signal-0 kernel lookup reports
    ESRCH, or the PID resolves to different start facts, i.e. it was reused.
    Every other observation failure propagates as IdentityObservationError. The
    same PID with the same start facts means QEMU never exited.
    """
    run_dir = Path(run_dir)
    pid = _read_pid_file(run_dir)          # ProvenanceError propagates by design
    if pid != identity.pid:
        raise ProvenanceError(
            f"qemu.pid changed from {identity.pid} to {pid} after shutdown")
    try:
        os_facts, _command = _os_process_facts(
            pid, platform, runner, proc_root, process_probe)
    except NoSuchProcess as exc:
        return {"gone": True, "how": "pid no longer resolves", "detail": str(exc)}
    if os_facts != identity.facts["os"]:
        return {"gone": True, "how": "pid reused by a different process",
                "observed": os_facts}
    raise IdentityError(
        f"pid {pid} still shows its original start facts after shutdown; "
        "the QEMU process did not exit")


# ---------------------------------------------------------------------------
# Analyzer invocation
# ---------------------------------------------------------------------------

ANALYZER = (Path(__file__).resolve().parents[1] / "tools" / "diagnostics" / "ns_hfs_vm_off_delta.py")

#: The analyzer's exact (exit code, verdict) pairs. Any other combination means
#: the tool did not answer the question it was asked, so it is INCONCLUSIVE --
#: never a campaign PASS, and never rescued by reading only one of the two.
ANALYZER_EXITS = {0: "ok", 3: "FAIL", 4: "INCONCLUSIVE", 5: "REJECT",
                  6: "INPUT_ERROR"}
ANALYZER_PAIRS = {3: "FAIL", 4: "INCONCLUSIVE", 5: "REJECT", 6: "INPUT_ERROR"}
#: Exit 0 means FROZEN from `freeze` and PASS from `check`.
ANALYZER_ZERO = {"freeze": "FROZEN", "check": "PASS"}


@dataclass(frozen=True)
class AnalyzerResult:
    """One analyzer invocation, captured verbatim."""

    argv: tuple[str, ...]
    exit_code: int
    stdout: str
    stdout_sha256: str
    verdict: str | None

    def as_record(self) -> dict:
        return {"argv": list(self.argv), "exit": self.exit_code,
                "stdout_sha256": self.stdout_sha256, "verdict": self.verdict}


def run_analyzer(argv: list[str], subcommand: str, *,
                 runner=subprocess.run) -> AnalyzerResult:
    """Invoke the analyzer and capture stdout and exit atomically and verbatim.

    The JSON verdict and the exit code must AGREE, in the exact pairing the tool
    documents. Reading either alone would let a disagreement pass silently, and a
    disagreement is precisely the case where the tool cannot be trusted to have
    answered.
    """
    completed = runner(argv, capture_output=True, text=True, check=False)
    stdout = completed.stdout or ""
    stdout_sha256 = sha256(stdout.encode("utf-8")).hexdigest()
    if completed.returncode < 0:
        raise CampaignError(Exit.INCONCLUSIVE,
                            f"analyzer terminated by signal {-completed.returncode}")
    if completed.returncode not in ANALYZER_EXITS:
        raise CampaignError(
            Exit.INCONCLUSIVE,
            f"analyzer exit {completed.returncode} is outside its documented set")
    try:
        payload = json.loads(stdout)
    except json.JSONDecodeError as exc:
        raise CampaignError(Exit.INCONCLUSIVE,
                            f"analyzer stdout is not JSON: {exc}") from exc
    if not isinstance(payload, dict):
        raise CampaignError(Exit.INCONCLUSIVE,
                            f"analyzer stdout is not a JSON object: {type(payload).__name__}")
    verdict = payload.get("verdict")
    expected = (ANALYZER_ZERO[subcommand] if completed.returncode == 0
                else ANALYZER_PAIRS[completed.returncode])
    if verdict != expected:
        raise CampaignError(
            Exit.INCONCLUSIVE,
            f"analyzer {subcommand} exit {completed.returncode} carries verdict "
            f"{verdict!r}, not the documented {expected!r}")
    return AnalyzerResult(tuple(argv), completed.returncode, stdout,
                          stdout_sha256, verdict)


def freeze_gate(root: Path, source: Path, q1a: Path, q1b: Path, *,
                runner=subprocess.run) -> AnalyzerResult:
    """Freeze the analyzer gate against the two controls only.

    The freeze grammar deliberately excludes Q2, and the analyzer does not
    authenticate capture-after-freeze: this manifest owns that ordering, which is
    why the seal must happen while the Q2 tree does not yet exist.
    """
    gate = root / "gate" / "vm-off-gate.json"
    result = run_analyzer(
        [sys.executable, str(ANALYZER), "freeze", str(source), str(q1a), str(q1b),
         "--out", str(gate)], "freeze", runner=runner)
    publish_immutable(root / "gate" / "freeze.stdout.json",
                      result.stdout.encode("utf-8"))
    publish_immutable(root / "gate" / "freeze.exit",
                      f"{result.exit_code}\n".encode("utf-8"))
    if result.exit_code != 0:
        raise CampaignError(
            Exit.INCONCLUSIVE,
            f"freeze did not produce a FROZEN gate: exit={result.exit_code} "
            f"verdict={result.verdict!r}")
    if not gate.is_file():
        raise ProvenanceError(f"freeze reported FROZEN but wrote no gate: {gate}")
    return result


def check_gate(root: Path, source: Path, q1a: Path, q1b: Path, q2: Path, *,
               runner=subprocess.run) -> AnalyzerResult:
    """Run the gate check exactly once. There is no refreeze and no retry."""
    gate = root / "gate" / "vm-off-gate.json"
    result = run_analyzer(
        [sys.executable, str(ANALYZER), "check", str(gate), str(source),
         str(q1a), str(q1b), str(q2)], "check", runner=runner)
    publish_immutable(root / "check" / "check.stdout.json",
                      result.stdout.encode("utf-8"))
    publish_immutable(root / "check" / "check.exit",
                      f"{result.exit_code}\n".encode("utf-8"))
    return result


def seal_manifest(root: Path, payload: dict, *, name: str) -> dict:
    """Publish a manifest immutably and bind its own hash beside it.

    The self-hash is published as a separate artifact rather than embedded,
    because a document cannot contain its own digest.
    """
    blob = canonical_json(payload)
    digest = publish_immutable(root / name, blob)
    publish_immutable(root / f"{name}.sha256", f"{digest}  {name}\n".encode("utf-8"))
    return {"manifest": name, "sha256": digest, "bytes": len(blob)}


# ---------------------------------------------------------------------------
# Ordered driver and manifest assembly
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class ArmRunResult:
    """RAW artifacts and handles from one QEMU process. Deliberately not evidence.

    A driver -- real or fake -- may only hand back things that exist independently
    of its own say-so: a run directory, the argv and env it actually used, the raw
    QMP messages it received, typed capture receipts, typed process identities and
    typed visual readings. It states no conclusions, so a fake cannot assert its
    way past verification.
    """

    run_dir: Path
    rig_argv: tuple[str, ...]
    rig_env: dict
    qmp_messages: tuple[dict, ...]
    frames: tuple                     # sse2e.qemu_ui.Screendump
    identities: tuple                 # ((boundary, ProcessIdentity), ...)
    visuals: tuple                    # sse2e.classic_ui_visual.VmStateEvidence
    exit_info: dict
    clean: bool
    cleanup_note: str = ""


@dataclass(frozen=True)
class ArmEvidence:
    """Verifier-owned, built only from artifacts this module re-checked."""

    arm: Arm
    clone_before: dict
    clone_after: dict
    rig: dict
    derive_record: dict
    identities: tuple
    qmp: dict
    frames: tuple
    visuals: tuple
    steps: tuple
    epochs: int
    exit_info: dict

    def as_record(self) -> dict:
        return {
            "arm": self.arm.value,
            "clone": {"before": self.clone_before, "after": self.clone_after},
            "rig": self.rig,
            "derive_record": self.derive_record,
            "identities": [{"boundary": name, **identity.as_record()}
                           for name, identity in self.identities],
            "qmp": self.qmp,
            "frames": [frame.as_record() for frame in self.frames],
            "visuals": [visual.as_record() for visual in self.visuals],
            "steps": [{"epoch": e, "step": s.value} for e, s in self.steps],
            "epochs": self.epochs,
            "exit": self.exit_info,
        }


def canonical_steps(arm: Arm) -> tuple[tuple[int, Step], ...]:
    """The exact (epoch, step) sequence this arm must exhibit, in order."""
    return tuple((epoch, step)
                 for epoch in range(EXPECTED_EPOCHS[arm])
                 for step in PLAN[(arm, epoch)])


#: The boundaries at which a process identity must have been sampled.
IDENTITY_BOUNDARIES: dict[Arm, tuple[str, ...]] = {
    Arm.Q1A: ("post-launch", "pre-qmp", "post-qmp", "pre-shutdown"),
    Arm.Q1B: ("post-launch", "pre-qmp", "post-qmp", "pre-shutdown"),
    Arm.Q2: ("post-launch", "pre-qmp", "post-qmp", "pre-restart", "post-restart",
             "pre-shutdown"),
}


def canonical_qmp_events(messages) -> tuple:
    """Validate an ordered raw QMP transcript and return its lifecycle events.

    Receive order belongs to the harness sequence. QMP ids belong only to
    command replies; authentic greetings and asynchronous events carry none.
    """
    from sse2e.qemu_ui import QmpEvent

    if not messages:
        raise ProvenanceError("QMP transcript carries no messages")
    seen_reply_ids: set = set()
    events = []
    last_event_time = -1.0
    next_reply = 1
    for index, record in enumerate(messages):
        if not isinstance(record, dict):
            raise ProvenanceError(f"QMP transcript record {index} is not an object")
        if set(record) != {"sequence", "kind", "message"}:
            raise ProvenanceError(f"QMP transcript record {index} has unknown fields")
        if record.get("sequence") != index:
            raise ProvenanceError(
                f"QMP transcript record {index} has non-contiguous receive sequence")
        kind = record.get("kind")
        message = record.get("message")
        if not isinstance(message, dict):
            raise ProvenanceError(f"QMP transcript record {index} has no raw object")

        if index == 0:
            if kind != "greeting" or "QMP" not in message:
                raise ProvenanceError("QMP transcript does not begin with a greeting")
            if any(key in message for key in ("id", "event", "return", "error")):
                raise ProvenanceError("QMP greeting has reply or event fields")
            continue
        if kind == "greeting":
            raise ProvenanceError(f"QMP transcript record {index} repeats the greeting")
        if kind == "reply":
            if "event" in message or (("return" in message) == ("error" in message)):
                raise ProvenanceError(f"QMP reply record {index} has an invalid shape")
            message_id = message.get("id")
            if message_id is None:
                raise ProvenanceError(f"QMP reply record {index} carries no id")
            if message_id in seen_reply_ids:
                raise ProvenanceError(f"QMP reply id {message_id!r} is duplicated")
            expected = f"cmd-{next_reply}"
            if message_id != expected:
                raise ProvenanceError(
                    f"QMP reply record {index} is unsolicited or out of order: "
                    f"{message_id!r}, expected {expected!r}")
            seen_reply_ids.add(message_id)
            next_reply += 1
            continue
        if kind != "event" or "event" not in message:
            raise ProvenanceError(f"QMP transcript record {index} has unknown shape")
        if any(key in message for key in ("id", "return", "error", "QMP")):
            raise ProvenanceError(f"QMP event record {index} carries reply fields")
        name = message["event"]
        if not isinstance(name, str) or not name:
            raise ProvenanceError(f"QMP event record {index} has no event name")
        stamp = message.get("timestamp")
        if not isinstance(stamp, dict) or not isinstance(stamp.get("seconds"), int) or \
                not isinstance(stamp.get("microseconds"), int):
            raise ProvenanceError(f"QMP event record {index} has no exact timestamp")
        microseconds = stamp["microseconds"]
        if not 0 <= microseconds < 1_000_000:
            raise ProvenanceError(f"QMP event record {index} has an invalid timestamp")
        seconds = float(stamp["seconds"]) + microseconds / 1e6
        if seconds < last_event_time:
            raise ProvenanceError("QMP event timestamps move backwards")
        last_event_time = seconds
        data = message.get("data")
        if not isinstance(data, dict):
            raise ProvenanceError(f"QMP event record {index} has no data object")
        if name in ("RESET", "SHUTDOWN") and not isinstance(data.get("guest"), bool):
            raise ProvenanceError(
                f"QMP {name} event record {index} lacks exact guest attribution")
        events.append(QmpEvent(name=name, seconds=seconds, data=dict(data)))
    if not seen_reply_ids:
        raise ProvenanceError("QMP transcript carries no authenticated command reply")
    return tuple(events)


def epochs_from_events(arm: Arm, events, identity) -> int:
    """Count epochs through EpochTracker, refusing anything it calls inadmissible."""
    from sse2e.qemu_ui import EpochTracker

    tracker = EpochTracker(identity.pid, identity.start_token)
    tracker.consume(events)
    verdict = tracker.verdict(expected_epochs=EXPECTED_EPOCHS[arm])
    if not verdict.admissible:
        raise ProvenanceError(f"{arm.value} QMP lifecycle is inadmissible: {verdict.reason}")
    return verdict.epochs


def _parse_derive_record(run_dir: Path) -> dict:
    """Re-read the rig's own derive record from disk, never from the driver."""
    path = Path(run_dir) / "derive-record.txt"
    identity, blob = _stable_fd_identity(path)
    record = {}
    for line in blob.decode("utf-8").splitlines():
        if "=" in line:
            key, _, value = line.partition("=")
            record[key] = value
    return {"artifact": identity, "fields": record}


def build_arm_evidence(arm: Arm, result: ArmRunResult, clone_before: dict,
                       root: Path, config: dict, source_identity: dict) -> ArmEvidence:
    """Verify raw handles into typed evidence, or refuse.

    Everything here is checked against something that exists outside the driver's
    report: files on disk, the rig's own derive record, the OS process facts
    already captured as typed identities, and the canonical plan.
    """
    if not result.clean:
        raise CampaignError(
            Exit.INCONCLUSIVE,
            f"{arm.value} was ended by the harness "
            f"({result.cleanup_note or 'forced cleanup'}), not by the guest; "
            "its disk is not admissible evidence")

    # -- clone lifecycle: writes are EXPECTED after the guest has run ------
    clone_path = root / "raw" / f"{arm.value}.dsk"
    if Path(clone_before["path"]) != clone_path:
        raise ProvenanceError(
            f"{arm.value} clone_before is not {clone_path}")
    if clone_before["sha256"] != source_identity["sha256"]:
        raise ProvenanceError(
            f"{arm.value} clone was not a faithful copy of the source at derive time")
    clone_after = file_identity(clone_path)
    if clone_after["ident"] != clone_before["ident"]:
        raise ProvenanceError(
            f"{arm.value} clone was replaced during the run "
            f"({clone_before['ident']} -> {clone_after['ident']})")
    if clone_after["size"] < clone_before["size"]:
        raise ProvenanceError(
            f"{arm.value} clone shrank during the run: "
            f"{clone_before['size']} -> {clone_after['size']}")

    # -- rig identity and the arguments actually used ----------------------
    rig_identity = file_identity(config["qemu_rig"])
    if config.get("qemu_rig_sha256") and \
            rig_identity["sha256"] != config["qemu_rig_sha256"]:
        raise ProvenanceError("the rig is not the preregistered artifact")
    argv = tuple(result.rig_argv)
    if not argv or str(Path(argv[0]).resolve()) != str(Path(config["qemu_rig"]).resolve()):
        raise ProvenanceError(f"{arm.value} did not invoke the preregistered rig: {argv}")
    if "--qmp" not in argv:
        raise ProvenanceError(f"{arm.value} rig invocation does not enable QMP")
    env = dict(result.rig_env or {})
    derive_source = env.get("QEMU_DISK_DERIVE")
    if not derive_source or Path(derive_source).resolve() != Path(source_identity["path"]).resolve():
        raise ProvenanceError(
            f"{arm.value} did not derive from the campaign source: "
            f"QEMU_DISK_DERIVE={derive_source!r}")
    if not any(str(result.run_dir) in token for token in argv):
        raise ProvenanceError(f"{arm.value} rig invocation does not name its run dir")

    derive = _parse_derive_record(result.run_dir)
    fields = derive["fields"]
    if fields.get("clone_snapshot") != "off":
        raise ProvenanceError(f"{arm.value} derive record is not snapshot=off")
    if fields.get("clone_method") != "cp-c":
        raise ProvenanceError(f"{arm.value} derive record is not a cp-c clone")
    if fields.get("source_sha256") != source_identity["sha256"]:
        raise ProvenanceError(
            f"{arm.value} derive record names a different source medium")
    if fields.get("clone_sha256") != clone_before["sha256"]:
        raise ProvenanceError(
            f"{arm.value} derive record disagrees with the clone captured at derive time")

    # -- process identity at every required boundary -----------------------
    identities = tuple(result.identities)
    names = tuple(name for name, _ in identities)
    if names != IDENTITY_BOUNDARIES[arm]:
        raise ProvenanceError(
            f"{arm.value} process identities cover {names}, not the required "
            f"{IDENTITY_BOUNDARIES[arm]}")
    for (_name, identity) in identities:
        if not isinstance(getattr(identity, "facts", None), dict):
            raise ProvenanceError(
                f"{arm.value} process identity is not a ProcessIdentity")
    first = identities[0][1]
    for name, identity in identities[1:]:
        require_stable_identity(first, identity, moment=f"{arm.value} {name}")

    # -- QMP lifecycle through the tracker ---------------------------------
    events = canonical_qmp_events(result.qmp_messages)
    epochs = epochs_from_events(arm, events, first)
    reply_ids = {record["message"]["id"] for record in result.qmp_messages
                 if record["kind"] == "reply"}

    # -- frames and visuals, joined one-to-one to the canonical steps ------
    steps = canonical_steps(arm)
    state_steps = [(e, st) for e, st in steps
                   if st in (Step.MEMORY_ON, Step.MEMORY_OFF)]
    frames = tuple(result.frames)
    visuals = tuple(result.visuals)
    if len(visuals) != len(state_steps):
        raise ProvenanceError(
            f"{arm.value} has {len(visuals)} visual reading(s) for "
            f"{len(state_steps)} Memory-state step(s)")
    by_receipt = {(f.nonce, f.seq): f for f in frames}
    if len(by_receipt) != len(frames):
        raise ProvenanceError(f"{arm.value} frame receipts are not unique")
    used: set = set()
    for (epoch, step), visual in zip(state_steps, visuals):
        key = (visual.frame_nonce, visual.frame_seq)
        frame = by_receipt.get(key)
        if frame is None:
            raise ProvenanceError(
                f"{arm.value} visual reading references frame {key}, which this "
                "arm did not capture")
        if key in used:
            raise ProvenanceError(
                f"{arm.value} reuses frame {key} for more than one step")
        used.add(key)
        if visual.frame_normalized_sha256 != frame.normalized_sha256:
            raise ProvenanceError(
                f"{arm.value} visual reading does not match frame {key}'s hash")
        if frame.epoch != epoch or frame.step != step.value:
            raise ProvenanceError(
                f"{arm.value} frame {key} was captured at "
                f"epoch {frame.epoch}/{frame.step}, not {epoch}/{step.value}")
        expected_state = "on" if step is Step.MEMORY_ON else "off"
        if visual.state != expected_state:
            raise ProvenanceError(
                f"{arm.value} epoch {epoch} {step.value} is contradicted by its "
                f"visual reading {visual.state!r}")
        if frame.start_token != first.start_token:
            raise ProvenanceError(
                f"{arm.value} frame {key} is bound to a different process")
        if not frame.qmp_command_id:
            raise ProvenanceError(f"{arm.value} frame {key} has no QMP command id")
        if frame.qmp_command_id not in reply_ids:
            raise ProvenanceError(
                f"{arm.value} frame {key} has no matching QMP reply")

    if not result.exit_info:
        raise ProvenanceError(f"{arm.value} carries no exit record")

    return ArmEvidence(
        arm=arm, clone_before=clone_before, clone_after=clone_after,
        rig={"artifact": rig_identity, "argv": list(argv),
             "env": {k: env[k] for k in sorted(env)}},
        derive_record=derive,
        identities=identities,
        qmp={"greeting": dict(result.qmp_messages[0]["message"]),
             "messages": [dict(m) for m in result.qmp_messages],
             "events": [{"event": e.name, "guest": e.guest_initiated} for e in events]},
        frames=frames, visuals=visuals, steps=steps, epochs=epochs,
        exit_info=dict(result.exit_info))


def execute_campaign(config: dict, driver, *, analyzer_runner=subprocess.run) -> dict:
    """Drive the fixed campaign and seal its manifests.

    ``driver`` owns launching QEMU in two phases -- ``derive(arm, context)``
    returning the clone path, then ``run(arm, context)`` returning raw handles.
    This function owns everything that makes the result evidence: the immutable
    tree, the clone lifecycle boundaries, the fixed order, the freeze taken only
    after both controls and only while Q2 does not exist, the pre-Q2 seal, and
    the single analyzer check.
    """
    root = create_campaign_tree(config["campaign_root"])
    source = Path(config["source"])
    source_before = file_identity(source)
    nonce = config["nonce"]
    state = CampaignState()
    evidence: dict[Arm, ArmEvidence] = {}

    analyzer_before = file_identity(ANALYZER)
    interpreter = {"executable": sys.executable, "version": sys.version.split()[0]}

    def source_still_exact(where: str) -> dict:
        current = file_identity(source)
        if not same_artifact(current, source_before):
            raise ProvenanceError(
                f"source identity changed during {where}: a replaced medium with "
                "identical content is still a different artifact")
        return current

    def run_arm(arm: Arm) -> ArmEvidence:
        context = {"root": root, "source": source, "nonce": nonce, "config": config}
        clone_path = Path(driver.derive(arm, context))
        # Captured by the verifier the moment the clone exists, before any guest
        # has touched it. This is the only point at which source lineage holds.
        clone_before = file_identity(clone_path)
        result = driver.run(arm, context)
        built = build_arm_evidence(arm, result, clone_before, root, config,
                                   source_before)
        for epoch in range(EXPECTED_EPOCHS[arm]):
            state.begin(arm, epoch)
            for observed_epoch, step in built.steps:
                if observed_epoch == epoch:
                    state.observe(step)
            state.end_epoch()
        evidence[arm] = built
        return built

    for arm in (Arm.Q1A, Arm.Q1B):
        run_arm(arm)
        source_still_exact(arm.value)

    q2_raw = root / "raw" / "q2.dsk"
    if q2_raw.exists() or (root / "runs" / Arm.Q2.value).exists():
        raise ProvenanceError("the Q2 tree exists before the freeze")
    if not same_artifact(file_identity(ANALYZER), analyzer_before):
        raise ProvenanceError("the analyzer changed before the freeze")
    freeze = freeze_gate(root, source, root / "raw" / "q1a.dsk",
                         root / "raw" / "q1b.dsk", runner=analyzer_runner)
    gate_identity = file_identity(root / "gate" / "vm-off-gate.json")

    pre_q2 = {
        "schema": "qemu-memory-persistence/pre-q2/1",
        "campaign_nonce": nonce,
        "plan": plan_payload(),
        "schedule": [f"{a.value}:{e}" for a, e in CampaignState.ORDER],
        "source": {"before": source_before,
                   "after_controls": source_still_exact("the controls")},
        "qemu_binary": config["qemu_binary"],
        "arms": [evidence[a].as_record() for a in (Arm.Q1A, Arm.Q1B)],
        "analyzer_tool": analyzer_before,
        "interpreter": interpreter,
        "gate": {"analyzer": freeze.as_record(), "artifact": gate_identity,
                 "stdout": file_identity(root / "gate" / "freeze.stdout.json"),
                 "exit": file_identity(root / "gate" / "freeze.exit")},
        "scope": ("A disk delta proves what changed, never who changed it or in "
                  "what order; agency and ordering rest on this manifest's "
                  "transcript and frame evidence."),
    }
    pre_seal = seal_manifest(root, pre_q2, name="pre-q2-manifest.json")
    state.freeze(q2_tree_exists=q2_raw.exists())

    run_arm(Arm.Q2)
    source_after = source_still_exact("Q2")

    gate_after_q2 = file_identity(root / "gate" / "vm-off-gate.json")
    if not same_artifact(gate_after_q2, gate_identity):
        raise ProvenanceError("the analyzer gate changed between the seal and Q2")
    analyzer_before_check = file_identity(ANALYZER)
    if not same_artifact(analyzer_before_check, analyzer_before):
        raise ProvenanceError("the analyzer changed between freeze and check")

    check = check_gate(root, source, root / "raw" / "q1a.dsk",
                       root / "raw" / "q1b.dsk", q2_raw, runner=analyzer_runner)

    gate_after_check = file_identity(root / "gate" / "vm-off-gate.json")
    if not same_artifact(gate_after_check, gate_identity):
        raise ProvenanceError("the analyzer gate changed during the check")
    analyzer_after = file_identity(ANALYZER)
    if not same_artifact(analyzer_after, analyzer_before):
        raise ProvenanceError("the analyzer changed during the check")
    source_still_exact("the check")

    # The sealed pre-Q2 manifest and its sidecar must still be what was sealed.
    pre_artifact = file_identity(root / "pre-q2-manifest.json")
    if pre_artifact["sha256"] != pre_seal["sha256"]:
        raise ProvenanceError("the pre-Q2 manifest changed after it was sealed")
    sidecar = (root / "pre-q2-manifest.json.sha256").read_text().split()[0]
    if sidecar != pre_seal["sha256"]:
        raise ProvenanceError("the pre-Q2 manifest sidecar does not match the manifest")

    sequence_code, sequence_reason = state.verdict()
    aggregate = (Exit.PASS if sequence_code is Exit.PASS and check.verdict == "PASS"
                 else (Exit.INCONCLUSIVE
                       if Exit.INCONCLUSIVE in (sequence_code,) or
                       check.verdict == "INCONCLUSIVE" else Exit.FAIL))
    final = {
        "schema": "qemu-memory-persistence/final/1",
        "campaign_nonce": nonce,
        "pre_q2_manifest": pre_seal,
        "pre_q2_manifest_artifact": pre_artifact,
        "source": {"before": source_before, "after": source_after, "unchanged": True},
        "arms": [evidence[a].as_record() for a in ARMS],
        "gate": {"artifact": gate_identity, "freeze": freeze.as_record(),
                 "after_q2": gate_after_q2, "after_check": gate_after_check},
        "analyzer_tool": {"before_freeze": analyzer_before,
                          "before_check": analyzer_before_check,
                          "after_check": analyzer_after},
        "interpreter": interpreter,
        "check": {"analyzer": check.as_record(),
                  "stdout": file_identity(root / "check" / "check.stdout.json"),
                  "exit": file_identity(root / "check" / "check.exit")},
        "sequence": state.as_record(),
        "sequence_verdict": {"code": sequence_code.name, "exit": int(sequence_code),
                             "reason": sequence_reason},
        "analyzer_verdict": check.verdict,
        "campaign_verdict": {"code": aggregate.name, "exit": int(aggregate),
                             "reason": ("sequence and analyzer both PASS"
                                        if aggregate is Exit.PASS else
                                        f"sequence={sequence_code.name} "
                                        f"analyzer={check.verdict}")},
        "scope": pre_q2["scope"],
    }
    final_seal = seal_manifest(root, final, name="campaign-manifest.json")
    return {"root": str(root), "pre_q2": pre_seal, "final": final_seal,
            "sequence_verdict": sequence_code.name,
            "analyzer_verdict": check.verdict,
            "campaign_verdict": aggregate.name}



#: A live campaign must be asked for explicitly and confirmed, because it
#: derives clones, drives a guest and writes evidence. Absent this exact token
#: the runner refuses rather than defaulting into a run.
LIVE_CONFIRMATION = "i-have-preregistered-this-campaign"


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=__doc__.splitlines()[0],
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--print-plan", action="store_true",
                        help="emit the fixed arm/epoch/step plan as JSON and exit")
    parser.add_argument("--dry-run", action="store_true",
                        help="report exactly what a live run would do, creating "
                             "no tree, no clone, and launching nothing")
    parser.add_argument("--campaign-root", type=Path,
                        help="fresh directory that will own every artifact")
    parser.add_argument("--source", type=Path,
                        help="immutable source medium S; never attached, only cloned from")
    parser.add_argument("--qemu-rig", type=Path,
                        help="path to qemu-rig.sh (must support --qmp and QEMU_DISK_DERIVE)")
    parser.add_argument("--nonce", help="campaign nonce bound into every frame receipt")
    parser.add_argument("--confirm", default="",
                        help=f"must be {LIVE_CONFIRMATION!r} to run a live campaign")
    return parser


def plan_payload() -> dict:
    return {"arms": [a.value for a in ARMS],
            "expected_epochs": {a.value: n for a, n in EXPECTED_EPOCHS.items()},
            "total_epochs": TOTAL_EPOCHS,
            "order": [f"{a.value}:{e}" for a, e in CampaignState.ORDER],
            "plan": {f"{a.value}:{e}": [s.value for s in steps]
                     for (a, e), steps in PLAN.items()}}


def dry_run_payload(args) -> dict:
    """Describe the intended campaign without touching anything.

    Deliberately reports only what can be known without acting: it does not stat
    the source, create the tree, derive a clone, or launch QEMU.
    """
    return {
        "mode": "dry-run",
        "campaign_root": str(args.campaign_root) if args.campaign_root else None,
        "source": str(args.source) if args.source else None,
        "qemu_rig": str(args.qemu_rig) if args.qemu_rig else None,
        "nonce": args.nonce,
        "would_create": {"tree_dirs": list(TREE_DIRS),
                         "raw_endpoints": list(RAW_ENDPOINTS)},
        "would_run": plan_payload(),
        "analyzer": str(ANALYZER),
        "guarantees": [
            "no clone is derived and no QEMU is launched by --dry-run",
            "Q1a and Q1b derive independently from S; neither touches the setting",
            "the gate is frozen and the pre-Q2 manifest sealed before the Q2 tree exists",
            "Q2 derives from S directly, never from a Q1 disk",
            "there is no Q3, no refreeze, and no outcome-dependent rerun",
        ],
    }


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.print_plan:
        json.dump(plan_payload(), sys.stdout, indent=2, sort_keys=True)
        sys.stdout.write("\n")
        return int(Exit.PASS)

    if args.dry_run:
        json.dump(dry_run_payload(args), sys.stdout, indent=2, sort_keys=True)
        sys.stdout.write("\n")
        return int(Exit.PASS)

    missing = [name for name in ("campaign_root", "source", "qemu_rig", "nonce")
               if getattr(args, name) is None]
    if missing:
        parser.error("a live campaign requires " + ", ".join(
            "--" + name.replace("_", "-") for name in missing))
    if args.confirm != LIVE_CONFIRMATION:
        parser.error(
            "a live campaign derives clones, drives a guest and writes evidence; "
            f"pass --confirm {LIVE_CONFIRMATION} to run one")

    # The live path is implemented above as reviewed units -- tree creation,
    # immutable publication, the analyzer freeze/check contract and the ordered
    # state machine -- but wiring them to a real QEMU is a separate authorization
    # and has not been given. Refuse loudly rather than half-run.
    parser.error(
        "live campaign execution is not enabled in this build; "
        "use --print-plan or --dry-run")
    return int(Exit.INPUT)


if __name__ == "__main__":
    raise SystemExit(main())
