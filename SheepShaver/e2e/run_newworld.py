#!/usr/bin/env python3
"""NewWorld visual lifecycle: ISO media -> Finder pixels -> Cuda powerdown -> timing JSON."""
from __future__ import annotations

import argparse
import datetime as dt
import functools
import hashlib
import json
import math
import os
import queue
import re
import shlex
import shutil
import signal
import socket
import stat
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
import uuid
from contextlib import ExitStack, contextmanager
from contextvars import ContextVar
from dataclasses import dataclass
from pathlib import Path
from typing import BinaryIO, Callable, Iterator

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from sheeplib import baseline as baseline_mod  # noqa: E402
from sheeplib import lifecycle as lifecycle_mod  # noqa: E402
from sheeplib import profiles as profiles_mod  # noqa: E402

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import (fast_path, finder_presentation, guest_clock, hle_span, native_nvram, newworld,
                   observe, phase_profile, runner, session, shutdown_wait, system_alert, vm_policy,
                   work_count)
from sse2e.rpc import METHOD_MOUSE_GRAB, RpcClient, RpcError, socket_path_from_log
from sse2e.session import (
    CONSOLE_TRANSPORT_ENV,
    GUEST_HIDE_WINDOW_ENV,
    HOST_EXCLUSIVE_PLUMBING_ENV,
    HOST_EXCLUSIVE_ROOT,
    HostExclusiveError,
    HostExclusiveLease,
    LifecycleLeaseError,
    LifecycleLeaseExited,
    LifecycleLeaseGuard,
    LifecycleLeaseIdentity,
    LifecycleLeaseNotPublished,
    OutputReader,
    _describe_consumers,
    _host_processes,
    _interval_process_cpu,
    _is_descendant,
    _is_emulator_process,
    _is_lease_exiting,
    _lease_binary_matches,
    _lease_number,
    _lease_path_is_regular_slot_file,
    _lease_rundir_is_this_slot,
    _own_wrapper_holds_host_lease,
    _parse_ps_cpu_time,
    _pid_is_ancestor,
    _thermal_snapshot,
    _top_other_consumers,
    apply_host_exclusive_verdict,
    attach_console,
    final_artifact_refusal,
    hide_window_overlay,
    host_exclusive_claim_qualified,
    host_exclusive_contamination_reason,
    host_exclusive_evidence,
    lifecycle_lease_identity,
    ns_boot_lock_blocks_exclusive,
    observer_claim_qualified,
    resolve_console_transport,
    revalidate_lifecycle_lease,
    stop_unbound_relay,
    wait_for_emulator_pid,
    wait_for_launch,
    wait_for_lifecycle_lease,
    wait_for_socket,
    wait_for_text,
    without_console_transport_request,
    without_hide_window_request,
)
from sse2e.vnc import Vnc


@dataclass
class AdmittedBootLog:
    """Hold the file opened in the run directory admitted by the live lease."""

    directory: Path
    directory_fd: int
    stream: BinaryIO

    @classmethod
    def open(cls, directory: Path, custody: ExitStack) -> AdmittedBootLog:
        # The wrapper redirects stdout before exec. By the time the lease
        # authenticates the emulator binary, its regular boot.log exists.
        directory_fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
        custody.callback(os.close, directory_fd)
        named = os.stat("boot.log", dir_fd=directory_fd, follow_symlinks=False)
        fd = os.open("boot.log", os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=directory_fd)
        custody.callback(os.close, fd)
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or not os.path.samestat(named, info):
            raise OSError("boot.log is not a private regular file")
        stream = custody.enter_context(open(fd, "rb", closefd=False))
        return cls(directory, directory_fd, stream)

    def snapshot(self) -> bytes:
        # Reading the held descriptor prevents pathname replacement from
        # substituting another guest's bytes. Refuse changes during collection.
        before = os.fstat(self.stream.fileno())
        data = self.stream.read()
        after = os.fstat(self.stream.fileno())
        named = os.stat("boot.log", dir_fd=self.directory_fd, follow_symlinks=False)
        if (not os.path.samestat(after, named) or after.st_nlink != 1
                or not os.path.samestat(os.fstat(self.directory_fd),
                                        self.directory.stat(follow_symlinks=False))
                or before.st_size != len(data) or after.st_size != len(data)
                or before.st_mtime_ns != after.st_mtime_ns or before.st_ctime_ns != after.st_ctime_ns):
            raise OSError("admitted boot.log changed during collection")
        return data


class RelayExitEvidence(session.SlotRunner):
    """Reuse the slot exit checks for a relay launched and drained by a runner."""

    def __init__(self, proc: subprocess.Popen[str], reader: OutputReader,
                 guard: LifecycleLeaseGuard):
        # Use the already admitted guard and its existing stdout drain. Opening
        # another reader or rediscovering the lease could lose the exit record.
        self.proc = proc
        self.guard = guard
        self.run_dir = guard.identity.run_dir
        self.reader = reader
        self._thread = reader.thread
        self.settle_timeout = session.slot_teardown_settle_s()

    def wrapper_text(self) -> str:
        return self.reader.text()


HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
SHEEP = SHEEPSHAVER / "tools" / "sheep"
# Default to the supported product medium: universal Mac OS 9.2.2 with its own v02.28 ROM
# (baseline newworld-922-v0228). The 9.2.1/v02.27 `newworld-e2e` scene stays reachable with
# --profile newworld-e2e, and remains the only scene --wait-finder-scene/
# --qualify-finder-presentation are calibrated for (sse2e/finder_presentation.py).
PROFILE = "newworld-e2e-v0228"
BASELINES_DIR = SHEEPSHAVER / "tools" / "baselines"
AB_SCHEDULE_3 = ("off", "on", "on", "off", "off", "on")
# Observer cost needs equal exposure to both adjacent-pair orders.  AB/BA/BA/AB
# cancels a first-order monotonic drift: two pairs see OFF first and two see ON
# first.  The older 3+3 AB/BA/AB schedule has no such balance and can turn an
# otherwise steady thermal trend into a measured observer effect.
OBSERVER_SCHEDULE_4 = ("off", "on", "on", "off", "on", "off", "off", "on")
OBSERVER_CALIBRATION_MAX_PERCENT = 5.0
AB_SCHEDULE_CONTROL = ("off", "on")
UNSET_ENV_VALUE = "__UNSET__"
ENV_NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
TIMING_OBSERVER_GATES = {
    "NS_BOOT_PHASES",
    "NS_E2E_CHAIN_OWNER_PROFILE",
    "NS_JIT_INVALIDATION_PROFILE",
    "NS_JIT_INTERRUPT_LOG",
    "NS_JIT_PROFILE",
    "NS_NM_TRACE",
    # #3175: holds no dispatch observer bit, but it reads guest memory at every guest idle, and
    # that cost is unmeasured, so a timing arm must not carry it either.
    "NS_NM_QUEUE",
}
TELEMETRY_PREFIXES = {
    "chain_pool": "[JIT-CHAIN] recorded=",
    "invalidation": "[JIT-INVALIDATION-PROFILE] ranges=",
    "jit_profile": "[JIT-RUN-PROFILE]",
    "jit_profile_overflow": "  [WARN: slot table full",
}
# Observer perturbation is a narrower claim than treatment timing. Each admitted
# observer names both its liveness row and target sampling contract, preventing a
# green ON arm from meaning merely "the environment variable was present".
OBSERVER_MEASUREMENTS = {
    "NS_JIT_PROFILE": {
        "telemetry_key": "jit_profile",
        "overflow_telemetry_key": "jit_profile_overflow",
        "sampling_contract": {
            "generated": "one native counter increment at every generated block-body entry",
            "dispatch": ("one map/count update plus two host-clock reads around every "
                         "dispatcher-entered native block"),
            "fallback": "one map/count update at every interpreter fallback",
            "compile": "slot lookup and instruction classification for every compiled block",
        },
        "default_on_value": "1",
    },
}
CLOCK_QUALIFY_TIMEOUT = 20.0
BOOT_PHASE_ORDER = (
    "machine_setup_complete",
    "jit_initialized",
    "trampoline_entry",
    "dr68k_first_instruction",
    "atadisk_getdevconfig_call",
    "startlib_primary_acceptance",
    "boot_volume_read_request",
    "boot_volume_mount_continuation",
    "sysv_identified",
    "finder_first_idle",
    "finder_settled",
)
BOOT_PHASE_RE = re.compile(
    r"^\[BOOT-PHASE\] name=(?P<name>[a-z0-9_]+) "
    r"monotonic_ns=(?P<monotonic_ns>[0-9]+)$",
)
BOOT_PHASE_PLATFORM_RE = re.compile(
    r"^\[BOOT-PHASE-PLATFORM\] "
    r"start=(?P<start>[a-z0-9_]+) stop=(?P<stop>[a-z0-9_]+) "
    r"json=(?P<json>\{.*\})$",
)
BOOT_PHASE_ATA_FIELDS = (
    "mmioReads", "mmioWrites", "identifyCommands", "initParamsCommands",
    "readCommands", "writeCommands", "sectorsRead", "sectorsWritten",
    "timingReads", "timingWrites",
)


NEWCLASSIC_GUEST_CLOCK_NA = {
    "status": "N/A",
    "reason": "newclassic profile uses host PseudoKernel Ticks, not NanoKernel DEC ownership",
}


def profile_requires_guest_clock_qualification(profile: str) -> bool:
    """Only NewWorld NanoKernel profiles claim DEC-backed OWNER=guest Ticks;
    the #2851 newclassic-iso-922 witness runs host PseudoKernel Ticks (dec=0,
    owner=host) and does not arm NS_GUEST_CLOCK_TRACE=1. Keep every other
    profile strictly fail-closed."""
    return profile != "newclassic-iso-922"


def wait_for_qualified_guest_clock(
    path: Path, proc: subprocess.Popen[str], timeout: float = CLOCK_QUALIFY_TIMEOUT,
    guard: LifecycleLeaseGuard | None = None,
) -> tuple[guest_clock.Qualification, float | None]:
    """Wait boundedly for the required post-handoff interval before shutdown."""
    deadline = time.monotonic() + timeout
    while True:
        if proc.poll() is not None:
            text = (guard.read_text(path, require_live=False) if guard is not None else
                    (path.read_text(errors="replace") if path.exists() else ""))
            clock = guest_clock.qualify(
                text, require_guest_owner=True, require_timescale_one=True,
            )
            return clock, None
        text = guard.read_text(path) if guard is not None else (
            path.read_text(errors="replace") if path.exists() else "")
        clock = guest_clock.qualify(
            text, require_guest_owner=True, require_timescale_one=True,
        )
        if clock.valid:
            return clock, time.monotonic()
        if time.monotonic() >= deadline:
            return clock, None
        time.sleep(0.2)


# ── The guest OS a run must prove is a property of the PROFILE, not of this file (#974) ──
# The harness used to carry per-profile tables of the expected `[SYSV] osVersion=` marker,
# the expected ROM cutover record, the medium asset, and the baseline contract path.  Four
# tables, each naming the same handful of 9.2.x profiles, so a 9.0.4 or 9.1 boot that reached
# Finder would have been reported FAIL by our own gate.  Each is now DERIVED from a
# declaration that already existed: the profile's EXPECT= (guest System + cutover record) and
# the baseline contract's own `profile`/`source_media_asset` fields.  Strictness is unchanged:
# the derived expectation is the profile's exact literal, and a profile that declares nothing
# is refused rather than passed.


@functools.lru_cache(maxsize=None)
def profile_lifecycle(profile: str) -> lifecycle_mod.ProfileLifecycle | None:
    """The guest-OS contract `profile` declares, or None if it declares none/does not exist."""
    try:
        return lifecycle_mod.for_profile(profile)
    except (lifecycle_mod.LifecycleContractError, profiles_mod.ProfileError):
        return None


@functools.lru_cache(maxsize=1)
def baseline_contract_index() -> dict[str, Path]:
    """profile name -> committed baseline contract, indexed from the contracts themselves.

    Only the `profile` key is read here; the contract itself is still loaded and fully
    validated by whoever consumes it.
    """
    index: dict[str, Path] = {}
    for path in sorted(BASELINES_DIR.glob("*.toml")):
        with path.open("rb") as source:
            declared = tomllib.load(source).get("profile")
        if not isinstance(declared, str) or not declared.strip():
            raise baseline_mod.BaselineError(f"baseline contract {path} declares no profile")
        declared = declared.strip()
        if declared in index:
            raise baseline_mod.BaselineError(
                f"two baseline contracts claim profile {declared!r}: "
                f"{index[declared]} and {path}")
        index[declared] = path
    return index


def contract_path_for(profile: str) -> Path | None:
    """The baseline contract committed FOR this exact profile, if there is one."""
    return baseline_contract_index().get(profile)


@functools.lru_cache(maxsize=None)
def media_asset_for(profile: str) -> str | None:
    """The medium a profile boots, taken from its (or its nearest ancestor's) baseline.

    A profile without its own baseline contract inherits the medium of the profile it
    INHERITs from, exactly as it inherits that profile's assets -- so the derivation and
    the launch agree by construction instead of by a hand-maintained table.
    """
    path = contract_path_for(profile)
    if path is None:
        try:
            resolved = profiles_mod.resolve_profile(profile)
        except profiles_mod.ProfileError:
            return None
        for ancestor in reversed(resolved.inherits):
            path = contract_path_for(ancestor)
            if path is not None:
                break
    if path is None:
        return None
    return baseline_mod.load_contract(path).source_media_asset


def resolve_iso(profile: str = PROFILE) -> str | None:
    asset = media_asset_for(profile)
    if asset is None:
        return None
    proc = subprocess.run([str(SHEEP), "resolve", asset], cwd=REPO,
                          capture_output=True, text=True)
    return proc.stdout.strip() if proc.returncode == 0 and proc.stdout.strip() else None


def resolve_asset(name: str) -> Path | None:
    proc = subprocess.run([str(SHEEP), "resolve", name], cwd=REPO,
                          capture_output=True, text=True)
    return Path(proc.stdout.strip()).resolve() if proc.returncode == 0 and proc.stdout.strip() else None


def env_cli_args(overlays: list[str]) -> list[str]:
    result: list[str] = []
    for overlay in overlays:
        result.extend(("--env", overlay))
    return result


def env_values(overlays: list[str]) -> dict[str, str]:
    values: dict[str, str] = {}
    for overlay in overlays:
        name, _, value = overlay.partition("=")
        values[name] = value
    return values


def baseline_qualification(overlays: list[str]) -> dict[str, object]:
    """Describe whether the effective launch still matches the release baseline.

    #3451: the measured-run VM pin (``NS_M18_GUEST_VM_OFF=1``, added by pin_measured_vm) is
    baseline-neutral: every release baseline was recorded before #3451, when an unset value
    already meant the hybrid policy, so the pin reproduces that launch rather than deviating
    from it. Only that exact token is exempt; any other value is still a deviation."""
    overlays = [o for o in overlays if o != vm_policy.PIN_HYBRID_ASSIGNMENT]
    if not overlays:
        return {"baseline_qualification": "qualified", "baseline_deviations": {}}
    return {
        "baseline_qualification": "non_qualifying",
        "baseline_deviations": {"explicit_env_overlays": list(overlays)},
    }


def timing_observer_conflicts(overlays: list[str]) -> list[str]:
    """Observer gates are forbidden in timing mode, even when explicitly set to 0."""
    explicit = env_values(overlays)
    conflicts = []
    for name in sorted(TIMING_OBSERVER_GATES):
        if name in explicit:
            conflicts.append(f"{name}={explicit[name]} (explicit)")
        elif name in os.environ:
            conflicts.append(f"{name}={os.environ[name]} (ambient)")
    return conflicts


def normalized_resolved_profile(resolved: str, treatment_gate: str) -> str:
    """Remove only transient binary location and the named A/B gate from resolution."""
    normalized: list[str] = []
    for line in resolved.splitlines():
        if line.startswith("binary="):
            continue
        if line.startswith("env="):
            tokens = line.partition("=")[2].split()
            tokens = [token for token in tokens
                      if token.partition("=")[0] != treatment_gate]
            line = "env=" + " ".join(tokens)
        normalized.append(line)
    return "\n".join(normalized)


def normalized_scenario_components(scenario: dict[str, object], resolved: str,
                                   treatment_gate: str = "",
                                   treatment_pref: str = "") -> dict[str, object]:
    """Comparable workload identity excluding only arm gate and binary path."""
    components = {
        name: value for name, value in scenario.items()
        if name not in {"key", "profile_sha256"}
    }
    if treatment_pref:
        prefs = components.get("command_line_prefs", [])
        if isinstance(prefs, list):
            components["command_line_prefs"] = [
                value for value in prefs
                if str(value).partition("=")[0] != treatment_pref
            ]
    normalized = normalized_resolved_profile(resolved, treatment_gate)
    components["normalized_profile_sha256"] = hashlib.sha256(
        normalized.encode()).hexdigest()
    return components


def file_sha256(path: Path) -> dict[str, object]:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        while chunk := source.read(1024 * 1024):
            digest.update(chunk)
    return {
        "path": str(path.resolve()),
        "size": path.stat().st_size,
        "sha256": digest.hexdigest(),
    }


def scenario_and_binary_for(profile: str, media: Path,
                            overlays: list[str], binary_override: Path | None = None,
                            command_prefs: list[str] | None = None,
                            ) -> tuple[dict[str, object], Path, str]:
    command = [str(SHEEPSHAVER / "tools" / "ss-slot-boot.sh"),
               "--print-resolved", "--profile", profile]
    child_overlays = [
        item for item in overlays if item.partition("=")[0] != "NS_CONSOLE_OWNER_PID"
    ]
    command.extend(env_cli_args(child_overlays))
    if binary_override is not None:
        command.extend(("--binary", str(binary_override.resolve())))
    proc = subprocess.run(
        command,
        cwd=REPO, capture_output=True, text=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"profile '{profile}' did not resolve for scenario identity")
    prefs_line = next((line for line in proc.stdout.splitlines() if line.startswith("prefs=")), "")
    prefs_value = prefs_line.partition("=")[2]
    prefs = (REPO / prefs_value).resolve() if prefs_value else None
    if prefs is None or not prefs.is_file():
        raise RuntimeError(f"profile '{profile}' did not resolve a prefs template")
    binary_line = next((line for line in proc.stdout.splitlines()
                        if line.startswith("binary=")), "")
    binary_value = binary_line.partition("=")[2]
    binary = Path(binary_value).expanduser() if binary_value else None
    if binary is None or not binary.is_absolute():
        binary = (REPO / binary_value).resolve() if binary_value else None
    if binary is None or not binary.is_file():
        raise RuntimeError(f"profile '{profile}' did not resolve an emulator binary")
    assets_line = next((line for line in proc.stdout.splitlines()
                        if line.startswith("assets=")), "")
    rom_assets = [name for name in assets_line.partition("=")[2].split()
                  if name.startswith("rom-newworld")]
    if len(rom_assets) != 1:
        raise RuntimeError(
            f"profile '{profile}' must resolve exactly one NewWorld ROM identity asset")
    scenario = newworld.scenario_identity(
        profile, media, proc.stdout, prefs,
        rom=resolve_asset(rom_assets[0]),
        trampoline=(resolve_asset("trampoline-elf")
                    if "trampoline-elf" in assets_line.partition("=")[2].split() else None),
    )
    if command_prefs:
        components = {name: value for name, value in scenario.items() if name != "key"}
        components["command_line_prefs"] = list(command_prefs)
        encoded = json.dumps(components, sort_keys=True, separators=(",", ":")).encode()
        scenario = {"key": hashlib.sha256(encoded).hexdigest()[:16], **components}
    return scenario, binary.resolve(), proc.stdout


def resolve_launch_binary(environ: dict[str, str] | None = None) -> Path:
    """Resolve the exact binary path that `sheep boot` will inherit and launch."""
    source = os.environ if environ is None else environ
    binary = Path(source.get("NS_SLOT_BINARY", str(baseline_mod.DEFAULT_BINARY))).expanduser()
    if not binary.is_absolute():
        binary = REPO / binary
    return binary.resolve()


_EXECUTABLE_MAGICS = (
    b"\x7fELF",
    b"\xfe\xed\xfa\xce",
    b"\xce\xfa\xed\xfe",
    b"\xfe\xed\xfa\xcf",
    b"\xcf\xfa\xed\xfe",
    b"\xca\xfe\xba\xbe",
    b"\xbe\xba\xfe\xca",
)


def binary_supports_vnc(binary: Path) -> bool | None:
    """Return whether *binary* links libvncserver, or None if linkage could not be probed."""
    try:
        with binary.open("rb") as handle:
            magic = handle.read(4)
    except OSError:
        return None
    if magic not in _EXECUTABLE_MAGICS:
        return None
    tool = "otool" if sys.platform == "darwin" else "ldd"
    cmd = [tool, "-L", str(binary)] if tool == "otool" else [tool, str(binary)]
    try:
        completed = subprocess.run(cmd, check=False, capture_output=True, text=True, timeout=5.0)
    except (OSError, subprocess.SubprocessError, TypeError, AttributeError):
        return None
    if completed.returncode != 0 or not isinstance(getattr(completed, "stdout", None), str):
        return None
    return "libvncserver" in completed.stdout.lower()


def _prefs_disable_vnc(prefs: list[str] | None) -> bool:
    for item in prefs or ():
        name, sep, value = item.partition("=")
        if sep and name == "vncserver" and value.strip().lower() in {"false", "0", "no", "off"}:
            return True
    return False


def resolve_newworld_console_transport(
    args: argparse.Namespace,
    binary: Path,
    environ: dict[str, str] | None = None,
) -> str:
    """Select the Finder capture/pointer transport for `run_newworld.py`.

    Explicit `--console-transport` or `NS_E2E_CONSOLE_TRANSPORT` wins; otherwise
    defaults to `shm` (VNC is opt-in and ignored on `--without-vnc` binaries).
    """
    explicit = getattr(args, "console_transport", None)
    if explicit is not None:
        return resolve_console_transport(explicit, environ={})
    source = os.environ if environ is None else environ
    raw_env = source.get(CONSOLE_TRANSPORT_ENV)
    if raw_env is not None and raw_env.strip():
        return resolve_console_transport(None, environ=source)
    if _prefs_disable_vnc(getattr(args, "pref", None)):
        return "shm"
    if binary_supports_vnc(binary) is False:
        return "shm"
    return "shm"


def baseline_environment(environ: dict[str, str] | None = None) -> dict[str, str]:
    """Return ambient launch inputs without an active lease's own plumbing.

    Baseline evidence must still reject arbitrary ambient NS_* controls.  The
    outer host-exclusive lease is different: it installs these three variables
    as an inseparable internal tuple after admission so slot launchers inherit
    the token and lifecycle results can read the isolation evidence.  Their
    values do not select guest inputs and are recorded separately in
    `host_exclusive`; passing them to the release-baseline validator makes every
    properly leased run reject itself before launching an arm.

    Strip only a complete, live, self-consistent tuple: the root must contain
    the active lock, its token must match exactly, its evidence path must be the
    canonical file under that lock, and its recorded owner must still exist and
    own the current runner process through the host process tree.
    Partial, forged, stale, or mismatched bindings remain visible to the
    validator and fail closed as unexpected ambient controls.
    """
    # #3672: NS_E2E_HIDE_WINDOW is consumed by consume_hide_window() (a recorded overlay, or a
    # refusal on a measured run) before this check, so it is not an ambient control here.
    measured = without_hide_window_request(os.environ if environ is None else environ)
    raw_transport = measured.get(CONSOLE_TRANSPORT_ENV)
    if raw_transport is not None and raw_transport.strip():
        try:
            resolve_console_transport(None, environ=measured)
        except ValueError:
            pass
        else:
            measured = without_console_transport_request(measured)
    valid_lease = False
    if all(measured.get(name) for name in HOST_EXCLUSIVE_PLUMBING_ENV):
        try:
            root = Path(measured["NS_HOST_EXCLUSIVE_ROOT"]).expanduser().resolve()
            evidence = Path(measured["NS_HOST_EXCLUSIVE_EVIDENCE"]).expanduser().resolve()
            token = measured["NS_HOST_EXCLUSIVE_TOKEN"]
            lock = root / "lock"
            valid_binding = False
            owner = 0
            if lock.is_dir():
                # Legacy mkdir layout (unit fixtures and mixed checkouts).
                expected_evidence = (lock / "evidence.json").resolve()
                owner = int((lock / "owner_pid").read_text().strip())
                recorded_token = (lock / "token").read_text().strip()
                valid_binding = (
                    owner > 0 and token == recorded_token and
                    token.startswith(f"{owner}-") and
                    evidence == expected_evidence and
                    HostExclusiveLease._pid_alive(owner)
                )
            elif "-" in token and token.split("-", 1)[0].isdigit():
                # Unified flock layout (#39): #3021-hardened read of holders/<owner>.token.
                owner = int(token.split("-", 1)[0])
                holders_dir = root / "holders"
                expected_evidence = (holders_dir / f"{owner}.evidence.json").resolve()
                rfd = session.ns_flock.open_trusted_root(root, create=False, shared_sticky=True)
                try:
                    hfd = session.ns_flock.open_sub_dir(rfd, "holders", create=False, shared_sticky=True)
                    try:
                        recorded_token = session.ns_flock.read_safe_entry(hfd, f"{owner}.token").strip()
                    finally:
                        os.close(hfd)
                finally:
                    os.close(rfd)
                valid_binding = (
                    owner > 0 and token == recorded_token and
                    evidence == expected_evidence and
                    HostExclusiveLease._pid_alive(owner)
                )
            if valid_binding:
                current = os.getpid()
                valid_lease = current == owner or _is_descendant(
                    current, owner, _host_processes())
        except (HostExclusiveError, OSError, ValueError):
            valid_lease = False
    if valid_lease:
        for name in HOST_EXCLUSIVE_PLUMBING_ENV:
            measured.pop(name, None)
        if measured.get("NS_BOOT_ADMITTED") == "exclusive":
            measured.pop("NS_BOOT_ADMITTED", None)
    return measured


def consume_hide_window(args: argparse.Namespace) -> None:
    """Turn the host's NS_E2E_HIDE_WINDOW=1 into a recorded NS_SDL_HIDE_WINDOW=1 overlay (#3672).

    WHY: since #3658 only SlotRunner lanes honoured the request, and this runner's release
    baseline refused it as an ambient control, so `make e2e`, e2e-audio-922 and every other
    baseline lane aborted before booting when an agent followed the standing hide rule. Same
    rule as SlotRunner (sse2e.session.hide_window_overlay): a measured run (measured_run:
    timing, A/B, observer, calibration, host-exclusive) refuses it, because hidden and visible
    timing rows are not comparable; a functional run gets the overlay in args.env, so launch
    provenance, `env_overlays` and `baseline_deviations` in timing.json and the emulator's
    `[WINDOW] intent ... source=NS_SDL_HIDE_WINDOW=1` line in boot.log all record it.
    Idempotent: a repeated or native-NVRAM child that inherits both the request and the
    overlay adds nothing. The request itself is then stripped from the baseline check
    (baseline_environment) and the emulator child's environment (PK-14 parity)."""
    owned = env_values(args.env).get(GUEST_HIDE_WINDOW_ENV)
    overlay = hide_window_overlay(measured=measured_run(args), owned=owned)
    if overlay is not None:
        args.env.append(overlay)


def baseline_guest_os_error(profile: str,
                            contract: baseline_mod.BaselineContract) -> str | None:
    """Refuse a baseline whose declared guest OS contradicts the profile's own System.

    `guest_os` used to be free text nobody cross-checked, so a baseline could claim
    "Mac OS 9.2.1" while its profile asserted a different System.  The name is now
    derived from the profile's declared osVersion by a rule (BCD), not looked up.
    """
    lifecycle = profile_lifecycle(profile)
    if lifecycle is None:
        return (f"profile {profile!r} declares no expected guest System, so baseline "
                f"{contract.id!r} cannot claim one")
    if contract.guest_os != lifecycle.guest_os:
        return (f"baseline {contract.id!r} declares guest_os {contract.guest_os!r} but "
                f"profile {profile!r} expects {lifecycle.sysv_marker!r} "
                f"({lifecycle.guest_os})")
    return None


def prepare_baseline_manifest(output: Path, media: Path, profile: str,
                              existing: Path | None = None,
                              binary: Path | None = None) -> tuple[Path, dict[str, object]]:
    """Create evidence or re-measure a batch child's exact launch identity before reuse."""
    contract_path = contract_path_for(profile)
    contract = (baseline_mod.load_contract(contract_path) if contract_path is not None
                else baseline_mod.load_contract())
    launch_binary = (binary or resolve_launch_binary()).resolve()
    measured_env = baseline_environment()
    if measured_env.get("NS_SLOT_BINARY"):
        measured_env["NS_SLOT_BINARY"] = str(launch_binary)
    if profile != contract.profile:
        raise baseline_mod.BaselineError(
            f"profile {profile!r} is not the committed baseline profile {contract.profile!r}")
    error = baseline_guest_os_error(profile, contract)
    if error is not None:
        raise baseline_mod.BaselineError(error)
    if existing is not None:
        path = existing.resolve()
        try:
            evidence = json.loads(path.read_text())
        except (OSError, json.JSONDecodeError) as exc:
            raise baseline_mod.BaselineError(f"cannot read batch baseline evidence {path}: {exc}")
        baseline_mod.validate_evidence(
            evidence, contract, binary_path=launch_binary, source_media_path=media,
            ambient_env=measured_env)
        return path, evidence

    evidence = baseline_mod.generate_evidence(
        contract, binary_path=launch_binary, source_media_path=media,
        ambient_env=measured_env)
    baseline_mod.write_evidence(output, evidence)
    return output.resolve(), evidence


def missing_lifecycle_markers(evidence: dict[str, object], *observations: str,
                              excluded: frozenset[str] = frozenset()) -> list[str]:
    """Return contract markers absent from the complete guest-log/wrapper observation set."""
    baseline = evidence.get("baseline")
    markers = baseline.get("lifecycle_markers") if isinstance(baseline, dict) else None
    if not isinstance(markers, list) or not all(isinstance(marker, str) for marker in markers):
        raise baseline_mod.BaselineError("baseline evidence has invalid lifecycle markers")
    combined = "\n".join(observations)
    return [marker for marker in markers if marker not in excluded and marker not in combined]


def restart_cycle_contract_error(log_text: str, cycles: int = 2) -> str | None:
    """Fail closed unless a same-PID log proves repeated NewWorld restart cycles."""
    if cycles < 2:
        return "restart acceptance requires at least two cycles"
    lines = log_text.splitlines()
    for marker in ("[SYSV]", "[BOOT]", "[READY]"):
        if sum(line.startswith(marker) for line in lines) < cycles:
            return f"fewer than {cycles} {marker} lifecycle markers"
    if sum("authentic guest RESET acknowledged" in line for line in lines) < cycles:
        return "missing authentic RESET acknowledgement for every cycle"
    if "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete." not in log_text:
        return "missing final authentic POWERDOWN"
    if "[DUMP-DONE]" not in log_text:
        return "missing final DUMP-DONE"
    if "TIMED_OUT=1" in log_text:
        return "restart run timed out"
    return None


def restart_gate_refusal_error(log_text: str, profile: str, enabled: bool) -> str | None:
    """Validate that RESET is ignored when the lifecycle gate is unavailable."""
    accepted = "authentic guest RESET acknowledged" in log_text
    if not enabled or profile != "newworld":
        return "RESET was accepted while restart gate/profile was disabled" if accepted else None
    return None if accepted else "enabled NewWorld restart run never acknowledged RESET"


def ready_sysv_error(boot_text: str, profile: str = PROFILE) -> str | None:
    """A settled `[READY]` is only a pass with the profile's exact declared System.

    The expectation is the profile's own literal, so a 9.0.4 or 9.1 profile can express
    its pass; it is still an EXACT match, so a 9.2.1 run under a 9.0.4 profile (or the
    reverse) fails, and a profile that declares no System fails rather than passing.
    """
    lifecycle = profile_lifecycle(profile)
    if lifecycle is None:
        return (f"profile {profile!r} declares no expected [SYSV] System, so no [READY] "
                f"can be accepted for it")
    if lifecycle.sysv_marker not in boot_text:
        return (f"[READY] appeared without the profile's exact [SYSV] evidence "
                f"({lifecycle.sysv_marker})")
    return None


# The lifecycle criterion checked `[input] mouse capture=ON/OFF source=rpc` -- that the host
# window can grab and release the pointer -- and never that host motion MOVES the guest cursor.
# Those are different claims. #988's frozen pointer reproduced interactively on a profile whose
# automated runs were passing 5/5, because every one of them exercised capture and none of them
# moved anything. This closes that gap.
POINTER_CENSUS_RE = re.compile(
    r"MTemp x=\[(-?\d+)\.\.(-?\d+)\] y=\[(-?\d+)\.\.(-?\d+)\] (MOVED|FROZEN)")
POINTER_DELIVERY_RE = re.compile(r"\[MOTION\] n=(\d+) valid=(\d+)")
# The grabbed (relative) and ungrabbed (absolute) paths report delivery differently, and the
# harness drives the ABSOLUTE one over VNC -- so keying only on the grabbed line would make this
# gate return INCONCLUSIVE on every run it actually performs, which reads like a pass.
# Both wordings of the absolute summary must match, or the gate misreports WHY it refused.
# The healthy line reads "... over 7 valid samples"; the starved one reads "... guest cursor
# NEVER OBSERVED (0 valid samples; the guest-cursor feed never published ...)". Matching only
# the first made a run whose trace WAS enabled report "NS_INPUT_MOTION_TRACE unset" -- an
# instrument lying about its own reason, which is the failure this whole gate exists to prevent.
POINTER_ABSOLUTE_RE = re.compile(
    r"\[MOTION\] absolute path: sent .*?(\d+) valid samples")
# Corners and both diagonals, every leg far wider than the emulator's 64 px CLM_MOVED_SPAN,
# so no subset of a successful sweep could be satisfied by a boot-time settle.
POINTER_SWEEP_TARGETS = ((120, 90), (500, 120), (300, 300), (80, 380), (520, 340), (200, 60))
POINTER_SWEEP_MIN = 4


def sweep_pointer(vnc, targets=POINTER_SWEEP_TARGETS, settle: float = 0.9,
                  action=None) -> int:
    """Move the guest pointer across the screen; return how many targets were delivered.

    Returns a count rather than raising so the caller can distinguish "the sweep could not
    run" from "the sweep ran and the guest ignored it" -- the same distinction
    `pointer_motion_error` preserves, and the one #988 kept losing.
    """
    delivered = 0
    for (x, y) in targets:
        try:
            move = lambda: vnc.move(x, y, settle=settle)
            (action(move) if action is not None else move())
            delivered += 1
        except LifecycleLeaseError:
            # Identity loss is a harness refusal, never partial pointer data.
            raise
        except Exception:  # noqa: BLE001 -- a partial sweep is data, not an abort
            continue
    return delivered


def pointer_motion_error(boot_text: str, *, required: bool = True) -> str | None:
    """Did delivered host pointer motion actually move the guest cursor?

    **Two-sided by construction, and that is the whole point.** The emulator's cursor
    census prints FROZEN whenever nothing was delivered, so a FROZEN reading on its own
    cannot tell a real defect from an instrument that was never exercised -- #988 lost a
    control run to exactly that, printing FROZEN for a profile with no VNC listener it had
    injected nothing through. So this refuses to return *any* verdict unless the same run
    also proves host delivery, and it reports the two failures distinctly:

    - census absent                      -> INCONCLUSIVE (trace off, or died before atexit)
    - census present, nothing delivered  -> INCONCLUSIVE (the instrument never ran)
    - delivered, guest FROZEN            -> FAIL, the defect
    - delivered, guest MOVED             -> pass

    The emulator owns the MOVED/FROZEN decision and requires a span wider than any boot
    settle (`CLM_MOVED_SPAN`, 64 px), so the boot-time (0,0)->(15,15) convergence cannot be
    mistaken for a sweep. This deliberately does not re-derive that threshold.
    """
    if not required:
        return None
    if "[CURSOR-LM] NO VALID SAMPLES" in boot_text:
        return ("pointer verification INCONCLUSIVE: guest low memory was never readable, "
                "so the cursor census drew no conclusion")
    # LAST, never first. The tracer prints a running census every few thousand samples, and the
    # early ones necessarily read FROZEN because the sweep has not happened yet. Taking the first
    # match makes a healthy run fail -- measured, not theorised: it produced a false FROZEN
    # verdict on a run whose atexit census said "BOTH MOVED -- the OS cursor layer is live".
    censuses = POINTER_CENSUS_RE.findall(boot_text)
    if not censuses:
        return ("pointer verification INCONCLUSIVE: no cursor census in the log "
                "(NS_M18_CURSOR_LOWMEM_TRACE unset, or the run ended before its atexit report)")
    census = censuses[-1]
    grabbed = POINTER_DELIVERY_RE.search(boot_text)
    absolute = POINTER_ABSOLUTE_RE.search(boot_text)
    if grabbed is None and absolute is None:
        return ("pointer verification INCONCLUSIVE: no [MOTION] delivery record, so the census "
                "reading cannot be attributed (NS_INPUT_MOTION_TRACE unset)")
    seen = int(grabbed.group(1)) if grabbed else 0
    valid = max(int(grabbed.group(2)) if grabbed else 0,
                int(absolute.group(1)) if absolute else 0)
    if valid <= 0:
        if absolute is not None and "NEVER OBSERVED" in boot_text:
            return ("pointer verification INCONCLUSIVE: the host sent absolute motion but the "
                    "guest-cursor feed never published, so nothing was delivered to measure "
                    "against (on 9.0.4/9.1 this is the mousebus=auto->USB dead-pointer path: "
                    "USB never configures and passive absolute motion does not trigger the ADB "
                    "fallback -- pin mousebus adb)")
        return (f"pointer verification INCONCLUSIVE: {seen} motion events seen but "
                f"0 valid, so nothing was delivered to measure against")
    if census[4] == "MOVED":
        return None
    return (f"host delivered {valid} valid motion events but the guest cursor stayed FROZEN "
            f"(MTemp x=[{census[0]}..{census[1]}] y=[{census[2]}..{census[3]}])")


def rom_cutover_contract_error(log_text: str, profile: str = PROFILE) -> str | None:
    """Require one exclusive cutover commit before guest lifecycle evidence."""
    prefix = "[ROM-COMPAT-CUTOVER]"
    committed = "[ROM-COMPAT-CUTOVER] COMMITTED:"
    cutover_lines = [line for line in log_text.splitlines() if line.startswith(prefix)]
    lifecycle = profile_lifecycle(profile)
    if profile == "newclassic-iso-922":
        if lifecycle is None:
            return f"profile {profile!r} has no lifecycle contract"
        if "[ROM-COMPAT-PARITY]" in log_text:
            return "normal lifecycle unexpectedly armed the legacy parity diagnostic"
        if any(
            not line.startswith("[ROM-COMPAT-CUTOVER] BYPASSED profile=newclassic ")
            for line in cutover_lines
        ) or len(cutover_lines) > 1:
            return "newclassic profile must not emit ROM cutover commit or refusal records"
        positions = [log_text.find(marker) for marker in (
            "[ARCHITECTURE] architecture=newclassic",
            lifecycle.sysv_marker,
            "[PK-SYSV]",
            "[READY] desktop settled",
        )]
        if any(position < 0 for position in positions) or positions != sorted(positions):
            return "newclassic architecture, SYSV, PK-SYSV, and Finder readiness must appear in order"
        return None
    if lifecycle is None or lifecycle.cutover_record is None:
        return f"profile {profile!r} has no exact ROM cutover contract"
    expected, sysv = lifecycle.cutover_record, lifecycle.sysv_marker
    if len(cutover_lines) != 1 or cutover_lines[0] != expected:
        return "expected exactly one canonical profile-ROM cutover COMMITTED record"
    if "[ROM-COMPAT-PARITY]" in log_text:
        return "normal lifecycle unexpectedly armed the legacy parity diagnostic"
    positions = [log_text.find(marker) for marker in (
        committed, sysv, "[READY] desktop settled",
    )]
    if any(position < 0 for position in positions) or positions != sorted(positions):
        return "ROM cutover commit must precede SYSV and Finder readiness"
    return None


def scenario_for(profile: str, media: Path,
                 overlays: list[str] | None = None,
                 binary_override: Path | None = None,
                 command_prefs: list[str] | None = None) -> dict[str, object]:
    scenario, _, _ = scenario_and_binary_for(
        profile, media, overlays or [], binary_override,
        command_prefs=command_prefs)
    return scenario


def extract_telemetry(text: str) -> dict[str, list[str]]:
    lines = text.splitlines()
    return {
        name: [line for line in lines if line.startswith(prefix)]
        for name, prefix in TELEMETRY_PREFIXES.items()
    }


def extract_boot_phases(text: str) -> dict[str, object]:
    """Build a fail-closed timeline from authentic one-shot producers.

    Absolute CLOCK_MONOTONIC values are retained for auditability. Offsets and
    adjacent durations use only those values; a nearby JIT timestamp, guest
    TickCount, or expected phase duration is never substituted.
    """
    rows: list[dict[str, object]] = []
    seen: set[str] = set()
    malformed: list[str] = []
    platform_intervals: list[dict[str, object]] = []
    platform_malformed: list[str] = []
    prior_ns: int | None = None
    first_ns: int | None = None
    for line in text.splitlines():
        if line.startswith("[BOOT-PHASE-PLATFORM]"):
            match = BOOT_PHASE_PLATFORM_RE.fullmatch(line)
            if match is None:
                platform_malformed.append(line)
                continue
            try:
                counters = json.loads(match.group("json"))
            except json.JSONDecodeError:
                platform_malformed.append(line)
                continue
            ata = counters.get("ata") if isinstance(counters, dict) else None
            counter_shape_ok = (
                isinstance(counters, dict) and
                counters.get("coverage") in {
                    "phase-local-ata-cumulative-delta",
                    "phase-local-storage-cumulative-delta",
                } and
                counters.get("frozen") is True and
                counters.get("qualified") is True and
                counters.get("monotonic") is True and
                type(counters.get("guestTicks")) is int and
                counters.get("hostThreadCpuClockValid") is True and
                type(counters.get("hostThreadCpuNs")) is int and
                isinstance(ata, dict) and
                all(type(ata.get(field)) is int and ata[field] >= 0
                    for field in BOOT_PHASE_ATA_FIELDS)
            )
            if not counter_shape_ok:
                platform_malformed.append(line)
                continue
            platform_intervals.append({
                "start": match.group("start"),
                "stop": match.group("stop"),
                "counters": counters,
            })
            continue
        if not line.startswith("[BOOT-PHASE]"):
            continue
        match = BOOT_PHASE_RE.fullmatch(line)
        if match is None:
            malformed.append(line)
            continue
        name = match.group("name")
        monotonic_ns = int(match.group("monotonic_ns"))
        if name in seen or (prior_ns is not None and monotonic_ns < prior_ns):
            malformed.append(line)
            continue
        seen.add(name)
        first_ns = monotonic_ns if first_ns is None else first_ns
        rows.append({
            "name": name,
            "monotonic_ns": monotonic_ns,
            "offset_seconds": round((monotonic_ns - first_ns) / 1_000_000_000, 6),
            "adjacent_seconds": None if prior_ns is None else
                round((monotonic_ns - prior_ns) / 1_000_000_000, 6),
        })
        prior_ns = monotonic_ns

    expected_positions = {name: index for index, name in enumerate(BOOT_PHASE_ORDER)}
    known = [str(row["name"]) for row in rows if row["name"] in expected_positions]
    reordered = any(
        expected_positions[left] >= expected_positions[right]
        for left, right in zip(known, known[1:])
    )
    missing = [name for name in BOOT_PHASE_ORDER if name not in seen]
    platform_ok = (
        len(platform_intervals) == 1 and
        platform_intervals[0]["start"] == "boot_volume_mount_continuation" and
        platform_intervals[0]["stop"] == "sysv_identified" and
        not platform_malformed
    )
    if malformed or reordered:
        status = "INCONCLUSIVE"
        reason = "duplicate, malformed, non-monotonic, or reordered phase markers"
    elif missing:
        status = "UNMEASURED"
        reason = "authentic producers are not yet available for every required phase"
    else:
        status = "COMPLETE"
        reason = "all required authentic phase producers were ordered"
    return {
        "coverage": "host-monotonic-authentic-producers",
        "status": status,
        "reason": reason,
        "milestones": rows,
        "missing": missing,
        "malformed": malformed,
        "platform_status": ("COMPLETE" if platform_ok else
                            "INCONCLUSIVE" if platform_malformed or len(platform_intervals) > 1
                            else "UNMEASURED"),
        "platform_intervals": platform_intervals,
        "platform_malformed": platform_malformed,
    }


def reconcile_boot_phases(phases: dict[str, object], launch_clock_ns: int,
                          ready_clock_ns: int) -> dict[str, object]:
    """Reconcile emulator markers with the harness's polled READY interval.

    The emulator and Python monotonic clocks share the host CLOCK_MONOTONIC
    domain. The two edge terms stay explicit: wrapper-launch observation to
    machine setup, and the <=poll-cadence delay from marker emission to harness
    observation. This prevents either edge from being blamed on guest work.
    """
    milestones = phases.get("milestones")
    if not isinstance(milestones, list) or not milestones:
        return {"status": "UNMEASURED", "reason": "no phase endpoints"}
    first = milestones[0]
    last = milestones[-1]
    if (not isinstance(first, dict) or not isinstance(last, dict) or
            first.get("name") != BOOT_PHASE_ORDER[0] or
            last.get("name") != BOOT_PHASE_ORDER[-1]):
        return {"status": "UNMEASURED", "reason": "canonical phase endpoints missing"}
    first_ns = int(first["monotonic_ns"])
    last_ns = int(last["monotonic_ns"])
    launch_to_setup = (first_ns - launch_clock_ns) / 1_000_000_000
    phase_span = (last_ns - first_ns) / 1_000_000_000
    ready_poll_lag = (ready_clock_ns - last_ns) / 1_000_000_000
    observed = (ready_clock_ns - launch_clock_ns) / 1_000_000_000
    reconstructed = launch_to_setup + phase_span + ready_poll_lag
    error = abs(reconstructed - observed)
    tolerance = 0.002  # representation/rounding only; polling lag is an explicit term
    ordered_edges = launch_to_setup >= -tolerance and ready_poll_lag >= -tolerance
    return {
        "status": "PASS" if ordered_edges and error <= tolerance else "INCONCLUSIVE",
        "reason": ("explicit launch/setup and READY-poll edges reconcile"
                   if ordered_edges and error <= tolerance else
                   "phase endpoints do not reconcile with harness monotonic time"),
        "launch_to_machine_setup_seconds": round(launch_to_setup, 6),
        "machine_setup_to_ready_marker_seconds": round(phase_span, 6),
        "ready_marker_to_poll_observation_seconds": round(ready_poll_lag, 6),
        "reconstructed_launch_to_ready_seconds": round(reconstructed, 6),
        "observed_launch_to_ready_seconds": round(observed, 6),
        "absolute_error_seconds": round(error, 6),
        "tolerance_seconds": tolerance,
    }


def capture_finder_scene(vnc, artifact_dir: Path, deadline: float,
                         guard: LifecycleLeaseGuard, receipt: dict) -> tuple[Path, Path]:
    """Wait for two consecutive canonical frames within the existing boot budget.

    READY proves non-modal Finder, not that its windows/icons have painted.
    Keep every attempt: this waits for the unchanged oracle, never repairs the
    guest or substitutes a reference image. Lease loss remains a non-scored
    refusal, and a capture/assessment finishing after the deadline cannot pass.
    """
    attempts = receipt.setdefault("attempts", [])
    previous = None
    while time.monotonic() < deadline:
        guard.verify()
        path = artifact_dir / f"finder-readiness-{len(attempts) + 1:03d}.png"
        guard.action(lambda: vnc.capture(str(path)))
        assessment = guard.action(lambda: finder_presentation.assess_finder_presentation(path))
        frame = guard.action(lambda: newworld.assess_frame(path))
        distance = (guard.action(lambda: newworld.stable_frame_distance(previous, path))
                    if previous is not None else None)
        within_budget = time.monotonic() < deadline
        attempts.append({"path": str(path), "presentation": assessment.to_dict(),
                         "frame": frame.to_dict(), "stable_phash_distance": distance,
                         "within_boot_deadline": within_budget})
        if not within_budget:
            break
        if assessment.ok and frame.ok:
            if previous is not None and distance <= 12:
                first = artifact_dir / "01-finder.png"
                second = artifact_dir / "02-finder-stable.png"
                guard.action(lambda: shutil.copyfile(previous, first))
                guard.action(lambda: shutil.copyfile(path, second))
                if time.monotonic() >= deadline:
                    break
                receipt["status"] = "PASS"
                return first, second
            previous = path
        else:
            previous = None
        time.sleep(min(1.0, max(0.0, deadline - time.monotonic())))
    guard.verify()
    receipt["status"] = "FAIL"
    raise TimeoutError("canonical Finder scene did not qualify before the boot deadline")


def child_run_command(args: argparse.Namespace, media: str, artifact_dir: Path,
                      overlays: list[str], arm: str | None = None,
                      baseline_manifest: Path | None = None,
                      binary: Path | None = None,
                      command_prefs: list[str] | None = None) -> list[str]:
    command = [
        sys.executable, str(Path(__file__).resolve()),
        "--profile", args.profile,
        "--media", media,
        "--boot-timeout", str(args.boot_timeout),
        "--shutdown-timeout", str(args.shutdown_timeout),
        "--runs", "1",
        "--artifact-dir", str(artifact_dir),
    ]
    child_overlays = [
        item for item in overlays if item.partition("=")[0] != "NS_CONSOLE_OWNER_PID"
    ]
    command.extend(env_cli_args(child_overlays))
    for flag in ("wait_finder_scene", "qualify_finder_presentation", "skip_mouse_capture_rpc", "verify_pointer"):
        if getattr(args, flag, False):
            command.append("--" + flag.replace("_", "-"))
    settle = getattr(args, "pre_shutdown_settle", 0.0)
    if settle > 0:
        command.extend(("--pre-shutdown-settle", str(settle)))
    alert_mode = getattr(args, "system_alert", system_alert.DEFAULT_MODE)
    if alert_mode != system_alert.DEFAULT_MODE:
        command.extend(("--system-alert", alert_mode))
    nm_reader = getattr(args, "nm_reader", "auto")
    if nm_reader != "auto":
        command.extend(("--nm-reader", nm_reader))
    if getattr(args, "slot_exclusive", False):
        command.append("--slot-exclusive")
    console_transport = getattr(args, "console_transport", None)
    if console_transport:
        command.extend(("--console-transport", console_transport))
    for pref in (getattr(args, "pref", []) if command_prefs is None else command_prefs):
        command.extend(("--pref", pref))
    if baseline_manifest is not None:
        command.extend(("--baseline-manifest", str(baseline_manifest)))
    if binary is not None:
        command.extend(("--binary", str(binary)))
    # Each repeated child wraps itself, so every run boots a fresh private device.
    command.extend(("--native-nvram", getattr(args, "native_nvram", "off")))
    if arm:
        if getattr(args, "ab_env", None) == "NS_M18_GUEST_VM_OFF" and not any(
                item.startswith("NS_M18_GUEST_VM_OFF=") for item in overlays):
            command.append("--vm-treatment-unset")
        command.extend(("--arm-label", arm, "--measurement-kind", args.ab_kind))
    return command


def measured_run(args: argparse.Namespace) -> bool:
    """A/B, observer, calibration, host-exclusive or timing runs: baselines recorded without
    functional-only additions (native NVRAM, the NM tracer), so those additions stay off."""
    return bool(args.ab_env or args.ab_pref or args.observer_campaign or args.aa_calibration
                or args.host_exclusive or args.arm_label
                or args.measurement_kind in {"timing", "observer", "observer-work"})


def arm_nm_reader(args: argparse.Namespace) -> None:
    """Resolve ``args.nm_reader`` and append the reader's overlay on a functional run.

    #3175: on the 9.2.2 (`*-v0228`) profiles `make e2e` runs, the reader is NS_NM_QUEUE: it
    reads the guest's Notification Manager queue at the shutdown request, holds no dispatch
    observer bit, and so leaves the JIT fast path live. NS_NM_TRACE held bit NM_TRACE and ran
    the whole boot on the C dispatcher (`[JIT-FASTPATH] state=OFF`, about twice the host work).
    The one question this runner asks -- an alert still posted at the request -- is the queue's
    contents at that moment; a notification installed and removed before the request was not
    outstanding under the trace either (scan_nm drops it on its remove). Other profiles keep the
    trace (system_alert.resolve_reader says why). An explicit overlay of the same name wins.
    Measured runs arm nothing, as before (measured_run)."""
    requested = getattr(args, "nm_reader", "auto")
    # An explicit `--env NS_NM_TRACE=<on>` is a request for the trace. Under `auto` it must also
    # choose the judge, or the run would arm both readers, lose the fast path to the trace and
    # still be scored from the queue: the caller's reader silently overridden.
    if requested == "auto" and any(
            o.partition("=")[0] == system_alert.NM_TRACE_ENV.partition("=")[0]
            and o.partition("=")[2] not in ("", "0") for o in args.env):
        requested = "trace"
    args.nm_reader = system_alert.resolve_reader(requested, args.profile)
    if measured_run(args):
        return
    for overlay in system_alert.reader_env(
            getattr(args, "system_alert", system_alert.DEFAULT_MODE), args.nm_reader):
        name = overlay.partition("=")[0]
        if not any(o.partition("=")[0] == name for o in args.env):
            args.env.append(overlay)


def pin_measured_vm(args: argparse.Namespace) -> None:
    """#3451: pin the explicit hybrid VM policy on every measured run (measured_run).

    WHY: timing, A/B, observer and calibration runs are compared against baselines recorded
    with the hybrid policy. Since #3451 an unset NS_M18_GUEST_VM_OFF boots the 256 MiB
    exact-v02.28 Coherent profiles (`*-v0228`) VM-on, which would silently move those numbers.
    Functional runs follow the default and are not pinned. An explicit overlay of the same
    name, or an A/B whose gate IS NS_M18_GUEST_VM_OFF, wins: the pin never overrides a
    declared VM arm. Not established: that the pin changes anything on an out-of-scope profile
    (v02.27 newworld-e2e is hybrid by default either way); it is added there too so the rule
    does not depend on the profile."""
    if not measured_run(args) or getattr(args, "vm_treatment_unset", False):
        return
    name = vm_policy.PIN_HYBRID_ASSIGNMENT.partition("=")[0]
    if args.ab_env == name or any(o.partition("=")[0] == name for o in args.env):
        return
    if not vm_policy.profile_sets_vm(getattr(args, "profile", PROFILE)):
        args.env.append(vm_policy.PIN_HYBRID_ASSIGNMENT)


def resolve_native_mode(args: argparse.Namespace) -> str:
    """`auto` = on for a functional run of a `*-v0228` profile, off otherwise.

    Why the narrow rule: the engine admits only the exact v02.28 ROM, and timing, A/B and
    observer runs share history/baselines recorded with the wire off, so turning it on there
    would silently move those baselines. An explicit `on` outside that scope is refused.
    """
    measured = measured_run(args)
    v0228 = args.profile.endswith("-v0228")
    if args.native_nvram == "auto":
        return "on" if v0228 and not measured else "off"
    if args.native_nvram == "on" and (measured or not v0228):
        raise ValueError("--native-nvram on needs a functional (non-A/B, non-timing) run of a "
                         "*-v0228 profile")
    return args.native_nvram


def expected_arm_label(args: argparse.Namespace) -> str | None:
    if not args.arm_label:
        return None
    if not args.measurement_kind:
        return None
    return f"newworld-ab-{args.measurement_kind}-{args.arm_label}"


def validate_launch_provenance(launch: dict[str, str], args: argparse.Namespace,
                               binary_path: Path) -> str:
    launch_binary = launch.get("binary")
    if not launch_binary:
        return "slot launch provenance omitted the emulator binary"
    if Path(launch_binary).resolve() != binary_path.resolve():
        return "slot launch binary differed from the preflight-resolved binary"
    if getattr(args, "slot_exclusive", False) and launch.get("host_exclusive") not in {"acquired", "inherited"}:
        return "functional slot launch omitted exclusive ownership receipt"
    launch_env = launch.get("env", "").split()
    missing_overlays = [overlay for overlay in args.env if overlay not in launch_env]
    if missing_overlays:
        return ("slot launch provenance omitted explicit env overlay(s): " +
                ", ".join(missing_overlays))
    try:
        launch_args = shlex.split(launch.get("args", ""))
    except ValueError:
        return "slot launch provenance contains malformed command-line arguments"
    for pref in args.pref:
        name, _, value = pref.partition("=")
        try:
            index = launch_args.index(f"--{name}")
        except ValueError:
            return f"slot launch provenance omitted command-line preference {name}"
        if index + 1 >= len(launch_args) or launch_args[index + 1] != value:
            return f"slot launch provenance recorded the wrong value for preference {name}"
    label = expected_arm_label(args)
    if args.arm_label and not label:
        return "A/B child omitted its measurement kind"
    if label and launch.get("label") != label:
        return "slot launch provenance omitted the A/B measurement/arm label"
    return ""


def boot_command(args: argparse.Namespace, media: Path,
                 emulator_args: list[str] | tuple[str, ...] = (),
                 *, console_transport: str = "vnc") -> list[str]:
    wrapper_timeout = int(args.boot_timeout + args.shutdown_timeout + 30)
    command = [str(SHEEP), "boot", "--profile", args.profile, "--media", str(media),
               "--timeout", str(wrapper_timeout)]
    env = list(args.env)
    if console_transport != "vnc":
        # Bind each launched emulator to THIS runner process's PID rather than
        # mutating args.env (which would leak parent PIDs into A/B scenario checks).
        for item in (f"NS_CONSOLE_OWNER_PID={os.getpid()}", "NS_CONSOLE_MANAGED=1"):
            key = item.split("=", 1)[0]
            if not any(existing.split("=", 1)[0] == key for existing in env):
                env.append(item)
    if getattr(args, "verify_pointer", False):
        # Both traces are required, and for different halves of the verdict: the cursor
        # census supplies the guest-side reading, the motion trace supplies the proof of
        # delivery without which that reading means nothing. Adding only one would let the
        # gate return INCONCLUSIVE forever, which reads like a pass to a tired reviewer.
        for gate in ("NS_M18_CURSOR_LOWMEM_TRACE=1", "NS_INPUT_MOTION_TRACE=1"):
            if not any(item.split("=", 1)[0] == gate.split("=", 1)[0] for item in env):
                env.append(gate)
    command.extend(env_cli_args(env))
    # #3741: a harness launch; ss-slot-boot defaults host clipboard sharing off for it.
    slot_args: list[str] = [TEST_BOOT_ARG]
    if getattr(args, "host_exclusive", False) or getattr(args, "slot_exclusive", False):
        # Functional slot-only runs acquire ownership here without a CPU
        # ceiling. This serializes guests, not performance measurements.
        # For benchmark runs HostExclusiveLease owns outer admission/census, but ss-slot-boot
        # records inherited ownership only when this explicit slot argument
        # enters acquire_host_exclusive().  Without it the child merely waits on
        # the parent lock and writes host_exclusive=off, splitting the two
        # provenance records.  Keep it before the inner preference separator.
        slot_args.append("--exclusive")
    if args.arm_label:
        # Everything after `--` is passed through by `sheep` to ss-slot-boot.sh.
        # This makes the arm durable in the live slot lease as well as timing.json.
        label = expected_arm_label(args)
        if not label:
            raise ValueError("A/B child requires a measurement kind")
        slot_args.extend(("--label", label))
    if args.pref or emulator_args:
        # A second `--` ends ss-slot-boot options. SheepShaver's ordinary
        # command-line preference parser then applies these values after the
        # prefs file, exercising the same supported interface as a frontend.
        slot_args.append("--")
        for pref in args.pref:
            name, _, value = pref.partition("=")
            slot_args.extend((f"--{name}", value))
        # The native NVRAM handoff (--nvram-*) is read by the engine's launch owner from the
        # same emulator argv; `sheep` validates it and keeps its FD across the relay.
        slot_args.extend(emulator_args)
    if slot_args:
        command.extend(("--", *slot_args))
    return command


@dataclass
class TimingPublication:
    directory: Path
    result: dict[str, object] | None = None


_timing_publication: ContextVar[TimingPublication | None] = ContextVar(
    "newworld_timing_publication", default=None)


@contextmanager
def capture_timing_publication(artifact_dir: Path) -> Iterator[TimingPublication]:
    """Observe this in-process invocation's successful publication to one directory."""
    publication = TimingPublication(artifact_dir.resolve())
    token = _timing_publication.set(publication)
    try:
        yield publication
    finally:
        _timing_publication.reset(token)


def write_json_artifact(path: Path, data: dict[str, object]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    # A failed write must leave an earlier complete verdict readable. Stage on
    # the same filesystem so readers see one complete JSON object at a time.
    with tempfile.TemporaryDirectory(dir=path.parent, prefix=f".{path.stem}-") as staging:
        pending = Path(staging) / path.name
        pending.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n")
        pending.replace(path)


def write_result(artifact_dir: Path, data: dict[str, object]) -> None:
    publication = _timing_publication.get()
    write_json_artifact(artifact_dir / "timing.json", data)
    if publication is not None and artifact_dir.resolve() == publication.directory:
        publication.result = dict(data)


def publish_timing_result(artifact_dir: Path, result: dict[str, object], code: int,
                          *, announce: bool = True, label: str = "summary") -> int:
    path = artifact_dir / "timing.json"
    try:
        write_result(artifact_dir, result)
    except OSError as exc:
        evidence = "batch summary" if label == "summary" else "timing result"
        print(f"could not publish {evidence} for this run at {path}: {exc}",
              file=sys.stderr, flush=True)
        # A failed publication cannot turn a known guest failure into a
        # harness exit. A passing measurement still needs its summary.
        if code == 0:
            result.update(verdict="INCONCLUSIVE", reason=f"{evidence} could not be published")
            return 4
    else:
        if not announce:
            return code
        print(f"{label}: {path}", flush=True)
    return code


def qualify_vm_result(result: dict, verdict: str, reason: str, code: int,
                      owned_log: str | None, resolved: str, *,
                      vm_treatment_unset: bool = False) -> tuple[str, str, int]:
    """Score only the current child, after the lifecycle and provenance judges."""
    if verdict != "PASS" or not result["profile"].startswith("newworld-"):
        return verdict, reason, code
    fields = dict(line.split("=", 1) for line in resolved.splitlines() if "=" in line)
    if "rom-newworld-922" not in fields.get("assets", "").split():
        return verdict, reason, code
    if owned_log is None:
        return "INCONCLUSIVE", "missing owned boot.log for VM policy", 4

    # Restart has its own lifecycle runner. A single-boot result cannot combine
    # a policy before RESET with state or shadow receipts from the next cycle.
    if "authentic guest RESET acknowledged" in owned_log:
        return "INCONCLUSIVE", "unexpected guest RESET during single-boot VM qualification", 4
    env = env_values(fields.get("env", "").split())
    value = env.get("NS_M18_GUEST_VM_OFF", "")
    expect = None
    if value:
        # ns_guest_vm_decide treats any nonempty value beginning with 0 as guest-controlled.
        expect = vm_policy.GUEST_CONTROLLED if value.startswith("0") else vm_policy.HYBRID
    # The installer CD can skip StartVM entirely (#3459). This runner has no
    # installed-disk Memory preference witness, even when a medium is hashed.
    failures = vm_policy.policy_failures(owned_log, expect=expect, disk_asks_for_vm=None)
    evidence = vm_policy.read(owned_log)
    result["vm_policy"] = evidence.to_dict()
    if vm_treatment_unset:
        # ns_guest_vm_decide emits both in-scope and out-of-scope defaults.
        # An explicit override can select the same policy and even print its
        # hypothetical default_here. Only the decision source identifies this arm.
        if value or not evidence.by_default:
            failures.append("unset VM treatment expected a default decision, "
                            f"got source={evidence.policy_source}")
    elif value:
        # ns_guest_vm_decide formats the requested value with %.16s. Match the
        # emitted bytes, including replacement decoding if the cut splits UTF-8.
        printed_value = os.fsencode(value)[:16].decode("utf-8", errors="replace")
        expected_source = f"NS_M18_GUEST_VM_OFF={printed_value}"
        if evidence.policy_source != expected_source:
            failures.append(f"explicit VM treatment expected source={expected_source}, "
                            f"got source={evidence.policy_source}")

    if failures:
        return "FAIL", "VM policy qualification failed: " + "; ".join(failures), 3
    return verdict, reason, code


def qualify_lifecycle_result(
    result: dict[str, object], verdict: str, reason: str, code: int, *,
    evidence: dict[str, object] | None = None,
) -> tuple[str, str, int]:
    qualified = apply_host_exclusive_verdict(result, verdict, reason, code, evidence=evidence)
    if code == 1 and qualified[2] != 1:
        # Host conditions can void a timing claim after a bound guest exit has
        # already been established. Keep the refusal with that failure.
        result["host_exclusive_refusal"] = qualified[1]
        return verdict, reason, code
    return qualified


def read_timing_result(path: Path) -> dict[str, object]:
    result = json.loads(path.read_text())
    if not isinstance(result, dict):
        raise ValueError(f"{path} does not contain a timing object")
    return result


def child_proved_guest_exit(code: int, child: dict[str, object], nonce: str) -> bool:
    # Python can also exit 1 on an uncaught error. The bytes containing the
    # verdict must carry this invocation's nonce, even if its path is replaced.
    return (code == 1 and child.get("verdict") == "FAIL"
            and isinstance(child.get("slot_outcome"), dict)
            and child.get("result_nonce") == nonce)


def run_repeated(args: argparse.Namespace) -> int:
    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    # Children run with cwd=HERE, which differs from a caller launched in the
    # repository root. Canonicalize once so both worlds read and write the same
    # timing files instead of silently producing an empty parent summary.
    batch_dir = (args.artifact_dir or
                 HERE / "artifacts" / f"newworld-batch-{stamp}").expanduser().resolve()
    batch_dir.mkdir(parents=True, exist_ok=True)
    media = args.media or resolve_iso(args.profile)
    if not media:
        summary = {"schema_version": 1, "verdict": "INCONCLUSIVE", "runs": args.runs,
                   "reason": "profile media asset did not resolve"}
        publish_timing_result(batch_dir, summary, 4)
        print("INCONCLUSIVE: profile media asset did not resolve; run `tools/sheep doctor`", flush=True)
        return 4

    launch_binary = (args.binary or resolve_launch_binary()).expanduser().resolve()
    try:
        baseline_path, baseline_evidence = prepare_baseline_manifest(
            batch_dir / "baseline-manifest.json", Path(media).expanduser().resolve(), args.profile,
            args.baseline_manifest, launch_binary)
    except (baseline_mod.BaselineError, OSError) as exc:
        summary = {"schema_version": 1, "verdict": "INCONCLUSIVE", "runs": args.runs,
                   "reason": f"baseline evidence failed: {exc}"}
        publish_timing_result(batch_dir, summary, 4)
        print(f"INCONCLUSIVE: baseline evidence failed: {exc}", flush=True)
        return 4

    results: list[dict[str, object]] = []
    codes: list[int] = []
    timing_refusals: dict[str, str] = {}
    guest_exit = False
    for index in range(1, args.runs + 1):
        run_dir = batch_dir / f"run-{index:02d}"
        cmd = child_run_command(
            args, media, run_dir, args.env, args.arm_label,
            baseline_path, launch_binary)
        timing = run_dir / "timing.json"
        nonce = uuid.uuid4().hex
        cmd.extend(("--result-nonce", nonce))
        print(f"\n=== NewWorld repeat {index}/{args.runs} ===", flush=True)
        code = subprocess.run(cmd, cwd=HERE, env=os.environ).returncode
        codes.append(code)
        if timing.exists():
            try:
                child = read_timing_result(timing)
            except (OSError, ValueError) as exc:
                timing_refusals[str(timing)] = str(exc)
                continue
            results.append(child)
            guest_exit |= child_proved_guest_exit(code, child, nonce)

    verdict = "PASS"
    reason = f"all {args.runs} visual lifecycle runs passed"
    code = 0
    if guest_exit:
        verdict, reason, code = "FAIL", "a guest exited during a repeat run", 1
    elif 3 in codes:
        verdict, reason, code = "FAIL", "one or more repeat runs failed", 3
    elif any(value != 0 for value in codes) or len(results) != args.runs:
        verdict, reason, code = "INCONCLUSIVE", "one or more repeat runs were inconclusive", 4

    summary: dict[str, object] = {
        "schema_version": 1,
        "started_at": dt.datetime.now(dt.timezone.utc).isoformat(),
        "verdict": verdict,
        "reason": reason,
        "runs_requested": args.runs,
        "run_exit_codes": codes,
        "artifacts": [str(batch_dir / f"run-{index:02d}" / "timing.json")
                      for index in range(1, args.runs + 1)],
        "baseline_manifest": str(baseline_path),
        "baseline_id": baseline_evidence.get("baseline", {}).get("id"),
        "baseline_contract_sha256": baseline_evidence.get("contract_sha256"),
        **baseline_qualification(args.env),
    }
    if code == 0:
        try:
            summary.update(newworld.summarize_timings(results))
        except ValueError as exc:
            verdict, reason, code = "INCONCLUSIVE", str(exc), 4
            summary["verdict"], summary["reason"] = verdict, reason
    if timing_refusals:
        summary["timing_refusals"] = timing_refusals
    verdict, reason, code = qualify_lifecycle_result(
        summary, verdict, reason, code)
    summary["verdict"], summary["reason"] = verdict, reason
    code = publish_timing_result(batch_dir, summary, code)
    if code == 0:
        timings = summary["timings"]
        assert isinstance(timings, dict)
        launch = timings["host_launch_to_ready"]
        assert isinstance(launch, dict)
        print(f"PASS: {args.runs}-run launch-to-ready median {launch['median']}s "
              f"(MAD {launch['mad']}s, range {launch['min']}..{launch['max']}s)", flush=True)
    else:
        print(f"{summary['verdict']}: {summary['reason']}", flush=True)
    return code


def ab_schedule(runs_per_arm: int, kind: str = "timing") -> tuple[str, ...]:
    if kind == "timing" and runs_per_arm == 3:
        return AB_SCHEDULE_3
    if kind == "observer" and runs_per_arm == 4:
        return OBSERVER_SCHEDULE_4
    if kind == "observer-work" and runs_per_arm >= 1:
        schedule: list[str] = []
        for pair in range(runs_per_arm):
            schedule.extend(("off", "on") if pair % 2 == 0 else ("on", "off"))
        return tuple(schedule)
    if kind == "control" and runs_per_arm == 1:
        return AB_SCHEDULE_CONTROL
    raise ValueError(
        "timing A/B requires 3+3; observer A/B requires 4+4; "
        "observer-work A/B requires >=1; control A/B requires 1+1"
    )


def ab_env_arm_values(args: argparse.Namespace) -> dict[str, str]:
    """Return the exact environment values assigned to the two named arms.

    Most gates are Boolean, so 0/1 remains the command-line default. Some
    experimental selectors are deliberately multi-valued, though: for example,
    JIT invalidation mode 1 indexes only inbound chains while mode 2 also indexes
    block leaders. Collapsing every treatment to value 1 would silently measure
    the wrong mechanism. Keep the familiar OFF/ON arm labels for scheduling, but
    record and launch the caller's exact values at every provenance boundary.
    """
    observer = (
        OBSERVER_MEASUREMENTS.get(args.ab_env or "")
        if args.ab_kind == "observer" else None
    )
    default_off = UNSET_ENV_VALUE if observer else "0"
    default_on = str(observer["default_on_value"]) if observer else "1"
    return {
        "off": args.ab_off_value if args.ab_off_value is not None else default_off,
        "on": args.ab_on_value if args.ab_on_value is not None else default_on,
    }


def ab_arm_overlays(common: list[str], gate: str | None, value: str) -> list[str]:
    """Build one arm without forging "off" as a truthy string value.

    Many diagnostic gates use ordinary getenv presence, so ``NAME=0`` is still
    armed. The explicit sentinel means absence and is recorded in the parent
    summary, but is never forwarded to the emulator.
    """
    if not gate or value == UNSET_ENV_VALUE:
        return list(common)
    return [*common, f"{gate}={value}"]


def binary_key(result: dict[str, object]) -> tuple[int, str] | None:
    identity = result.get("binary_identity")
    if not isinstance(identity, dict):
        return None
    size, sha256 = identity.get("size"), identity.get("sha256")
    if not isinstance(size, int) or not isinstance(sha256, str) or not sha256:
        return None
    return size, sha256


def summarize_ab_arm(results: list[dict[str, object]], artifacts: list[str],
                     exit_codes: list[int], overlays: list[str]) -> dict[str, object]:
    summary: dict[str, object] = {
        "runs": len(results),
        "env": overlays,
        "run_exit_codes": exit_codes,
        "artifacts": artifacts,
        "telemetry": [result.get("telemetry", {}) for result in results],
    }
    summary.update(newworld.summarize_timings(results))
    return summary


def summarize_adjacent_launch_pairs(
        schedule: tuple[str, ...],
        scheduled_results: list[dict[str, object]]) -> dict[str, object]:
    """Describe short-timescale run-to-run noise without inventing a treatment.

    The timing schedule deliberately alternates order in three adjacent pairs:
    OFF/ON, ON/OFF, OFF/ON.  Comparing neighbors reduces exposure to slow host
    drift that can make two independent arm medians look more precise than they
    are.  In A/A calibration the arm names are only schedule positions, so the
    useful observable is the absolute difference as a percentage of each pair's
    mean.  Keep the signed second-minus-first delta too, so reviewers can see
    direction instead of receiving only a flattering aggregate.
    """
    if len(schedule) != len(scheduled_results) or len(schedule) % 2:
        raise ValueError("adjacent-pair summary requires one result per scheduled run")

    pairs: list[dict[str, object]] = []
    absolute_percent_differences: list[float] = []
    for offset in range(0, len(schedule), 2):
        values: list[float] = []
        for result in scheduled_results[offset:offset + 2]:
            host = result.get("host_seconds")
            value = host.get("launch_to_ready") if isinstance(host, dict) else None
            if not isinstance(value, (int, float)):
                raise ValueError("A/A result is missing host launch-to-ready timing")
            values.append(float(value))
        first, second = values
        pair_mean = (first + second) / 2.0
        if pair_mean <= 0:
            raise ValueError("A/A launch-to-ready timing must be positive")
        signed = second - first
        absolute_percent = abs(signed) / pair_mean * 100.0
        absolute_percent_differences.append(absolute_percent)
        pairs.append({
            "runs": [offset + 1, offset + 2],
            "schedule_labels": [schedule[offset], schedule[offset + 1]],
            "launch_to_ready_seconds": [round(first, 3), round(second, 3)],
            "second_minus_first_seconds": round(signed, 3),
            "absolute_difference_seconds": round(abs(signed), 3),
            "absolute_difference_percent_of_pair_mean": round(absolute_percent, 3),
        })

    return {
        "observable": "host_seconds.launch_to_ready",
        "pairing": "adjacent counterbalanced schedule positions",
        "pairs": pairs,
        "median_absolute_difference_percent": round(
            statistics.median(absolute_percent_differences), 3),
        "max_absolute_difference_percent": round(
            max(absolute_percent_differences), 3),
        "interpretation": (
            "observed A/A short-timescale variation; not a treatment effect "
            "or an acceptance threshold"
        ),
    }


def summarize_launch_window_host_load_pairs(
        schedule: tuple[str, ...],
        scheduled_results: list[dict[str, object]]) -> dict[str, object]:
    """Compare unrelated CPU actually observed during adjacent launch windows.

    Busy-host work is admissible only when paired runs saw comparable load. Use
    the robust per-window median and carry the raw sample counts/ranges so the
    campaign's later calibration-derived gate remains independently auditable.
    """
    if len(schedule) != len(scheduled_results) or len(schedule) % 2:
        raise ValueError("host-load summary requires one result per scheduled run")

    windows: list[dict[str, object]] = []
    for result in scheduled_results:
        started_at = result.get("started_at")
        host = result.get("host_seconds")
        evidence = result.get("host_exclusive")
        if not isinstance(started_at, str) or not isinstance(host, dict):
            raise ValueError("host-load result is missing launch-window timing")
        preflight = host.get("preflight_media_to_launch")
        launch = host.get("launch_to_ready")
        samples = evidence.get("runtime_samples") if isinstance(evidence, dict) else None
        if (not isinstance(preflight, (int, float)) or isinstance(preflight, bool) or
                not isinstance(launch, (int, float)) or isinstance(launch, bool) or
                not isinstance(samples, list)):
            raise ValueError("host-load result is missing launch-window CPU evidence")
        try:
            command_at = dt.datetime.fromisoformat(started_at)
        except ValueError as exc:
            raise ValueError("host-load result has an invalid start timestamp") from exc
        launch_at = command_at + dt.timedelta(seconds=float(preflight))
        ready_at = launch_at + dt.timedelta(seconds=float(launch))
        values: list[float] = []
        for sample in samples:
            if not isinstance(sample, dict):
                continue
            sampled_at = sample.get("at")
            other_cpu = sample.get("other_cpu_percent")
            if (not isinstance(sampled_at, str) or
                    not isinstance(other_cpu, (int, float)) or
                    isinstance(other_cpu, bool)):
                continue
            try:
                timestamp = dt.datetime.fromisoformat(sampled_at)
            except ValueError:
                continue
            if launch_at <= timestamp <= ready_at:
                values.append(float(other_cpu))
        if not values:
            raise ValueError("host-load result has no CPU samples in launch-to-ready window")
        windows.append({
            "sample_count": len(values),
            "median_other_cpu_percent": round(statistics.median(values), 3),
            "min_other_cpu_percent": round(min(values), 3),
            "max_other_cpu_percent": round(max(values), 3),
        })

    pairs: list[dict[str, object]] = []
    imbalances: list[float] = []
    for offset in range(0, len(schedule), 2):
        first = float(windows[offset]["median_other_cpu_percent"])
        second = float(windows[offset + 1]["median_other_cpu_percent"])
        imbalance = abs(second - first)
        imbalances.append(imbalance)
        pairs.append({
            "runs": [offset + 1, offset + 2],
            "schedule_labels": [schedule[offset], schedule[offset + 1]],
            "launch_window_load": [windows[offset], windows[offset + 1]],
            "absolute_median_difference_cpu_points": round(imbalance, 3),
        })
    return {
        "observable": "median unrelated host CPU percent during launch-to-READY",
        "pairing": "same adjacent schedule positions as the timing estimator",
        "pairs": pairs,
        "max_absolute_median_difference_cpu_points": round(max(imbalances), 3),
        "interpretation": (
            "background load may be high; A/B pair imbalance must not exceed "
            "the worst same-lease A/A pair imbalance"
        ),
    }


def summarize_treatment_launch_pairs(
        schedule: tuple[str, ...],
        scheduled_results: list[dict[str, object]]) -> dict[str, object]:
    """Report adjacent treatment direction without declaring a practical win.

    A treatment schedule contains one OFF and one ON run in each adjacent pair,
    with order reversed in the middle pair. Normalize every pair back to
    treatment-minus-control so host drift cannot turn schedule order into the
    sign of the reported effect. Threshold/acceptance policy remains outside
    this arithmetic record.
    """
    if len(schedule) != len(scheduled_results) or len(schedule) % 2:
        raise ValueError("treatment-pair summary requires one result per scheduled run")

    pairs: list[dict[str, object]] = []
    effects: list[float] = []
    for offset in range(0, len(schedule), 2):
        labels = schedule[offset:offset + 2]
        if set(labels) != {"off", "on"}:
            raise ValueError("each treatment pair must contain one off and one on run")
        values: dict[str, float] = {}
        ordered: list[float] = []
        for label, result in zip(labels, scheduled_results[offset:offset + 2]):
            host = result.get("host_seconds")
            value = host.get("launch_to_ready") if isinstance(host, dict) else None
            if not isinstance(value, (int, float)):
                raise ValueError("treatment result is missing host launch-to-ready timing")
            values[label] = float(value)
            ordered.append(float(value))
        pair_mean = (values["off"] + values["on"]) / 2.0
        if pair_mean <= 0:
            raise ValueError("treatment launch-to-ready timing must be positive")
        delta = values["on"] - values["off"]
        percent = delta / pair_mean * 100.0
        effects.append(percent)
        pairs.append({
            "runs": [offset + 1, offset + 2],
            "schedule_labels": list(labels),
            "launch_to_ready_seconds": [round(value, 3) for value in ordered],
            "control_seconds": round(values["off"], 3),
            "treatment_seconds": round(values["on"], 3),
            "treatment_minus_control_seconds": round(delta, 3),
            "treatment_minus_control_percent_of_pair_mean": round(percent, 3),
            "treatment_faster": delta < 0,
        })

    return {
        "observable": "host_seconds.launch_to_ready",
        "pairing": "adjacent counterbalanced schedule positions",
        "pairs": pairs,
        "median_treatment_minus_control_percent": round(
            statistics.median(effects), 3),
        "all_pairs_treatment_faster": all(effect < 0 for effect in effects),
        "interpretation": (
            "negative percentages mean treatment was faster; practical-effect "
            "and reproduction gates remain separate"
        ),
    }


def summarize_observer_launch_pairs(
        schedule: tuple[str, ...],
        scheduled_results: list[dict[str, object]]) -> dict[str, object]:
    """Measure observer overhead against the observer-free member of each pair."""
    if len(schedule) != len(scheduled_results) or len(schedule) % 2:
        raise ValueError("observer-pair summary requires one result per scheduled run")

    pairs: list[dict[str, object]] = []
    overheads: list[float] = []
    deltas: list[float] = []
    observer_free_values: list[float] = []
    for offset in range(0, len(schedule), 2):
        labels = schedule[offset:offset + 2]
        if set(labels) != {"off", "on"}:
            raise ValueError("each observer pair must contain one off and one on run")
        values: dict[str, float] = {}
        ordered: list[float] = []
        for label, result in zip(labels, scheduled_results[offset:offset + 2]):
            host = result.get("host_seconds")
            value = host.get("launch_to_ready") if isinstance(host, dict) else None
            if not isinstance(value, (int, float)):
                raise ValueError("observer result is missing host launch-to-ready timing")
            values[label] = float(value)
            ordered.append(float(value))
        if values["off"] <= 0:
            raise ValueError("observer-free launch-to-ready timing must be positive")
        delta = values["on"] - values["off"]
        overhead = delta / values["off"] * 100.0
        deltas.append(delta)
        observer_free_values.append(values["off"])
        overheads.append(overhead)
        pairs.append({
            "runs": [offset + 1, offset + 2],
            "schedule_labels": list(labels),
            "launch_to_ready_seconds": [round(value, 3) for value in ordered],
            "observer_free_seconds": round(values["off"], 3),
            "observer_on_seconds": round(values["on"], 3),
            "observer_minus_free_seconds": round(delta, 3),
            "overhead_percent_of_observer_free": round(overhead, 3),
        })

    median_delta = statistics.median(deltas)
    median_free = statistics.median(observer_free_values)
    return {
        "observable": "host_seconds.launch_to_ready",
        "pairing": "adjacent counterbalanced observer-free/observer-on runs",
        "pairs": pairs,
        # Estimate in seconds first. With two AB and two BA pairs, a linear
        # additive drift contributes +d,+d,-d,-d and cancels exactly. Taking
        # the median of already-normalized percentages would retain a small
        # denominator bias even when the observer effect is zero.
        "median_observer_minus_free_seconds": round(median_delta, 3),
        "median_overhead_percent": round(median_delta / median_free * 100.0, 3),
        "all_pairs_observer_slower": all(overhead > 0 for overhead in overheads),
        "interpretation": (
            "positive percentages mean observation was slower than the untreated "
            "same-binary arm; this is observer cost, not a product treatment claim"
        ),
    }


def summarize_observer_liveness(
        args: argparse.Namespace,
        arm_results: dict[str, list[dict[str, object]]]) -> dict[str, object]:
    """Require the named observer to be absent OFF and visibly live ON."""
    spec = OBSERVER_MEASUREMENTS.get(args.ab_env or "")
    if spec is None:
        raise ValueError("observer comparison has no admitted liveness contract")
    key = str(spec["telemetry_key"])
    overflow_key = str(spec["overflow_telemetry_key"])
    rows: dict[str, list[int]] = {"off": [], "on": []}
    overflow_rows: dict[str, list[int]] = {"off": [], "on": []}
    for arm in ("off", "on"):
        for result in arm_results[arm]:
            telemetry = result.get("telemetry")
            values = telemetry.get(key) if isinstance(telemetry, dict) else None
            rows[arm].append(len(values) if isinstance(values, list) else 0)
            overflow = (
                telemetry.get(overflow_key) if isinstance(telemetry, dict) else None
            )
            overflow_rows[arm].append(
                len(overflow) if isinstance(overflow, list) else 0
            )
    if any(rows["off"]):
        raise ValueError("observer-free arm emitted the named observer liveness row")
    if args.aa_calibration:
        if any(rows["on"]):
            raise ValueError("observer-free A/A arm emitted the named observer liveness row")
    elif not rows["on"] or any(count == 0 for count in rows["on"]):
        raise ValueError("observer-on arm did not emit the named observer liveness row")
    if any(count for arm in overflow_rows.values() for count in arm):
        # The production profiler already reports saturation, but not the exact
        # number of rejected block slots. Treat that unknown as disqualifying;
        # otherwise "every entry" could silently mean only the retained subset.
        raise ValueError("observer profile slot table saturated; dropped count is unknown")
    return {
        "name": args.ab_env,
        "sampling_contract": spec["sampling_contract"],
        "arm_values": ab_env_arm_values(args),
        "telemetry_key": key,
        "liveness_rows_per_run": rows,
        "overflow_telemetry_key": overflow_key,
        "overflow_rows_per_run": overflow_rows,
        "dropped_records_per_run": {
            "off": [0] * len(rows["off"]),
            "on": [0] * len(rows["on"]),
        },
    }


def run_ab(args: argparse.Namespace) -> int:
    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    # A/B children run with cwd=HERE while callers commonly pass a path relative
    # to the repository root. Preserve one absolute coordinate or six valid
    # child results can land elsewhere and be misreported as missing.
    batch_dir = (args.artifact_dir or
                 HERE / "artifacts" / f"newworld-ab-{stamp}").expanduser().resolve()
    batch_dir.mkdir(parents=True, exist_ok=True)
    media = args.media or resolve_iso(args.profile)
    if not media:
        summary = {"schema_version": 1, "mode": "ab", "verdict": "INCONCLUSIVE",
                   "reason": "profile media asset did not resolve"}
        publish_timing_result(batch_dir, summary, 4)
        print("INCONCLUSIVE: profile media asset did not resolve; run `tools/sheep doctor`", flush=True)
        return 4

    media_path = Path(media).expanduser().resolve()
    launch_binary = (args.binary or resolve_launch_binary()).expanduser().resolve()
    try:
        baseline_path, baseline_evidence = prepare_baseline_manifest(
            batch_dir / "baseline-manifest.json", media_path, args.profile,
            args.baseline_manifest, launch_binary)
    except (baseline_mod.BaselineError, OSError) as exc:
        summary = {"schema_version": 1, "mode": "ab", "ab_kind": args.ab_kind,
                   "verdict": "INCONCLUSIVE",
                   "reason": f"baseline evidence failed: {exc}"}
        publish_timing_result(batch_dir, summary, 4)
        print(f"INCONCLUSIVE: baseline evidence failed: {exc}", flush=True)
        return 4

    expected_scenarios: dict[str, dict[str, object]] = {}
    arm_binaries: dict[str, Path] = {}
    arm_binary_identities: dict[str, dict[str, object]] = {}
    normalized_components: dict[str, dict[str, object]] = {}
    env_arm_values = ab_env_arm_values(args)
    try:
        for arm in ("off", "on"):
            value = env_arm_values[arm]
            overlays = ab_arm_overlays(args.env, args.ab_env, value)
            command_prefs = ([*args.pref,
                              f"{args.ab_pref}={'true' if arm == 'on' else 'false'}"]
                             if args.ab_pref else list(args.pref))
            scenario, binary, resolved = scenario_and_binary_for(
                args.profile, media_path, overlays, binary_override=launch_binary,
                command_prefs=command_prefs)
            expected_scenarios[arm] = scenario
            arm_binaries[arm] = binary
            arm_binary_identities[arm] = file_sha256(binary)
            normalized_components[arm] = normalized_scenario_components(
                scenario, resolved, args.ab_env or "", args.ab_pref or "")
        off_binary = arm_binary_identities["off"]
        on_binary = arm_binary_identities["on"]
        if ((off_binary["size"], off_binary["sha256"]) !=
                (on_binary["size"], on_binary["sha256"])):
            raise RuntimeError("OFF and ON profiles did not resolve the same binary identity")
        if normalized_components["off"] != normalized_components["on"]:
            raise RuntimeError(
                "OFF and ON scenarios differ outside the named treatment gate")
        expected_binary = off_binary
    except Exception as exc:
        summary = {"schema_version": 1, "mode": "ab", "ab_kind": args.ab_kind,
                   "verdict": "INCONCLUSIVE",
                   "reason": f"A/B preflight identity failed: {exc}",
                   "expected_scenarios": expected_scenarios,
                   "normalized_scenario_components": normalized_components,
                   "arm_binary_identities": arm_binary_identities}
        publish_timing_result(batch_dir, summary, 4)
        print(f"INCONCLUSIVE: A/B preflight identity failed: {exc}", flush=True)
        return 4

    schedule = ab_schedule(args.runs, args.ab_kind)
    arm_results: dict[str, list[dict[str, object]]] = {"off": [], "on": []}
    arm_codes: dict[str, list[int]] = {"off": [], "on": []}
    arm_artifacts: dict[str, list[str]] = {"off": [], "on": []}
    scheduled_results: list[dict[str, object]] = []
    validation_error = ""
    guest_exit = False

    for index, arm in enumerate(schedule, 1):
        expected_arm_binary = arm_binary_identities[arm]
        binary = arm_binaries[arm]
        try:
            current_binary = file_sha256(binary)
        except Exception as exc:
            validation_error = (
                f"could not verify binary before scheduled run {index} ({arm}): {exc}")
            break
        if ((current_binary["size"], current_binary["sha256"]) !=
                (expected_arm_binary["size"], expected_arm_binary["sha256"])):
            validation_error = f"binary changed before scheduled run {index} ({arm})"
            break
        arm_value = env_arm_values[arm]
        overlays = ab_arm_overlays(args.env, args.ab_env, arm_value)
        command_prefs = ([*args.pref,
                          f"{args.ab_pref}={'true' if arm == 'on' else 'false'}"]
                         if args.ab_pref else list(args.pref))
        run_dir = batch_dir / f"run-{index:02d}-{arm}"
        cmd = child_run_command(
            args, str(media_path), run_dir, overlays, arm,
            baseline_path, launch_binary, command_prefs)
        timing = run_dir / "timing.json"
        nonce = uuid.uuid4().hex
        cmd.extend(("--result-nonce", nonce))
        print(f"\n=== NewWorld A/B {index}/{len(schedule)} arm={arm.upper()} ===", flush=True)
        code = subprocess.run(cmd, cwd=HERE).returncode
        arm_codes[arm].append(code)
        arm_artifacts[arm].append(str(timing))
        if timing.exists():
            try:
                result = read_timing_result(timing)
            except (OSError, ValueError) as exc:
                validation_error = f"could not read A/B run {index} ({arm}) timing: {exc}"
                break
            arm_results[arm].append(result)
            scheduled_results.append(result)
            scenario_matches = result.get("scenario") == expected_scenarios[arm]
            observed_binary = binary_key(result)
            wanted_binary = (expected_binary["size"], expected_binary["sha256"])
            guest_exit |= (scenario_matches and observed_binary == wanted_binary
                           and child_proved_guest_exit(code, result, nonce))
            contamination = host_exclusive_contamination_reason(result)
            if contamination:
                # Lease contamination is durable for the whole bound batch.
                # Later arms cannot repair it, so stop instead of consuming
                # guest boots that are already barred from any claim.
                validation_error = contamination
                break
            if not scenario_matches:
                validation_error = (
                    f"run {index} ({arm}) scenario did not match its exact preflight identity")
                break
            if observed_binary != wanted_binary:
                validation_error = (
                    f"run {index} ({arm}) binary identity {observed_binary!r} "
                    f"did not match {wanted_binary!r}"
                )
                break

    if args.aa_calibration:
        pass_reason = (
            "all counterbalanced A/A lifecycle runs passed; calibration only, "
            "no treatment claim")
    elif args.ab_kind == "timing":
        pass_reason = "all counterbalanced timing A/B lifecycle runs passed"
    elif args.ab_kind == "observer":
        pass_reason = "all counterbalanced observer-perturbation lifecycle runs passed"
    else:
        pass_reason = "both control A/B lifecycle arms passed; no timing claim"
    verdict, reason, code = "PASS", pass_reason, 0
    all_codes = arm_codes["off"] + arm_codes["on"]
    complete = all(len(arm_results[arm]) == args.runs for arm in ("off", "on"))
    if guest_exit:
        verdict, reason, code = "FAIL", "a guest exited during an A/B lifecycle run", 1
    elif validation_error:
        verdict, reason, code = "INCONCLUSIVE", validation_error, 4
    elif 3 in all_codes:
        verdict, reason, code = "FAIL", "one or more A/B lifecycle runs failed", 3
    elif not complete or any(value != 0 for value in all_codes):
        verdict, reason, code = "INCONCLUSIVE", "one or more A/B runs were inconclusive", 4

    summary: dict[str, object] = {
        "schema_version": 1,
        "mode": "ab",
        "ab_kind": args.ab_kind,
        "comparison_kind": (
            "aa_calibration" if args.aa_calibration else
            "observer_perturbation" if args.ab_kind == "observer" else
            "observer_work" if args.ab_kind == "observer-work" else "treatment"
        ),
        "timing_claim": args.ab_kind == "timing" and not args.aa_calibration,
        "performance_claim": args.ab_kind == "timing" and not args.aa_calibration,
        "treatment_claim": args.ab_kind not in {"observer", "observer-work"} and not args.aa_calibration,
        "work_count_claim": False,
        # Promote this only after liveness, pair arithmetic, and host-isolation
        # qualification all pass. Recording the intended comparison as a claim
        # on an inconclusive batch would turn missing evidence into evidence.
        "observer_perturbation_claim": False,
        "started_at": dt.datetime.now(dt.timezone.utc).isoformat(),
        "verdict": verdict,
        "reason": reason,
        "profile": args.profile,
        "expected_scenarios": expected_scenarios,
        "normalized_scenario_components": normalized_components["off"],
        "binary_identity": expected_binary,
        "arm_binary_identities": arm_binary_identities,
        "baseline_manifest": str(baseline_path),
        "baseline_id": baseline_evidence.get("baseline", {}).get("id"),
        "baseline_contract_sha256": baseline_evidence.get("contract_sha256"),
        "baseline_qualification": "non_qualifying",
        "baseline_deviations": {
            "named_gate": ({"kind": "env", "name": args.ab_env,
                            **env_arm_values}
                           if args.ab_env else
                           {"kind": "pref", "name": args.ab_pref,
                            "off": "false", "on": "true"}),
            "common_env_overlays": args.env,
            "common_command_line_prefs": args.pref,
        },
        "gate": ({"kind": "env", "name": args.ab_env,
                  **env_arm_values}
                 if args.ab_env else
                 {"kind": "pref", "name": args.ab_pref,
                  "off": "false", "on": "true"}),
        "common_env": args.env,
        "runs_per_arm": args.runs,
        "schedule": list(schedule),
        "arms": {},
    }
    arms = summary["arms"]
    assert isinstance(arms, dict)
    for arm in ("off", "on"):
        value = env_arm_values[arm]
        arm_env = ab_arm_overlays(args.env, args.ab_env, value)
        arm_prefs = ([*args.pref,
                      f"{args.ab_pref}={'true' if arm == 'on' else 'false'}"]
                     if args.ab_pref else list(args.pref))
        arms[arm] = {
            "runs": len(arm_results[arm]),
            "env": arm_env,
            "command_line_prefs": arm_prefs,
            "run_exit_codes": arm_codes[arm],
            "artifacts": arm_artifacts[arm],
            "telemetry": [result.get("telemetry", {}) for result in arm_results[arm]],
        }
    if complete and code == 0 and args.ab_kind in {"timing", "observer"}:
        try:
            for arm in ("off", "on"):
                value = env_arm_values[arm]
                arms[arm] = summarize_ab_arm(
                    arm_results[arm], arm_artifacts[arm], arm_codes[arm],
                    ab_arm_overlays(args.env, args.ab_env, value),
                )
                assert isinstance(arms[arm], dict)
                arms[arm]["command_line_prefs"] = (
                    [*args.pref,
                     f"{args.ab_pref}={'true' if arm == 'on' else 'false'}"]
                    if args.ab_pref else list(args.pref))
            if args.ab_kind == "observer":
                summary["observer"] = summarize_observer_liveness(args, arm_results)
                summary["host_load_pairs"] = summarize_launch_window_host_load_pairs(
                    schedule, scheduled_results)
            if args.aa_calibration:
                summary["aa_calibration"] = summarize_adjacent_launch_pairs(
                    schedule, scheduled_results)
            elif args.ab_kind == "observer":
                summary["observer_perturbation"] = summarize_observer_launch_pairs(
                    schedule, scheduled_results)
            else:
                summary["treatment_comparison"] = summarize_treatment_launch_pairs(
                    schedule, scheduled_results)
        except ValueError as exc:
            verdict, reason, code = "INCONCLUSIVE", str(exc), 4
            summary["verdict"], summary["reason"] = verdict, reason
    elif complete and code == 0 and args.ab_kind == "observer-work":
        work_records: dict[str, list[dict[str, object]]] = {"off": [], "on": []}
        for arm in ("off", "on"):
            value = env_arm_values[arm]
            arm_env = ab_arm_overlays(args.env, args.ab_env, value)
            arm_prefs = ([*args.pref,
                          f"{args.ab_pref}={'true' if arm == 'on' else 'false'}"]
                         if args.ab_pref else list(args.pref))
            for idx, child_res in enumerate(arm_results[arm]):
                wc = child_res.get("work_counts")
                if not isinstance(wc, dict):
                    artifact_log = Path(arm_artifacts[arm][idx]).with_name("boot.log")
                    if artifact_log.is_file():
                        wc = work_count.collect_boot_work_metrics(
                            artifact_log.read_text(errors="replace"))
                    else:
                        wc = {"fastpath_state": "UNMEASURED"}
                work_records[arm].append(wc)
            arms[arm] = {
                "runs": len(arm_results[arm]),
                "env": arm_env,
                "command_line_prefs": arm_prefs,
                "run_exit_codes": arm_codes[arm],
                "artifacts": arm_artifacts[arm],
                "telemetry": [result.get("telemetry", {}) for result in arm_results[arm]],
                "work_counts": work_records[arm],
            }
            if all(isinstance(r.get("host_seconds"), dict) and "launch_to_ready" in r["host_seconds"]
                   for r in arm_results[arm]):
                arms[arm].update(newworld.summarize_timings(arm_results[arm]))
        work_summary = work_count.summarize_work_ab(work_records, arm_keys=("off", "on"))
        summary["work_counts"] = work_summary
        summary["work_qualified"] = bool(work_summary["qualified"])
        summary["qualification_reasons"] = list(work_summary["reasons"])
        if not work_summary["qualified"]:
            has_off_or_mask = any(
                rec.get("fastpath_state") == "OFF"
                or (isinstance(rec.get("fastpath"), dict)
                    and rec["fastpath"].get("dispatch_observe_mask_zero") is False)
                for arm_list in work_records.values()
                for rec in arm_list
            )
            detail = "; ".join(work_summary["reasons"])
            if has_off_or_mask:
                verdict, reason, code = "FAIL", f"observer-work A/B disqualified: {detail}", 3
            else:
                verdict, reason, code = "INCONCLUSIVE", f"observer-work A/B disqualified: {detail}", 4
        else:
            summary["work_count_claim"] = not args.aa_calibration
    if validation_error:
        summary["comparison_refusal"] = validation_error
    verdict, reason, code = qualify_lifecycle_result(summary, verdict, reason, code)
    # A raw A/B is useful evidence, but cannot be the final claim by itself.
    # run_observer_campaign() binds it to an observer-free same-binary A/A under
    # one lease and owns the only promotion to a perturbation claim.
    summary["observer_perturbation_claim"] = False
    summary["verdict"], summary["reason"] = verdict, reason
    code = publish_timing_result(batch_dir, summary, code)

    if code == 0 and args.ab_kind in {"timing", "observer"}:
        arms = summary["arms"]
        assert isinstance(arms, dict)
        for arm in ("off", "on"):
            arm_summary = arms[arm]
            assert isinstance(arm_summary, dict)
            timings = arm_summary["timings"]
            assert isinstance(timings, dict)
            launch = timings["host_launch_to_ready"]
            assert isinstance(launch, dict)
            display_arm = ({"off": "A1", "on": "A2"}[arm]
                           if args.aa_calibration else arm.upper())
            print(f"{display_arm}: launch-to-ready median {launch['median']}s "
                  f"(MAD {launch['mad']}s, range {launch['min']}..{launch['max']}s)",
                  flush=True)
        if args.aa_calibration:
            calibration = summary["aa_calibration"]
            assert isinstance(calibration, dict)
            print(f"PASS: counterbalanced A/A {args.runs}+{args.runs} lifecycle calibration; "
                  f"median adjacent variation "
                  f"{calibration['median_absolute_difference_percent']}%; "
                  "no treatment claim", flush=True)
        elif args.ab_kind == "observer":
            perturbation = summary["observer_perturbation"]
            assert isinstance(perturbation, dict)
            print("PASS: drift-balanced observer OFF/ON 4+4; "
                  f"median overhead {perturbation['median_overhead_percent']}%; "
                  "no treatment claim", flush=True)
        else:
            print("PASS: counterbalanced OFF/ON 3+3 lifecycle timing A/B", flush=True)
    elif code == 0 and args.ab_kind == "observer-work":
        work_summary = summary.get("work_counts")
        cluster = work_summary.get("j2i_matched_cluster") if isinstance(work_summary, dict) else None
        print(f"PASS: shared observer-work OFF/ON {args.runs}+{args.runs} "
              f"(fastpath=LIVE, j2i_cluster={cluster}); no timing claim", flush=True)
    elif code == 0:
        print("PASS: OFF/ON 1+1 lifecycle control A/B; no timing claim", flush=True)
    else:
        print(f"{summary['verdict']}: {summary['reason']}", flush=True)
    return code


def run_observer_campaign(args: argparse.Namespace) -> int:
    """Bind observer-free calibration and A/B to one binary and one host lease.

    The public campaign enters here only in the already-admitted lease child.
    Keeping both batches in this process prevents a later rebuild or a different
    host-isolation interval from being presented as the calibration for the A/B.
    """
    root = (args.artifact_dir or HERE / "artifacts" /
            f"newworld-observer-{dt.datetime.now().strftime('%Y%m%d-%H%M%S')}").resolve()
    root.mkdir(parents=True, exist_ok=True)
    binary = (args.binary or resolve_launch_binary()).expanduser().resolve()
    stale = runner.binary_freshness_error(binary)
    if stale:
        result = {"schema_version": 1, "mode": "observer_campaign",
                  "comparison_kind": "observer_campaign", "verdict": "INCONCLUSIVE",
                  "reason": stale, "observer_perturbation_claim": False}
        publish_timing_result(root, result, 4)
        print(f"INCONCLUSIVE: {stale}", flush=True)
        return 4

    def finish_failed_batch(
        stage: str, code: int, batches: dict[str, dict[str, object]], artifact_refusal: str = "",
    ) -> int:
        reason = (f"a guest exited during the observer {stage} batch" if code == 1
                  else f"the observer {stage} batch failed")
        result = {
            "schema_version": 1, "mode": "observer_campaign",
            "comparison_kind": "observer_campaign", "verdict": "FAIL", "reason": reason,
            "observer_perturbation_claim": False, "observer": args.ab_env,
            "calibration_artifact": str(root / "aa" / "timing.json"),
            "comparison_artifact": str(root / "ab" / "timing.json") if stage == "A/B" else None,
            "raw_batches": batches,
        }
        if artifact_refusal:
            result["artifact_refusal"] = artifact_refusal
        # The in-process verdict remains authoritative if no summary was published.
        publish_timing_result(root, result, code)
        print(f"FAIL: {reason}", flush=True)
        return code

    calibration_args = argparse.Namespace(**vars(args))
    calibration_args.observer_campaign = False
    calibration_args.aa_calibration = True
    calibration_args.ab_off_value = UNSET_ENV_VALUE
    calibration_args.ab_on_value = UNSET_ENV_VALUE
    calibration_args.artifact_dir = root / "aa"
    calibration_args.binary = binary
    with capture_timing_publication(calibration_args.artifact_dir) as publication:
        calibration_code = run_ab(calibration_args)
    calibration = publication.result
    calibration_refusal = "observer A/A batch did not publish a summary for this invocation"
    if calibration_code in (1, 3):
        return finish_failed_batch("A/A", calibration_code, {"aa": calibration}
                                   if calibration is not None else {},
                                   calibration_refusal if calibration is None else "")
    if calibration is None:
        result = {"schema_version": 1, "mode": "observer_campaign",
                  "comparison_kind": "observer_campaign", "verdict": "INCONCLUSIVE",
                  "reason": calibration_refusal,
                  "observer_perturbation_claim": False,
                  "calibration_resolves_floor": False}
        publish_timing_result(root, result, 4)
        print(f"INCONCLUSIVE: {result['reason']}", flush=True)
        return 4

    aa_statistics = calibration.get("aa_calibration")
    aa_host_load = calibration.get("host_load_pairs")
    aa_max = (aa_statistics.get("max_absolute_difference_percent")
              if isinstance(aa_statistics, dict) else None)
    aa_load_max = (aa_host_load.get("max_absolute_median_difference_cpu_points")
                   if isinstance(aa_host_load, dict) else None)
    calibration_load_measured = bool(
        isinstance(aa_load_max, (int, float)) and not isinstance(aa_load_max, bool))
    calibration_resolves = bool(
        calibration_code == 0 and
        isinstance(aa_max, (int, float)) and not isinstance(aa_max, bool) and
        float(aa_max) <= OBSERVER_CALIBRATION_MAX_PERCENT
    )
    if not calibration_resolves or not calibration_load_measured:
        reason = (
            "observer-free calibration did not resolve the predeclared "
            f"{OBSERVER_CALIBRATION_MAX_PERCENT:.1f}% floor; A/B not launched"
            if not calibration_resolves else
            "observer-free calibration lacked launch-window host-load evidence; A/B not launched"
        )
        result = {
            "schema_version": 1,
            "mode": "observer_campaign",
            "comparison_kind": "observer_campaign",
            "verdict": "INCONCLUSIVE",
            "reason": reason,
            "observer_perturbation_claim": False,
            "observer": args.ab_env,
            "observable": "host launch-to-Finder-READY duration",
            "runs_per_arm": args.runs,
            "calibration_floor_percent": OBSERVER_CALIBRATION_MAX_PERCENT,
            "calibration_resolves_floor": calibration_resolves,
            "calibration_load_measured": calibration_load_measured,
            "calibration_artifact": str(root / "aa" / "timing.json"),
            "comparison_artifact": None,
            "aa_calibration": aa_statistics,
            "aa_host_load": aa_host_load,
            "raw_batches": {"aa": calibration},
        }
        publish_timing_result(root, result, 4)
        print(f"INCONCLUSIVE: {result['reason']}", flush=True)
        return 4

    comparison_args = argparse.Namespace(**vars(args))
    comparison_args.observer_campaign = False
    comparison_args.aa_calibration = False
    comparison_args.ab_off_value = UNSET_ENV_VALUE
    comparison_args.ab_on_value = str(
        OBSERVER_MEASUREMENTS[args.ab_env]["default_on_value"])
    comparison_args.artifact_dir = root / "ab"
    comparison_args.binary = binary
    with capture_timing_publication(comparison_args.artifact_dir) as publication:
        comparison_code = run_ab(comparison_args)
    comparison = publication.result
    comparison_refusal = "observer A/B batch did not publish a summary for this invocation"
    if comparison_code in (1, 3):
        batches = {"aa": calibration}
        if comparison is not None:
            batches["ab"] = comparison
        return finish_failed_batch("A/B", comparison_code, batches,
                                   comparison_refusal if comparison is None else "")
    if comparison is None:
        result = {"schema_version": 1, "mode": "observer_campaign",
                  "comparison_kind": "observer_campaign", "verdict": "INCONCLUSIVE",
                  "reason": comparison_refusal,
                  "observer_perturbation_claim": False}
        publish_timing_result(root, result, 4)
        print(f"INCONCLUSIVE: {result['reason']}", flush=True)
        return 4

    calibration_binary = calibration.get("binary_identity")
    comparison_binary = comparison.get("binary_identity")
    calibration_contract = calibration.get("baseline_contract_sha256")
    comparison_contract = comparison.get("baseline_contract_sha256")
    calibration_scenario = calibration.get("normalized_scenario_components")
    comparison_scenario = comparison.get("normalized_scenario_components")
    same_binary = (
        isinstance(calibration_binary, dict) and calibration_binary and
        calibration_binary == comparison_binary)
    same_contract = (
        isinstance(calibration_contract, str) and bool(calibration_contract) and
        calibration_contract == comparison_contract)
    same_scenario = (
        isinstance(calibration_scenario, dict) and bool(calibration_scenario) and
        calibration_scenario == comparison_scenario)
    ab_statistics = comparison.get("observer_perturbation")
    ab_host_load = comparison.get("host_load_pairs")
    ab_load_max = (ab_host_load.get("max_absolute_median_difference_cpu_points")
                   if isinstance(ab_host_load, dict) else None)
    host_load_comparable = bool(
        calibration_load_measured and
        isinstance(ab_load_max, (int, float)) and not isinstance(ab_load_max, bool) and
        float(ab_load_max) <= float(aa_load_max)
    )
    observer = comparison.get("observer")
    sampling_contract = (
        observer.get("sampling_contract") if isinstance(observer, dict) else None)
    complete_measurements = (
        isinstance(aa_statistics, dict) and bool(aa_statistics) and
        isinstance(ab_statistics, dict) and bool(ab_statistics) and
        isinstance(aa_host_load, dict) and bool(aa_host_load) and
        isinstance(ab_host_load, dict) and bool(ab_host_load) and
        isinstance(sampling_contract, dict) and bool(sampling_contract))
    passed = (
        calibration_code == comparison_code == 0 and same_binary and
        same_contract and same_scenario and complete_measurements and
        calibration_resolves and host_load_comparable)
    if passed:
        reason = "bound observer-free A/A and observer A/B passed on one binary under one lease"
    elif not host_load_comparable:
        reason = (
            "A/B launch-window host-load imbalance exceeded the worst same-lease A/A pair")
    else:
        reason = "bound observer campaign did not produce comparable passing batches"
    result = {
        "schema_version": 1,
        "mode": "observer_campaign",
        "comparison_kind": "observer_campaign",
        "verdict": "PASS" if passed else "INCONCLUSIVE",
        "reason": reason,
        "observer_perturbation_claim": False,
        "observer": args.ab_env,
        "observable": "host launch-to-Finder-READY duration",
        "runs_per_arm": args.runs,
        "binary_identity": comparison.get("binary_identity"),
        "same_binary": same_binary,
        "same_baseline_contract": same_contract,
        "same_measured_scenario": same_scenario,
        "complete_measurements": complete_measurements,
        "calibration_floor_percent": OBSERVER_CALIBRATION_MAX_PERCENT,
        "calibration_resolves_floor": calibration_resolves,
        "calibration_load_measured": calibration_load_measured,
        "host_load_comparable": host_load_comparable,
        "host_load_rule": "A/B max paired CPU-point imbalance <= same-lease A/A max",
        "calibration_artifact": str(root / "aa" / "timing.json"),
        "comparison_artifact": str(root / "ab" / "timing.json"),
        "aa_calibration": aa_statistics,
        "aa_host_load": aa_host_load,
        "observer_perturbation": ab_statistics,
        "ab_host_load": ab_host_load,
        "sampling_contract": sampling_contract,
        "raw_batches": {"aa": calibration, "ab": comparison},
    }
    code = publish_timing_result(root, result, 0 if passed else 4)
    print(f"{result['verdict']}: {result['reason']}", flush=True)
    return code


def main(argv: list[str] | None = None) -> int:
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", default=PROFILE)
    parser.add_argument("--media", help="Mac OS 9.2 ISO/APM media (default: resolved iso-921)")
    parser.add_argument("--boot-timeout", type=float, default=120.0)
    parser.add_argument("--shutdown-timeout", type=float, default=90.0)
    parser.add_argument("--runs", type=int, default=1,
                        help="repeat the full lifecycle and emit median/range summary")
    parser.add_argument("--artifact-dir", type=Path)
    parser.add_argument("--env", action="append", default=[], metavar="K=V",
                        help="explicit emulator env overlay (repeatable, recorded in provenance)")
    native_nvram.add_argument(parser, default="auto", allow_auto=True)
    system_alert.add_argument(parser)
    system_alert.add_reader_argument(parser, auto=True)
    parser.add_argument("--boot-phases", action="store_true",
                        help="record the diagnostic host-monotonic boot-phase timeline")
    parser.add_argument("--boot-phase-sample", action="store_true",
                        help="sample the emulator during mount-continuation through SYSV")
    parser.add_argument("--pref", action="append", default=[], metavar="NAME=VALUE",
                        help="explicit SheepShaver command-line preference (repeatable, recorded)")
    parser.add_argument("--ab-env", metavar="NAME",
                        help="run OFF/ON using NAME=0/1 by default; requires --ab-kind")
    parser.add_argument("--ab-off-value", metavar="VALUE",
                        help="exact --ab-env OFF value (default depends on measurement kind)")
    parser.add_argument("--ab-on-value", metavar="VALUE",
                        help="exact --ab-env ON value (default depends on measurement kind)")
    parser.add_argument("--ab-pref", metavar="NAME",
                        help="run OFF/ON using preference NAME=false/true; requires --ab-kind")
    parser.add_argument("--ab-kind", choices=("timing", "observer", "observer-work", "control"),
                        help=("timing is observer-free 3+3; observer measures one "
                              "admitted composite observer at drift-balanced 4+4; "
                              "observer-work is shared-admission work-count A/B with NS_READY_CPU=1; "
                              "control is diagnostic 1+1"))
    parser.add_argument("--aa-calibration", action="store_true",
                        help="run timing A/A with identical explicit --ab-env values; never claims a treatment")
    parser.add_argument("--observer-campaign", action="store_true",
                        help=("run bound observer-free A/A then OFF/ON comparison under one "
                              "host-exclusive lease; owns the final observer claim"))
    parser.add_argument("--vm-treatment-unset", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--arm-label", choices=("off", "on"),
                        help=argparse.SUPPRESS)
    parser.add_argument("--measurement-kind", choices=("timing", "observer", "observer-work", "control"),
                        help=argparse.SUPPRESS)
    parser.add_argument("--baseline-manifest", type=Path,
                        help="reuse baseline evidence generated by a parent repeat batch")
    parser.add_argument("--binary", type=Path,
                        help="exact emulator binary to measure and launch (default: NS_SLOT_BINARY or build output)")
    parser.add_argument("--console-transport", choices=("vnc", "shm", "rpc"), default=None,
                        help="console capture/input transport for Finder checks (default: vnc unless --without-vnc)")
    parser.add_argument("--qualify-finder-presentation", action="store_true",
                        help="require the supported 640x480 PNG/RGB8 Finder structure")
    parser.add_argument("--wait-finder-scene", action="store_true",
                        help="wait within the boot budget for two canonical Finder frames (any backend)")
    parser.add_argument("--skip-mouse-capture-rpc", action="store_true",
                        help="do not require the SDL3 host-window capture/release lifecycle")
    parser.add_argument("--pre-shutdown-settle", type=float, default=0.0, metavar="SECONDS",
                        help="wait this long after [READY] before requesting shutdown. Tests "
                             "whether a settled desktop is actually ready for the Power key: "
                             "#1126 failures cluster on FASTER boots, which is what a race "
                             "against post-READY initialisation would look like.")
    parser.add_argument("--verify-pointer", action="store_true",
                        help="sweep the guest pointer after [READY] and require that delivered "
                             "host motion actually moves it (capture/release alone does not "
                             "prove this -- see #988)")
    parser.add_argument("--host-exclusive", action="store_true",
                        help="queue for and hold the machine-wide benchmark lease across this run/batch")
    parser.add_argument("--slot-exclusive", action="store_true",
                        help="serialize functional boots without benchmark CPU admission; no timing qualification")
    parser.add_argument("--host-idle-seconds", type=float, default=20.0,
                        help=("continuous admission window required before an exclusive run "
                              "(default: 20; observer campaigns require no foreign emulator, "
                              "not an idle host)"))
    parser.add_argument("--host-max-other-cpu", type=float, default=100.0,
                        help=("maximum aggregate non-batch CPU percent for fixed-ceiling runs "
                              "(default: 100; observer campaigns use calibrated pair matching)"))
    parser.add_argument("--host-exclusive-wait", type=float,
                        default=float(os.environ.get("NS_HOST_WAIT", "7200")),
                        help="seconds to wait for the exclusive admission window (default: NS_HOST_WAIT, else 7200)")
    parser.add_argument("--host-exclusive-child", action="store_true",
                        help=argparse.SUPPRESS)
    parser.add_argument("--result-nonce", help=argparse.SUPPRESS)
    args = parser.parse_args(raw_argv)
    if args.vm_treatment_unset and not args.arm_label:
        parser.error("--vm-treatment-unset requires a VM treatment child arm")
    if args.wait_finder_scene or args.qualify_finder_presentation:
        if not math.isfinite(args.boot_timeout) or args.boot_timeout <= 0:
            parser.error("Finder scene readiness requires a finite positive --boot-timeout")
        if (args.ab_kind in {"timing", "observer", "observer-work"} or args.observer_campaign
                or args.aa_calibration or args.measurement_kind in {"timing", "observer", "observer-work"}):
            parser.error("Finder scene readiness is functional-only, not timing/observer qualification")
    # Functional ownership must not silently become performance evidence. The
    # slot lease prevents competing guests; it does not qualify host CPU load.
    if args.slot_exclusive and (args.host_exclusive or args.ab_kind in {"timing", "observer", "observer-work"}
                                or args.observer_campaign or args.aa_calibration
                                or args.measurement_kind in {"timing", "observer", "observer-work"}):
        parser.error("--slot-exclusive is functional-only; use --host-exclusive for timing/observer qualification")
    if args.boot_phase_sample:
        # The sampler needs the semantic markers to establish its window. Keep
        # the implied observer visible in launch provenance just as if the user
        # had supplied --boot-phases directly.
        args.boot_phases = True
    if args.boot_phases:
        if any(overlay.partition("=")[0] == "NS_BOOT_PHASES" for overlay in args.env):
            parser.error("--boot-phases must not be combined with --env NS_BOOT_PHASES=...")
        # Treat the convenience flag exactly like an explicit observer overlay:
        # provenance records it and timing A/B rejects it below.
        args.env = [*args.env, "NS_BOOT_PHASES=1"]
    if args.runs < 1:
        parser.error("--runs must be at least 1")
    if args.host_idle_seconds < 0:
        parser.error("--host-idle-seconds must be non-negative")
    if args.host_max_other_cpu < 0:
        parser.error("--host-max-other-cpu must be non-negative")
    if args.host_exclusive_wait <= 0:
        parser.error("--host-exclusive-wait must be positive")
    if args.host_exclusive_child and not args.host_exclusive:
        parser.error("--host-exclusive-child requires --host-exclusive")
    try:
        args.native_nvram = resolve_native_mode(args)
    except ValueError as exc:
        parser.error(str(exc))
    for overlay in args.env:
        name, separator, value = overlay.partition("=")
        if not separator or not ENV_NAME_RE.fullmatch(name):
            parser.error(f"--env must be NAME=VALUE, got {overlay!r}")
        # ss-slot-boot.sh takes ONE space-separated --env string; this harness
        # REPEATS the flag. Copying the shell form here used to pass validation
        # (only the name side was checked) and silently set NAME="1 B=2" -- a
        # wrong config that boots and produces plausible-looking numbers. Fail
        # loudly instead, and name the right form in the message.
        if any(char.isspace() for char in value):
            parser.error(
                f"--env value contains whitespace: {overlay!r}. This harness "
                "repeats the flag (--env A=1 --env B=2); only ss-slot-boot.sh "
                "takes one space-separated string.")
    for pref in args.pref:
        name, separator, value = pref.partition("=")
        if (not separator or not ENV_NAME_RE.fullmatch(name) or not value or
                any(char.isspace() for char in value)):
            parser.error(f"--pref must be NAME=VALUE without whitespace, got {pref!r}")
    try:
        consume_hide_window(args)
    except RuntimeError as exc:
        parser.error(str(exc))
    try:
        if args.console_transport is not None or os.environ.get(CONSOLE_TRANSPORT_ENV, "").strip():
            resolve_console_transport(args.console_transport)
    except ValueError as exc:
        parser.error(str(exc))
    if args.ab_env and args.ab_pref:
        parser.error("--ab-env and --ab-pref are mutually exclusive")
    if (args.ab_off_value is not None or args.ab_on_value is not None) and not args.ab_env:
        parser.error("--ab-off-value/--ab-on-value require --ab-env")
    if args.aa_calibration and not args.ab_env:
        parser.error("--aa-calibration requires --ab-env")
    if args.aa_calibration and (
            args.ab_off_value is None or args.ab_on_value is None):
        parser.error("--aa-calibration requires explicit --ab-off-value and --ab-on-value")
    if args.ab_env or args.ab_pref:
        if args.ab_env and not ENV_NAME_RE.fullmatch(args.ab_env):
            parser.error(f"--ab-env must be an environment variable name, got {args.ab_env!r}")
        if args.ab_pref and not ENV_NAME_RE.fullmatch(args.ab_pref):
            parser.error(f"--ab-pref must be a preference name, got {args.ab_pref!r}")
        if not args.ab_kind:
            parser.error("--ab-env/--ab-pref requires --ab-kind timing, observer, observer-work, or control")
        if args.ab_kind == "observer-work":
            if args.runs < 1:
                parser.error("--ab-kind observer-work requires --runs >= 1")
        else:
            required_runs = 4 if args.ab_kind == "observer" else 3 if args.ab_kind == "timing" else 1
            if args.runs != required_runs:
                parser.error(f"--ab-kind {args.ab_kind} requires --runs {required_runs}")
        if args.ab_env and any(overlay.partition("=")[0] == args.ab_env for overlay in args.env):
            parser.error("--ab-env must not also appear in a common --env overlay")
        if args.ab_env:
            arm_values = ab_env_arm_values(args)
            for arm, value in arm_values.items():
                if not value or any(char.isspace() for char in value):
                    parser.error(f"--ab-{arm}-value must be non-empty and contain no whitespace")
            if args.aa_calibration and arm_values["off"] != arm_values["on"]:
                parser.error("--aa-calibration requires identical explicit arm values")
            if not args.aa_calibration and arm_values["off"] == arm_values["on"]:
                parser.error("--ab-off-value and --ab-on-value must differ")
        if args.ab_pref and any(pref.partition("=")[0] == args.ab_pref for pref in args.pref):
            parser.error("--ab-pref must not also appear in a common --pref overlay")
        if args.ab_kind == "timing":
            conflicts = timing_observer_conflicts(args.env)
            if conflicts:
                parser.error("timing A/B forbids observer gates: " + ", ".join(conflicts))
        elif args.ab_kind == "observer-work":
            if args.ab_env == "NS_READY_CPU":
                parser.error("observer-work A/B reserves NS_READY_CPU=1 for work-count receipts")
            if args.ab_env in TIMING_OBSERVER_GATES:
                parser.error(f"observer-work A/B forbids timing-heavy observer gate {args.ab_env!r}")
            conflicts = timing_observer_conflicts(args.env)
            if conflicts:
                parser.error("observer-work A/B forbids observer gates: " + ", ".join(conflicts))
            existing_ready_cpu = env_values(args.env).get("NS_READY_CPU")
            if existing_ready_cpu is not None and existing_ready_cpu != "1":
                parser.error("observer-work A/B requires NS_READY_CPU=1")
            if existing_ready_cpu is None:
                args.env = [*args.env, "NS_READY_CPU=1"]
        elif args.ab_kind == "observer":
            if not args.host_exclusive:
                parser.error("observer A/B requires --host-exclusive")
            if args.ab_pref:
                parser.error("observer A/B requires --ab-env, not --ab-pref")
            if args.ab_env not in OBSERVER_MEASUREMENTS:
                parser.error(
                    "observer A/B has no liveness/rate contract for "
                    f"{args.ab_env!r}; admitted: {', '.join(sorted(OBSERVER_MEASUREMENTS))}"
                )
            observer = OBSERVER_MEASUREMENTS[args.ab_env]
            expected_on = str(observer["default_on_value"])
            if arm_values["off"] != UNSET_ENV_VALUE:
                parser.error(
                    f"observer-free arm must use --ab-off-value {UNSET_ENV_VALUE}"
                )
            if args.aa_calibration:
                if arm_values["on"] != UNSET_ENV_VALUE:
                    parser.error(
                        "observer A/A requires both arms to use the unset sentinel"
                    )
            elif arm_values["on"] != expected_on:
                parser.error(
                    f"{args.ab_env} target sampling contract requires "
                    f"--ab-on-value {expected_on}"
                )
            conflicts = timing_observer_conflicts(args.env)
            if conflicts:
                parser.error(
                    "observer A/B requires a clean observer-free parent environment: " +
                    ", ".join(conflicts)
                )
        if args.arm_label:
            parser.error("--arm-label is internal and cannot be combined with an A/B treatment")
        if args.measurement_kind:
            parser.error("--measurement-kind is internal and cannot be combined with an A/B treatment")
    if args.ab_kind:
        if not (args.ab_env or args.ab_pref):
            parser.error("--ab-kind requires --ab-env or --ab-pref")
    if args.observer_campaign and args.ab_kind != "observer":
        parser.error("--observer-campaign requires --ab-kind observer")
    if args.observer_campaign and args.aa_calibration:
        parser.error("--observer-campaign owns its A/A; do not add --aa-calibration")
    if args.aa_calibration and args.ab_kind not in {"timing", "observer", "observer-work"}:
        parser.error("--aa-calibration requires --ab-kind timing, observer, or observer-work")
    if bool(args.arm_label) != bool(args.measurement_kind):
        parser.error("internal A/B children require both arm and measurement labels")
    if args.host_exclusive and not args.host_exclusive_child:
        # Give the outer lease wrapper a stable destination even when the user
        # omitted --artifact-dir. The inner lifecycle writes its ordinary result
        # there; after releasing the lease we amend it with the final thermal and
        # interference census that did not exist while the child was running.
        exclusive_artifact = args.artifact_dir
        forwarded_argv = list(raw_argv)
        if exclusive_artifact is None:
            stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
            exclusive_artifact = HERE / "artifacts" / f"newworld-host-exclusive-{stamp}"
            forwarded_argv.extend(("--artifact-dir", str(exclusive_artifact)))
        lease = HostExclusiveLease(
            idle_seconds=args.host_idle_seconds,
            max_other_cpu=args.host_max_other_cpu,
            wait_seconds=args.host_exclusive_wait,
            calibrated_load=args.observer_campaign,
        )
        code = None
        result: dict[str, object] | None = None
        release_refusal = ""
        try:
            with capture_timing_publication(exclusive_artifact) as publication, lease:
                code = main([*forwarded_argv, "--host-exclusive-child"])
        except KeyboardInterrupt:
            # __enter__/__exit__ have already released the machine-wide lease.
            # Convert cancellation into a durable inconclusive result here so
            # the admission census and thermal snapshots are not lost merely
            # because no lifecycle sample had started yet.
            if code in (1, 3):
                release_refusal = "host-exclusive release interrupted"
            else:
                code = 130
                result = {
                    "schema_version": 1,
                    "verdict": "INCONCLUSIVE",
                    "reason": "host-exclusive run cancelled before completion",
                }
                print("INCONCLUSIVE: host-exclusive run cancelled before completion", flush=True)
        except (OSError, HostExclusiveError) as exc:
            if code in (1, 3):
                release_refusal = str(exc)
            elif not isinstance(exc, (TimeoutError, HostExclusiveError)):
                raise
            else:
                code = 4
                result = {
                    "schema_version": 1,
                    "verdict": "INCONCLUSIVE",
                    "reason": str(exc),
                }
                print(f"INCONCLUSIVE: {exc}", flush=True)
        if result is None:
            assert code is not None
            result = publication.result
            expected_verdict = {0: "PASS", 1: "FAIL", 3: "FAIL"}.get(code, "INCONCLUSIVE")
            if result is None or result.get("verdict") != expected_verdict:
                refusal = ("exclusive child did not publish timing.json for this invocation"
                           if result is None else
                           "exclusive child timing verdict disagreed with its return code")
                if code == 0:
                    code = 4
                    print(f"INCONCLUSIVE: {refusal}", flush=True)
                result = {
                    "schema_version": 1,
                    "verdict": "FAIL" if code in (1, 3) else "INCONCLUSIVE",
                    "reason": ("a guest exited during the exclusive run" if code == 1 else
                               "the exclusive run failed" if code == 3 else refusal),
                    "artifact_refusal": refusal,
                }
        assert code is not None
        if release_refusal:
            result["host_exclusive_release_refusal"] = release_refusal

        if args.observer_campaign:
            # Admission can fail before the inner campaign writes anything.
            # Keep that outer artifact explicitly identifiable and non-claiming
            # so an auditor need not reconstruct its meaning from a lost CLI.
            result.setdefault("mode", "observer_campaign")
            result.setdefault("comparison_kind", "observer_campaign")
            result.setdefault("observer_perturbation_claim", False)
        evidence = dict(lease.evidence)
        try:
            write_json_artifact(exclusive_artifact / "host-exclusive.json", evidence)
        except OSError as exc:
            result["host_exclusive_artifact_refusal"] = str(exc)
            print(f"could not publish host-exclusive evidence: {exc}", file=sys.stderr, flush=True)
            if code == 0:
                code = 4
                result.update(verdict="INCONCLUSIVE", reason="host-exclusive evidence could not be published")
                print(f"INCONCLUSIVE: {result['reason']}", flush=True)
        qualified = qualify_lifecycle_result(
            result,
            str(result.get("verdict", "INCONCLUSIVE")),
            str(result.get("reason", "exclusive run did not report a reason")),
            code,
            evidence=evidence,
        )
        if code == 3 and "artifact_refusal" in result and qualified[2] != 3:
            # The child has already returned a failure. Neither the missing
            # summary nor an unusable release census can qualify a timing claim.
            result["host_exclusive_refusal"] = qualified[1]
            verdict, reason = "FAIL", str(result["reason"])
        else:
            verdict, reason, code = qualified
        if result.get("comparison_kind") in {"observer_perturbation", "observer_campaign"}:
            # Runtime contamination can appear after the inner batch writes its
            # provisional PASS. The released lease is the final authority, so
            # never leave a perturbation claim true when that census rejects it.
            result["observer_perturbation_claim"] = observer_claim_qualified(result, code)
        result["verdict"], result["reason"] = verdict, reason
        published_code = publish_timing_result(exclusive_artifact, result, code, announce=False)
        if published_code != code:
            print(f"{result['verdict']}: {result['reason']}", flush=True)
        return published_code
    # Resolve the pin before the parent fingerprints and launches its children.
    pin_measured_vm(args)
    if args.observer_campaign:
        return run_observer_campaign(args)
    if args.ab_env or args.ab_pref:
        return run_ab(args)
    if args.runs > 1:
        return run_repeated(args)

    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    artifact_dir = args.artifact_dir or HERE / "artifacts" / f"newworld-{stamp}"
    artifact_dir.mkdir(parents=True, exist_ok=True)
    try:
        if args.native_nvram == "on" and not native_nvram.wrapped():
            # Re-run this single lifecycle as the shared creator's child; the device bundle
            # lives with this run's evidence (sse2e.native_nvram).
            artifact_dir = artifact_dir.expanduser().resolve()
            code = native_nvram.wrap([*raw_argv, "--artifact-dir", str(artifact_dir),
                                      "--native-nvram", "on"],
                                     Path(__file__).resolve(), artifact_dir / "native-nvram")
            return 4 if native_nvram.refused(code) else code
        native_mode = args.native_nvram
        native_inputs = native_nvram.launch_inputs(native_mode)
    except native_nvram.Unavailable as exc:
        publish_timing_result(artifact_dir, {"schema_version": 1, "verdict": "INCONCLUSIVE",
                                              "reason": str(exc), "profile": args.profile,
                                              "native_nvram": {"mode": args.native_nvram}},
                              4, announce=False, label="timing")
        print(f"INCONCLUSIVE: {exc}", flush=True)
        return 4
    # Added before scenario identity so provenance and baseline_qualification record them.
    for item in native_inputs.env:
        key = item.split("=", 1)[0]
        if not any(e.startswith(f"{key}=") for e in args.env):
            args.env.append(item)
    # The system-alert judge needs the emulator's Notification Manager receipts
    # (sse2e/system_alert.py). Arm them as a recorded overlay on functional runs only: A/B,
    # observer and timing runs keep the env they declared (timing A/B refuses observer gates),
    # the same scope rule native NVRAM uses (measured_run).
    arm_nm_reader(args)
    media = args.media or resolve_iso(args.profile)
    if not media:
        data = {"schema_version": 1, "verdict": "INCONCLUSIVE",
                "reason": "profile media asset did not resolve", "profile": args.profile}
        publish_timing_result(artifact_dir, data, 4, announce=False, label="timing")
        print("INCONCLUSIVE: profile media asset did not resolve; run `tools/sheep doctor`", flush=True)
        return 4

    media_path = Path(media).expanduser().resolve()
    launch_binary = (args.binary or resolve_launch_binary()).expanduser().resolve()
    console_transport = resolve_newworld_console_transport(args, launch_binary)
    try:
        baseline_path, baseline_evidence = prepare_baseline_manifest(
            artifact_dir / "baseline-manifest.json", media_path, args.profile,
            args.baseline_manifest, launch_binary)
    except (baseline_mod.BaselineError, OSError) as exc:
        data = {"schema_version": 1, "verdict": "INCONCLUSIVE",
                "reason": f"baseline evidence failed: {exc}", "profile": args.profile,
                "media": str(media_path)}
        publish_timing_result(artifact_dir, data, 4, announce=False, label="timing")
        print(f"INCONCLUSIVE: baseline evidence failed: {exc}", flush=True)
        return 4
    try:
        scenario, binary_path, resolved_profile = scenario_and_binary_for(
            args.profile, media_path, args.env, binary_override=launch_binary,
            command_prefs=args.pref)
        initial_binary = file_sha256(binary_path)
    except Exception as exc:
        data = {"schema_version": 1, "verdict": "INCONCLUSIVE",
                "reason": f"scenario identity failed: {exc}", "profile": args.profile,
                "media": str(media_path)}
        publish_timing_result(artifact_dir, data, 4, announce=False, label="timing")
        print(f"INCONCLUSIVE: scenario identity failed: {exc}", flush=True)
        return 4

    cmd = boot_command(args, media_path, native_inputs.trailing, console_transport=console_transport)
    started_at = dt.datetime.now(dt.timezone.utc).isoformat()
    invocation_start = int(time.time())
    # The controller's resolved profile is the authority for the normal label;
    # an A/B child explicitly overrides it.  Do not guess from the shell's
    # initial "diag" default, because profiles may set LABEL= themselves.
    resolved_label = next((line.partition("=")[2] for line in resolved_profile.splitlines()
                           if line.startswith("label=")), "")
    lease_label = expected_arm_label(args) or resolved_label or args.profile
    command_mono = time.monotonic()
    proc = subprocess.Popen(cmd, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, bufsize=1, pass_fds=native_inputs.pass_fds,
                            env={**without_console_transport_request(without_hide_window_request()),
                                 "PYTHONUNBUFFERED": "1",
                                 "NS_SLOT_BINARY": str(launch_binary)})
    reader = OutputReader(proc)
    launch_mono: float | None = None
    ready_mono: float | None = None
    launch_clock_ns: int | None = None
    ready_clock_ns: int | None = None
    shutdown_mono: float | None = None
    exit_mono: float | None = None
    run_dir: Path | None = None
    lifecycle_identity: LifecycleLeaseIdentity | None = None
    lifecycle_guard: LifecycleLeaseGuard | None = None
    log_custody = ExitStack()
    admitted_log: AdmittedBootLog | None = None
    log_bytes: bytes | None = None
    host_sample: phase_profile.HostSample | None = None
    result: dict[str, object] = {
        "schema_version": 1,
        "started_at": started_at,
        "profile": args.profile,
        "media": str(media_path),
        "scenario": scenario,
        "console_transport": console_transport,
        "arm": args.arm_label,
        "measurement_kind": args.measurement_kind,
        "env_overlays": args.env,
        "binary_identity": initial_binary,
        "command": cmd,
        "artifact_dir": str(artifact_dir),
        "baseline_manifest": str(baseline_path),
        "baseline_id": baseline_evidence.get("baseline", {}).get("id"),
        "baseline_contract_sha256": baseline_evidence.get("contract_sha256"),
        **baseline_qualification(args.env),
        "window": ("hidden (NS_SDL_HIDE_WINDOW=1)"
                   if env_values(args.env).get(GUEST_HIDE_WINDOW_ENV) == "1" else "default"),
        "native_nvram": native_inputs.record(),
        "verdict": "INCONCLUSIVE",
        "reason": "launch did not complete",
    }
    if args.slot_exclusive:
        result["measurement_scope"] = "functional-only; host durations are not performance evidence"
    if args.result_nonce is not None:
        result["result_nonce"] = args.result_nonce
    cleanup_signal_sent = False

    def collect_log() -> bytes | None:
        nonlocal log_bytes
        if log_bytes is None and admitted_log is not None and "boot_log_refusal" not in result:
            lifecycle_guard.verify(require_live=False)
            try:
                snapshot = admitted_log.snapshot()
            except OSError as exc:
                result["boot_log_refusal"] = str(exc)
            else:
                lifecycle_guard.verify(require_live=False)
                log_bytes = snapshot
        return log_bytes

    def settled_guest_exit() -> tuple[str, str, int] | None:
        if lifecycle_guard is None:
            return None
        outcome = RelayExitEvidence(proc, reader, lifecycle_guard).slot_outcome()
        if outcome is None or outcome["exit"] == 0 or outcome["timed_out"]:
            return None
        result["slot_outcome"] = outcome
        return "FAIL", f"guest exited during the run ({session.format_slot_outcome(outcome)})", 1

    def lease_failure(exc: LifecycleLeaseError) -> tuple[str, str, int]:
        owner = RelayExitEvidence(proc, reader, lifecycle_guard) if lifecycle_guard else None
        record = session.classify_lease_refusal(owner, exc)
        if record["verdict"] == "FAIL":
            result["slot_outcome"] = record["slot_outcome"]
            return "FAIL", str(record["reason"]), 1
        result["lease_refusal"] = record
        return "INCONCLUSIVE", f"lifecycle lease refusal: {exc}", 4

    def stop_host_sample() -> None:
        nonlocal host_sample
        if host_sample is not None:
            # The sampler is our direct child and can be reaped even after a
            # lease refusal. A teardown problem is supplementary evidence.
            try:
                host_sample.terminate()
            except (OSError, RuntimeError, subprocess.SubprocessError) as exc:
                result["host_sample_cleanup_error"] = str(exc)
            host_sample = None

    def finish(verdict: str, reason: str, code: int) -> int:
        nonlocal exit_mono, cleanup_signal_sent
        artifact_refusal: tuple[str, str, int] | None = None
        if code not in (0, 1) and not cleanup_signal_sent and "lease_refusal" not in result:
            # A wait can return normally when the relay has already exited.
            # Inspect any settled outcome before cleanup sends its own signal.
            try:
                crash = settled_guest_exit()
                if crash is None and lifecycle_guard is not None and proc.poll() is None:
                    # Check before our terminate signal. A sampler error can
                    # arrive while the guest is gone but the relay is draining.
                    try:
                        lifecycle_guard.verify()
                    except LifecycleLeaseExited as exc:
                        crash = lease_failure(exc)
            except (OSError, LifecycleLeaseError) as exc:
                artifact_refusal = ("INCONCLUSIVE", f"lifecycle lease refusal: {exc}", 4)
            else:
                if crash is not None:
                    result["lifecycle_failure"] = reason
                    verdict, reason, code = crash
                    if code == 4:
                        artifact_refusal = crash
        # On a non-PASS path, ask the slot wrapper to terminate its own emulator
        # before copying artifacts. That preserves [DUMP-DONE] telemetry and avoids
        # archiving a boot.log while it is still being written.
        if code != 0 and artifact_refusal is None and proc.poll() is None:
            if lifecycle_guard is None:
                verdict, reason, code = (
                    "INCONCLUSIVE",
                    "lifecycle lease was never bound; " + stop_unbound_relay(proc, reader),
                    4,
                )
            else:
                try:
                    lifecycle_guard.verify()
                except LifecycleLeaseError as exc:
                    result["lifecycle_failure"] = reason
                    if cleanup_signal_sent:
                        verdict, reason, code = "INCONCLUSIVE", f"relay cleanup refused: {exc}", 4
                    else:
                        verdict, reason, code = lease_failure(exc)
                    if code == 4:
                        artifact_refusal = (verdict, reason, code)
                else:
                    # The prior check can prove an exit because no signal has
                    # been sent yet. After TERM, revalidate before escalating
                    # and treat any refusal as cleanup evidence only.
                    cleanup_signal_sent = True
                    proc.terminate()
                    try:
                        proc.wait(timeout=15)
                    except subprocess.TimeoutExpired:
                        try:
                            lifecycle_guard.verify()
                        except LifecycleLeaseError as exc:
                            artifact_refusal = (
                                "INCONCLUSIVE",
                                f"lifecycle lease revalidation failed during relay termination: {exc}",
                                4,
                            )
                        else:
                            proc.kill()
                            proc.wait(timeout=5)
                    if artifact_refusal is None:
                        reader.thread.join(timeout=2.0)
        # If the slot rolls over after a proven exit, retain that verdict and
        # refuse further artifact reads from the changed lease.
        guest_exit = code == 1
        exit_mono = exit_mono or time.monotonic()
        stop_host_sample()
        if lifecycle_guard is not None and artifact_refusal is None:
            try:
                # Exit is a result, not an identity failure.  The lease must
                # still be byte-for-byte the admitted generation, while a
                # normal shutdown is allowed to have removed both processes.
                lifecycle_guard.verify(require_live=False)
            except (OSError, LifecycleLeaseError) as exc:
                artifact_refusal = ("INCONCLUSIVE", f"lifecycle lease revalidation failed: {exc}", 4)
        result["verdict"] = verdict
        result["reason"] = reason
        owned_log = None
        launch: dict[str, str] = {}
        if run_dir and artifact_refusal is None:
            def collect_artifacts() -> None:
                nonlocal verdict, reason, code, launch, owned_log
                result["run_dir"] = str(run_dir)
                result["boot_log"] = str(run_dir / "boot.log")
                launch = newworld.key_value_file(run_dir / "launch")
                result["git_head"] = launch.get("git_head")
                result["boot_sig"] = launch.get("boot_sig")
                result["launch_binary"] = launch.get("binary")
                result["launch_env"] = launch.get("env")
                result["launch_args"] = launch.get("args")
                result["launch_label"] = launch.get("label")
                data = collect_log()
                log_text = None
                if data is not None:
                    # Replace any prior archive entry atomically, including a
                    # symlink in a reused artifact directory.
                    with tempfile.TemporaryDirectory(dir=artifact_dir, prefix=".boot-log-") as staging:
                        archived = Path(staging) / "boot.log"
                        archived.write_bytes(data)
                        archived.replace(artifact_dir / "boot.log")
                    owned_log = log_text = data.decode("utf-8", errors="replace")
                for name in ("prefs", "launch"):
                    source = run_dir / name
                    if source.exists():
                        shutil.copy2(source, artifact_dir / name)
                if log_text is not None:
                    result["telemetry"] = extract_telemetry(log_text)
                    # #3175: was the JIT fast path live? Recorded on every verdict, never one
                    # itself; an OFF run also says so on stderr (sse2e/fast_path.py).
                    result["bootLogReceipts"] = fast_path.receipts(
                        log_text, runner="make e2e (run_newworld)")
                    phases = extract_boot_phases(log_text)
                    if launch_clock_ns is not None and ready_clock_ns is not None:
                        phases["reconciliation"] = reconcile_boot_phases(
                            phases, launch_clock_ns, ready_clock_ns,
                        )
                    result["boot_phases"] = phases
                    if profile_requires_guest_clock_qualification(args.profile):
                        clock = guest_clock.qualify(
                            log_text, require_guest_owner=True, require_timescale_one=True,
                        )
                        result["guest_clock"] = clock.to_dict()
                    else:
                        clock = None
                        result["guest_clock"] = dict(NEWCLASSIC_GUEST_CLOCK_NA)
                    native_witness = native_nvram.witness(log_text, native_inputs.mode)
                    result["native_nvram"] = {**native_inputs.record(), "witness": native_witness}
                    if verdict == "PASS" and not native_witness["ok"]:
                        # The arm is part of the claim: an unproven arm is not a PASS.
                        verdict, reason, code = "INCONCLUSIVE", native_witness["reason"], 4
                    if verdict == "PASS" and clock is not None and not clock.valid:
                        verdict = "FAIL"
                        reason = f"lifecycle clock qualification failed: {clock.reason}"
                        code = 3
                    if args.measurement_kind == "observer-work" or "[READY-WORK]" in log_text:
                        wc = work_count.collect_boot_work_metrics(log_text)
                        result["work_counts"] = wc
                        if args.measurement_kind == "observer-work" and verdict == "PASS" and not wc["qualified"]:
                            is_off_or_mask = (
                                wc.get("fastpath_state") == "OFF"
                                or (
                                    isinstance(wc.get("fastpath"), dict)
                                    and wc["fastpath"].get("dispatch_observe_mask_zero") is False
                                )
                            )
                            detail = "; ".join(wc["reasons"])
                            if is_off_or_mask:
                                verdict = "FAIL"
                                reason = f"observer-work fast-path/mask check failed: {detail}"
                                code = 3
                            else:
                                verdict = "INCONCLUSIVE"
                                reason = f"observer-work receipts incomplete: {detail}"
                                code = 4

            try:
                artifact_refusal = final_artifact_refusal(lifecycle_guard, collect_artifacts)
            except Exception as exc:
                if not guest_exit:
                    raise
                artifact_refusal = ("INCONCLUSIVE", f"could not collect final artifacts: {exc}", 4)
        if artifact_refusal is not None:
            if guest_exit:
                result["artifact_refusal"] = artifact_refusal[1]
            else:
                verdict, reason, code = artifact_refusal
        identity_error = ""
        try:
            final_binary = file_sha256(binary_path)
            result["binary_identity_after"] = final_binary
            if ((final_binary["size"], final_binary["sha256"]) !=
                    (initial_binary["size"], initial_binary["sha256"])):
                identity_error = "emulator binary changed during lifecycle run"
        except Exception as exc:
            identity_error = f"could not revalidate emulator binary: {exc}"
        if run_dir and artifact_refusal is None:
            try:
                provenance_error = validate_launch_provenance(launch, args, binary_path)
            except OSError as exc:
                provenance_error = f"could not validate slot launch provenance: {exc}"
            if provenance_error:
                identity_error = provenance_error
        if identity_error:
            if guest_exit:
                result["artifact_identity_error"] = identity_error
            else:
                verdict, reason, code = "INCONCLUSIVE", identity_error, 4
        verdict, reason, code = qualify_lifecycle_result(
            result, verdict, reason, code)
        if verdict == "PASS" and native_inputs.mode == "on":
            # PASS implies the authentic shutdown finished, so the Store is stopped here.
            store = native_nvram.store_witness(native_inputs)
            result.setdefault("native_nvram", native_inputs.record())["store"] = store
            if not store["ok"]:
                verdict, reason, code = (("FAIL", store["reason"], 3) if store["readable"]
                                         else ("INCONCLUSIVE", store["reason"], 4))
        verdict, reason, code = qualify_vm_result(
            result, verdict, reason, code, owned_log, resolved_profile,
            vm_treatment_unset=args.vm_treatment_unset)
        result["verdict"] = verdict
        result["reason"] = reason
        host: dict[str, float] = {}
        if launch_mono is not None and ready_mono is not None:
            host["launch_to_ready"] = round(ready_mono - launch_mono, 3)
        if launch_mono is not None:
            host["preflight_media_to_launch"] = round(launch_mono - command_mono, 3)
        if ready_mono is not None and shutdown_mono is not None:
            host["ready_to_shutdown_request"] = round(shutdown_mono - ready_mono, 3)
        if shutdown_mono is not None and exit_mono is not None:
            host["shutdown_request_to_exit"] = round(exit_mono - shutdown_mono, 3)
        if launch_mono is not None and exit_mono is not None:
            host["launch_to_exit"] = round(exit_mono - launch_mono, 3)
        if exit_mono is not None:
            host["command_to_exit"] = round(exit_mono - command_mono, 3)
        result["host_seconds"] = host
        code = publish_timing_result(artifact_dir, result, code, label="timing")
        if code == 0:
            history = HERE / "artifacts" / "newworld-history.csv"
            try:
                previous = newworld.append_timing_history(history, result)
                result["history"] = str(history)
                write_result(artifact_dir, result)
            except OSError as exc:
                # The current timing evidence is already durable. History and
                # its link are optional, so keep that first complete result.
                print(f"could not append timing history evidence: {exc}", file=sys.stderr, flush=True)
            else:
                if previous and previous.get("launch_to_ready"):
                    print("history: launch_to_ready "
                          f"{previous['launch_to_ready']}s -> {host.get('launch_to_ready')}s", flush=True)
                else:
                    print(f"history: first recorded run -> {history}", flush=True)
        print(f"{result['verdict']}: {result['reason']}", flush=True)
        return code

    try:
        lifecycle_identity = wait_for_lifecycle_lease(
            proc, invocation_start=invocation_start, expected_binary=binary_path,
            expected_label=lease_label, timeout=20.0)
        run_dir = lifecycle_identity.run_dir
        boot_log = run_dir / "boot.log"
        lifecycle_guard = LifecycleLeaseGuard(
            lifecycle_identity, proc.pid, invocation_start, binary_path, lease_label)
        result["lifecycle_lease"] = lifecycle_identity.to_dict()
        launch_mono = time.monotonic()
        # Python's time.monotonic() uses a different epoch from POSIX
        # CLOCK_MONOTONIC on macOS after system sleep. Keep the established
        # lifecycle series unchanged, but capture the emulator's exact clock
        # domain for cross-process phase reconciliation.
        launch_clock_ns = time.clock_gettime_ns(time.CLOCK_MONOTONIC)
        try:
            admitted_log = AdmittedBootLog.open(run_dir, log_custody)
        except OSError as exc:
            # Keep evaluating the lifecycle: a proven guest exit or earlier
            # failure remains primary even when its optional log is unavailable.
            result["boot_log_refusal"] = str(exc)
        lifecycle_guard.verify()

        if args.boot_phase_sample:
            # `sample` is attribution-only. The exact platform counters are
            # captured synchronously by the emulator's semantic producers;
            # these harness boundaries can trail each log line by one 200 ms
            # poll and therefore describe only the sampled subinterval.
            emulator_pid = lifecycle_identity.emulator_pid
            try:
                process_command = phase_profile.validate_emulator_pid(emulator_pid, binary_path)
            except RuntimeError as exc:
                return finish("INCONCLUSIVE", f"host sample identity failed: {exc}", 4)
            sample_start_text, sample_start_observed = wait_for_text(
                boot_log, "[BOOT-PHASE] name=boot_volume_mount_continuation ",
                args.boot_timeout, proc, lifecycle_guard,
            )
            if sample_start_observed is None:
                return finish("INCONCLUSIVE", "host sample start phase was not observed", 4)
            if "[BOOT-PHASE] name=sysv_identified " in sample_start_text:
                return finish(
                    "INCONCLUSIVE",
                    "host sample start poll arrived after the stop phase",
                    4,
                )
            sample_path = artifact_dir / "boot-phase-host-sample.txt"
            host_sample = lifecycle_guard.action(
                lambda: phase_profile.HostSample.start(emulator_pid, 15, sample_path))
            _, sample_stop_observed = wait_for_text(
                boot_log, "[BOOT-PHASE] name=sysv_identified ",
                args.boot_timeout, proc, lifecycle_guard,
            )
            if sample_stop_observed is None:
                return finish("INCONCLUSIVE", "host sample stop phase was not observed", 4)
            if host_sample.process.poll() is not None:
                return finish(
                    "INCONCLUSIVE",
                    "boot-phase host sample reached its ceiling before the stop phase",
                    4,
                )
            try:
                lifecycle_guard.action(host_sample.stop_at_boundary)
            except LifecycleLeaseError:
                raise
            except RuntimeError as exc:
                return finish("INCONCLUSIVE", f"boot-phase host sample failed: {exc}", 4)
            result["boot_phase_host_sample"] = {
                "status": "COMPLETE",
                "start": "boot_volume_mount_continuation",
                "stop": "sysv_identified",
                "scope": "poll-delayed sampled subinterval; not an exact phase duration",
                "pid": emulator_pid,
                "process_command": process_command,
                "command": host_sample.command,
                "artifact": str(sample_path),
                "start_observed_monotonic": sample_start_observed,
                "stop_observed_monotonic": sample_stop_observed,
                "sample_started_monotonic": host_sample.started_monotonic,
                "sample_ended_monotonic": host_sample.ended_monotonic,
            }
            host_sample = None

        finder_deadline = time.monotonic() + args.boot_timeout
        boot_text, ready_mono = wait_for_text(boot_log, "[READY] desktop settled",
                                              args.boot_timeout, proc, lifecycle_guard)
        if ready_mono is None:
            return finish("FAIL", "NewWorld boot did not reach settled Finder [READY]", 3)
        lifecycle_guard.verify()
        ready_clock_ns = time.clock_gettime_ns(time.CLOCK_MONOTONIC)
        sysv_error = ready_sysv_error(boot_text, args.profile)
        if sysv_error is not None:
            return finish("FAIL", sysv_error, 3)
        ready_line = next((line for line in boot_text.splitlines()
                           if "[READY] desktop settled" in line), "")
        ready = observe.parse_desktop_ready(ready_line)
        if ready is None or ready.front_app != "Finder" or ready.modal:
            return finish("FAIL", "settled signal was not a non-modal Finder desktop", 3)
        result["guest"] = {"ready_ticks": ready.ticks, "ready_seconds": ready.secs}

        prefs = run_dir / "prefs"
        first = artifact_dir / "01-finder.png"
        second = artifact_dir / "02-finder-stable.png"
        swept = 0
        client = None
        close_fallback = None
        try:
            lifecycle_guard.verify()
            if console_transport == "vnc":
                port_text = newworld.pref_value(prefs, "vncport")
                port = int(port_text) if port_text and port_text.isdigit() else 0
                result["vnc_port"] = port
                if port <= 0 or not wait_for_socket(port, timeout=15.0, guard=lifecycle_guard):
                    return finish("FAIL", "Finder was ready but the required VNC listener was absent", 3)
                # One Vnc() per process: the client is not re-entrant, so the pointer sweep
                # shares this connection rather than opening a second one.
                client = lifecycle_guard.action(lambda: Vnc(port=port))
            else:
                rpc_path = socket_path_from_log(lifecycle_guard.read_text(boot_log))
                if rpc_path is None:
                    return finish("FAIL", "Finder was ready but the C2.0 RPC socket was absent", 3)
                rpc_client = lifecycle_guard.action(lambda: RpcClient.connect(rpc_path))
                close_fallback = rpc_client.close
                client = lifecycle_guard.action(lambda: attach_console(
                    rpc_client,
                    console_transport=console_transport,
                    expected_peer_pid=lifecycle_identity.emulator_pid,
                    timeout=30.0,
                    owns_rpc=True,
                ))
            if args.wait_finder_scene or args.qualify_finder_presentation:
                result["finder_scene_readiness"] = {"status": "INCONCLUSIVE"}
                first, second = capture_finder_scene(
                    client, artifact_dir, finder_deadline, lifecycle_guard,
                    result["finder_scene_readiness"])
            else:
                lifecycle_guard.action(lambda: client.capture(str(first)))
                time.sleep(1.0)
                lifecycle_guard.action(lambda: client.capture(str(second)))
            if args.verify_pointer:
                # AFTER both stability captures, deliberately: a sweep moves pixels, and
                # the pHash settle check below must not be asked to tolerate it.
                swept = sweep_pointer(client, action=lifecycle_guard.action)
        except LifecycleLeaseError:
            raise
        except Exception as exc:
            label = "VNC" if console_transport == "vnc" else f"{console_transport.upper()} console"
            return finish("FAIL", f"{label} capture failed after Finder [READY]: {exc}", 3)
        finally:
            if client is not None:
                client.close()
            elif close_fallback is not None:
                close_fallback()
        if args.verify_pointer:
            result["pointer_sweep_targets"] = swept
            if swept < POINTER_SWEEP_MIN:
                return finish("FAIL", f"pointer sweep delivered only {swept} of "
                                      f"{len(POINTER_SWEEP_TARGETS)} targets", 3)
        frame1 = newworld.assess_frame(first)
        frame2 = newworld.assess_frame(second)
        distance = newworld.stable_frame_distance(first, second)
        result["visual"] = {
            "first": frame1.to_dict(),
            "second": frame2.to_dict(),
            "stable_phash_distance": distance,
            "stable_threshold": 12,
        }
        if not frame1.ok or not frame2.ok:
            return finish("FAIL", "Finder capture was blank or visually uniform", 3)
        if distance > 12:
            return finish("FAIL", f"Finder frame did not settle (pHash distance {distance} > 12)", 3)
        if args.qualify_finder_presentation:
            lifecycle_guard.verify()
            qualified = [
                finder_presentation.assess_finder_presentation(first),
                finder_presentation.assess_finder_presentation(second),
            ]
            result["visual"]["finder_presentation"] = [item.to_dict() for item in qualified]
            if console_transport == "vnc":
                dirty_producer = finder_presentation.parse_sdl2_dirty_producer(
                    lifecycle_guard.read_text(boot_log))
                result["visual"]["sdl2_dirty_producer"] = dirty_producer
                if dirty_producer is None:
                    return finish("FAIL", "SDL2 VNC dirty-rectangle producer was not observed", 3)
            failures = [failure for item in qualified for failure in item.failures]
            if failures:
                return finish("FAIL", "Finder presentation qualification failed: " +
                              "; ".join(failures), 3)

        # VNC events are deliberately tagged synthetic and must not trigger
        # host click-to-capture. Exercise the same native main-thread capture
        # transition through RPC instead; the completion markers prove both
        # callbacks ran, and a Cocoa wrong-thread exception makes the emulator
        # die before the marker and therefore fails this lifecycle.
        if args.skip_mouse_capture_rpc:
            result["input_capture"] = {
                "status": "UNMEASURED",
                "reason": "excluded from the SDL2 presentation-only qualification",
            }
        else:
            rpc_path = socket_path_from_log(lifecycle_guard.read_text(boot_log))
            if rpc_path is None:
                return finish("FAIL", "live boot log did not announce its C2.0 RPC socket", 3)
            try:
                with lifecycle_guard.action(lambda: RpcClient.connect(rpc_path)) as rpc:
                    lifecycle_guard.action(lambda: rpc.invoke_int32(METHOD_MOUSE_GRAB, 1))
                    _, captured_mono = wait_for_text(
                        boot_log, "[input] mouse capture=ON source=rpc", 5.0, proc,
                        lifecycle_guard)
                    if captured_mono is None:
                        return finish("FAIL", "mouse capture request did not complete on the main thread", 3)
                    lifecycle_guard.action(lambda: rpc.invoke_int32(METHOD_MOUSE_GRAB, 0))
                    _, released_mono = wait_for_text(
                        boot_log, "[input] mouse capture=OFF source=rpc", 5.0, proc,
                        lifecycle_guard)
                    if released_mono is None:
                        return finish("FAIL", "mouse release request did not complete on the main thread", 3)
            except RpcError as exc:
                return finish("FAIL", f"mouse capture lifecycle RPC failed: {exc}", 3)
            result["input_capture"] = {
                "capture_marker": "[input] mouse capture=ON source=rpc",
                "release_marker": "[input] mouse capture=OFF source=rpc",
            }

        # A fast cached boot can complete the visual/RPC work before ten seconds
        # of authentic guest ownership have accumulated. Do not manufacture a
        # short interval by shutting down early: wait boundedly for the real
        # paired observable, while leaving final qualification fail-closed.
        if args.pre_shutdown_settle > 0:
            print(f"pre-shutdown settle: {args.pre_shutdown_settle:.1f}s", flush=True)
            time.sleep(args.pre_shutdown_settle)
        clock_wait_start = time.monotonic()
        if profile_requires_guest_clock_qualification(args.profile):
            pre_shutdown_clock, _clock_ready_mono = wait_for_qualified_guest_clock(
                boot_log, proc, guard=lifecycle_guard,
            )
            lifecycle_guard.verify()
            result["pre_shutdown_guest_clock"] = pre_shutdown_clock.to_dict()
        else:
            lifecycle_guard.verify()
            result["pre_shutdown_guest_clock"] = dict(NEWCLASSIC_GUEST_CLOCK_NA)
        result["clock_wait_seconds"] = round(time.monotonic() - clock_wait_start, 3)
        if proc.poll() is not None:
            return finish("FAIL", "emulator exited while waiting for guest-clock evidence", 3)

        lifecycle_guard.verify()
        shutdown_mono = time.monotonic()
        # #2502: offset taken before the request, so only lines the guest prints in
        # response to it can count as shutdown progress (sse2e/shutdown_wait.py).
        shutdown_tail = shutdown_wait.LogTail(boot_log)
        lifecycle_guard.action(
            lambda: os.kill(lifecycle_identity.emulator_pid, signal.SIGUSR1),
            allow_clean_exit=True)

        waited = shutdown_wait.wait_for_shutdown(
            poll=shutdown_wait.popen_poll(proc), read_log=shutdown_tail.read,
            policy=shutdown_wait.WaitPolicy.for_base(args.shutdown_timeout))
        result["shutdown_wait"] = waited.to_dict()
        if waited.timed_out:
            # A load-confounded cap is not a guest verdict, so it is INCONCLUSIVE here (this
            # runner's non-scored outcome), never PASS; every other timeout stays FAIL.
            if waited.unmeasured:
                return finish("INCONCLUSIVE", waited.error_text(), 4)
            return finish("FAIL", waited.error_text(), 3)
        wrapper_code = waited.exit_code
        exit_mono = time.monotonic()
        if (crash := settled_guest_exit()) is not None:
            result["wrapper_exit"] = wrapper_code
            return finish(*crash)
        reader.thread.join(timeout=2.0)
        final_bytes = collect_log()
        if final_bytes is None:
            if wrapper_code != 0:
                result["wrapper_exit"] = wrapper_code
                return finish("FAIL", "visual boot passed but lifecycle/slot verdict failed", 3)
            return finish("INCONCLUSIVE", "missing owned boot.log for final lifecycle evidence", 4)
        final_log = final_bytes.decode("utf-8", errors="replace")
        excluded_markers = (frozenset({
            "[input] mouse capture=ON source=rpc",
            "[input] mouse capture=OFF source=rpc",
        }) if args.skip_mouse_capture_rpc else frozenset())
        missing = missing_lifecycle_markers(
            baseline_evidence, final_log, reader.text(), excluded=excluded_markers)
        cutover_error = rom_cutover_contract_error(final_log, args.profile)
        # The census only prints from the emulator's atexit report, so this is necessarily
        # judged here, after the process has exited -- not next to the sweep that fed it.
        pointer_error = pointer_motion_error(final_log, required=args.verify_pointer)
        # #2017: the HLE guest-buffer translation (default-on, #1934) must not refuse a
        # span on this VM-off arm: each refusal is a behaviour change against the pre-#1934
        # flat path, and its witness lines are budgeted. The exit REPORT is not budgeted,
        # so it is judged here, after exit, like the pointer census. ABSENT fails as well:
        # a check that did not run must not read as refused=0.
        span_report = hle_span.parse(final_log)
        result["hle_guest_span"] = span_report.to_dict()
        print(f"hle-span: {span_report.summary()}", flush=True)
        span_error = hle_span.refusal_error(final_log)
        if (wrapper_code != 0 or missing or cutover_error is not None or
                pointer_error is not None or span_error is not None or
                "BOOT-VERDICT: PASS" not in reader.text()):
            result["wrapper_exit"] = wrapper_code
            result["missing_markers"] = missing
            result["rom_cutover_contract_error"] = cutover_error
            result["pointer_motion_error"] = pointer_error
            result["wrapper_output"] = reader.text()
            if pointer_error is not None:
                return finish("FAIL", f"guest pointer verification failed: {pointer_error}", 3)
            result["hle_guest_span_error"] = span_error
            # A guest SIGSEGV during/after shutdown still runs the atexit XPRAM save, so the
            # generic lifecycle-fail reason below would bucket it with a benign "no dialog"
            # outcome (this masked the #1126 v02.13 crashes). Name it a crash explicitly.
            crash = observe.guest_crash_summary(final_log)
            if crash is not None:
                result["guest_crash"] = crash
                return finish("FAIL", f"guest CRASHED during shutdown ({crash}) — a guest CPU "
                              "fault, not a no-dialog/lifecycle failure", 3)
            if span_error is not None and wrapper_code == 0 and not missing and \
                    cutover_error is None and "BOOT-VERDICT: PASS" in reader.text():
                return finish("FAIL", f"clean lifecycle, but {span_error}", 3)
            return finish("FAIL", "visual boot passed but lifecycle/slot verdict failed", 3)
        result["wrapper_exit"] = wrapper_code
        # An alert or dialog still up at shutdown floats over a Finder the pixel matcher
        # accepts (2026-11-01: the AppleTalk Notification Manager alert). [NM-QUEUE] (or
        # [NM-TRACE] with --nm-reader trace) sees Notification Manager alerts; [APP] sees dialog
        # windows; sse2e/system_alert.py.
        alert_mode = getattr(args, "system_alert", system_alert.DEFAULT_MODE)
        nm_reader = getattr(args, "nm_reader", "trace")
        forced = None
        if alert_mode != "off":
            alert = system_alert.combine(system_alert.scan_nm_for(nm_reader, final_log),
                                         system_alert.scan_log(final_log))
            result["system_alert"] = dict(alert.to_dict(), mode=alert_mode, reader=nm_reader)
            print(f"SYSTEM-ALERT ({alert_mode}, {nm_reader}): {alert.status}: {alert.reason}",
                  flush=True)
            forced = system_alert.scored(alert, alert_mode)
        if forced == "FAIL":
            return finish("FAIL", f"system alert left up after READY: {alert.reason}", 3)
        if forced == "UNMEASURED":
            return finish("INCONCLUSIVE", f"system-alert witness unmeasured: {alert.reason}", 4)
        input_result = ("mouse capture/release unmeasured, " if args.skip_mouse_capture_rpc else
                        "main-thread mouse capture/release, ")
        if args.verify_pointer:
            input_result += "verified guest pointer motion, "
        return finish("PASS", "profile-matched Mac OS Finder pixels, " + input_result +
                      "authentic shutdown, and clean exit", 0)
    except KeyboardInterrupt:
        return finish("INCONCLUSIVE", "interrupted by operator", 4)
    except LifecycleLeaseError as exc:
        return finish(*lease_failure(exc))
    except Exception as exc:
        result["exception"] = repr(exc)
        return finish("INCONCLUSIVE", f"harness error: {exc}", 4)
    finally:
        log_custody.close()
        stop_host_sample()
        if proc.poll() is None and lifecycle_guard is not None:
            try:
                lifecycle_guard.terminate_relay(proc, reader)
            except LifecycleLeaseError:
                # A refusal cannot safely clean up a relay after its lease has
                # changed; leave the successor entirely to its own owner.
                pass


__all__ = [
    "Callable",
    "HOST_EXCLUSIVE_PLUMBING_ENV",
    "HOST_EXCLUSIVE_ROOT",
    "HostExclusiveError",
    "HostExclusiveLease",
    "LifecycleLeaseError",
    "LifecycleLeaseExited",
    "LifecycleLeaseGuard",
    "LifecycleLeaseIdentity",
    "LifecycleLeaseNotPublished",
    "OutputReader",
    "_describe_consumers",
    "_host_processes",
    "_interval_process_cpu",
    "_is_descendant",
    "_is_emulator_process",
    "_is_lease_exiting",
    "_lease_binary_matches",
    "_lease_number",
    "_lease_path_is_regular_slot_file",
    "_lease_rundir_is_this_slot",
    "_own_wrapper_holds_host_lease",
    "_parse_ps_cpu_time",
    "_pid_is_ancestor",
    "_thermal_snapshot",
    "_top_other_consumers",
    "apply_host_exclusive_verdict",
    "dataclass",
    "final_artifact_refusal",
    "host_exclusive_claim_qualified",
    "host_exclusive_contamination_reason",
    "host_exclusive_evidence",
    "lifecycle_lease_identity",
    "main",
    "ns_boot_lock_blocks_exclusive",
    "observer_claim_qualified",
    "queue",
    "revalidate_lifecycle_lease",
    "socket",
    "stop_unbound_relay",
    "threading",
    "uuid",
    "wait_for_emulator_pid",
    "wait_for_launch",
    "wait_for_lifecycle_lease",
    "wait_for_socket",
    "wait_for_text",
]

session.install_shim_module(__name__, session, frozenset({
    "HOST_EXCLUSIVE_PLUMBING_ENV",
    "HOST_EXCLUSIVE_ROOT",
    "HostExclusiveError",
    "HostExclusiveLease",
    "LifecycleLeaseError",
    "LifecycleLeaseExited",
    "LifecycleLeaseGuard",
    "LifecycleLeaseIdentity",
    "LifecycleLeaseNotPublished",
    "OutputReader",
    "_describe_consumers",
    "_host_processes",
    "_interval_process_cpu",
    "_is_descendant",
    "_is_emulator_process",
    "_is_lease_exiting",
    "_lease_binary_matches",
    "_lease_number",
    "_lease_path_is_regular_slot_file",
    "_lease_rundir_is_this_slot",
    "_own_wrapper_holds_host_lease",
    "_parse_ps_cpu_time",
    "_pid_is_ancestor",
    "_thermal_snapshot",
    "_top_other_consumers",
    "apply_host_exclusive_verdict",
    "final_artifact_refusal",
    "host_exclusive_claim_qualified",
    "host_exclusive_contamination_reason",
    "host_exclusive_evidence",
    "lifecycle_lease_identity",
    "ns_boot_lock_blocks_exclusive",
    "observer_claim_qualified",
    "revalidate_lifecycle_lease",
    "stop_unbound_relay",
    "wait_for_emulator_pid",
    "wait_for_launch",
    "wait_for_lifecycle_lease",
    "wait_for_socket",
    "wait_for_text",
}))


if __name__ == "__main__":
    raise SystemExit(main())
