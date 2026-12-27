"""Progress-aware wait for an authentic guest Shut Down (#2502).

Why this exists
---------------
Every e2e shutdown path sends SIGUSR1 (the emulator injects the ADB Power key, waits for the
guest's own Shut Down dialog, confirms it, and exits on the guest's OP_POWEROFF) and then waited
a FIXED 90-120 s for the process to exit. On 2026-10-20 a golden `mutated-target` boundary on
main 8faaf5b5e timed out after the dialog had been confirmed and cleared, at load5 ~11 with the
emulator getting ~27% CPU (`[HB 2m] ... (0.9M/s) ... cpu=27%`). Its boot log shows the guest
walking the SAME post-confirm code trajectory as a passing boundary of the same run -- new 64 KB
JIT regions 0eca, 0ed2, ..., 0e83, 0e88, 0e89, 0e8e, 0037, 0e7a, 0e7f in the same order -- but
~10x slower: the passing run reached 0037 3.3 s after confirm, the failing one 38 s after, and it
was still entering new regions (0e7f at +58 s) when the fixed bound killed it. A fixed bound
cannot tell that from a stall, so it reported "authentic guest shutdown timed out" either way.

What it does
------------
Keep each caller's base timeout. When it expires, extend in bounded steps only while the boot
log shows IN-BAND shutdown progress, up to a hard cap. On a final timeout classify it:
progress still occurring at the cap on a loaded host is `UNMEASURED: load-confounded shutdown`;
everything else is FAIL. Load (load1/load5) is recorded at the request, at the confirm and at
the timeout. An exit always returns the exit code to the caller, which keeps its own checks.

Progress definition (and why)
-----------------------------
Counted only after the emulator's own `[BOOT] host shutdown|restart requested` line, so an
unconsumed request (the idle hook never ran) is never extended. A progress event is one of:

* a shutdown-machine phase marker seen for the FIRST time (`Power key up`, `modal candidate`,
  `action control ready`, `confirming stable`, `dialog still modal`, `Shut Down dialog
  disappeared`, `dialog cleared`, `[CUDA] authentic guest ... acknowledged`);
* `[JIT t] first compile in 64KB region XXXXXXXX`: the guest executed code in a 64 KB region it
  had never executed before in this process. The printer (ppc-jit.cpp, `seen_64k[]`) is
  unconditional and process-lifetime: a JIT cache flush does not reset it, so a loop -- however
  busy -- cannot produce it, and the set is finite (65536 regions);
* an `[APP] frontApp=... modal=... title=...` tuple not seen since the request. Repeats do not
  count: under cooperative multitasking a stalled installer flips between two tuples forever
  (2026-10-18 run4: `Finder`/`Mac OS Install` alternating for 15 s after its last new region).

NOT progress, because each keeps printing during a stall: `[GCLK]` (guest clock tracks wall
clock even in MicroBug), `[HB]`, `[NK-SPLIT] alive`, ordinary compiles and cache flushes,
`[MMIO]` stats, repeated `[BOOT] no visible/actionable Shut Down dialog` lines, and our own
`[POWER-RECEIPT]` samples.

Census over retained boot logs under /Users/Shared/macemu/dumps (2026-10-20; scratch census,
not a gate; a boot copied to two places counts twice; evidence in
/Users/Shared/macemu/dumps/i2502-shutdown-wait-20261020/): in 1,112 logs whose request was
acknowledged, the largest silence between progress events was p50 2.5 s, p99 22.1 s, max
76.7 s, and 3 exceeded 60 s (two VM-on runs and one instrumented golden seal run, all of which
exited inside their bound). In the unacknowledged logs the MicroBug stalls (#2502 10-19
controls) were silent 62-75 s from the request to the end of the log, the #2082 post-confirm
hang F2 137-147 s, the 10-17 golden stall 110 s and the #2524 rep1 stall 117 s.
PROGRESS_WINDOW_S = 60 s therefore extends none of those stalls at a 90 s base, while the
10-20 failing boundary (largest gap 15.5 s) would have kept extending.

Limits, so a later edit does not widen them
-------------------------------------------
* Progress is NOT completion: an extension never scores PASS. Only the process exiting does,
  and every caller still applies its own exit-code and POWERDOWN checks to that exit.
* The region printer is the JIT's. Without the JIT (NS_USE_JIT=0), or on lanes whose code runs
  outside that compile path (VM-on arena/ijit, where two 2026-10-10 passing VM-on runs printed
  no region for 60-77 s), progress is blind, so the wait falls back to the base timeout -- the
  pre-#2502 behaviour -- and a timeout there is FAIL as before. Blindness can only shorten the
  wait, never turn a timeout into UNMEASURED.
* "Progress at the cap" means an event within PROGRESS_WINDOW_S of the cap. It does not show
  the guest would have finished, and UNMEASURED does not show the guest is healthy.
* The load threshold replaces the legacy `load5 <= 4` proxy with dynamic P-core occupancy
  (`cluster-type == "P"` from `IODeviceTree:/cpus` via Mach `host_processor_info`) and XNU
  `proc_pid_rusage(emu_pid, RUSAGE_INFO_V4)` scheduler starvation:
  `(d_cpu / d_wall < 0.40) AND ((d_runnable - d_cpu) / d_wall > 0.30 OR pcore_non_self_busy > 75.0%)`.
  An unreadable load/rusage metric is missing evidence, not a quiet host: it scores FAIL.
"""

from __future__ import annotations

import math
import os
import re
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Mapping

_TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

from sheeplib import host_load  # noqa: E402

SCHEMA = "shutdown-wait/1"

# See the module docstring for the evidence behind each value.
PROGRESS_WINDOW_S = 60.0
EXTENSION_STEP_S = 30.0
PROGRESS_CAP_S = 300.0
# Legacy fallback ceiling when unit tests pass an explicit load5 scalar without v2 telemetry.
LOAD5_CONFOUND_THRESHOLD = 4.0
CPU_SHARE_CONFOUND_MAX = host_load.CPU_SHARE_CONFOUND_MAX
STARVATION_CONFOUND_MIN = host_load.STARVATION_CONFOUND_MIN
PCORE_NON_SELF_CONFOUND_MIN = host_load.PCORE_NON_SELF_CONFOUND_MIN
# Total wait cap in seconds from the request; values <= the caller's base disable extension.
CAP_ENV = "NS_E2E_SHUTDOWN_PROGRESS_CAP_S"
POLL_S = 1.0

LOAD_CONFOUNDED = "load-confounded shutdown"
TIMEOUT_TEXT = "authentic guest shutdown timed out"

_REQUEST = re.compile(r"^\[BOOT\] host (shutdown|restart) requested")
_PHASES = (
    ("keyUp", "[BOOT] Power key up"),
    ("modalCandidate", "[BOOT] modal candidate"),
    ("actionReady", "[BOOT] action control ready"),
    ("confirmSent", "[BOOT] confirming stable"),
    ("resent", "[BOOT] dialog still modal"),
    ("dialogLost", "[BOOT] Shut Down dialog disappeared"),
    ("dialogCleared", "[BOOT] dialog cleared"),
    ("acknowledged", "[CUDA] authentic guest"),
    ("acknowledged", "[PMU] authentic guest"),
)
_REGION = re.compile(r"^\[JIT [0-9.]+s\] first compile in 64KB region ([0-9a-fA-F]{8})")
_APP = re.compile(r"^\[APP\] frontApp='([^']*)' modal=(\d+) win=\S+ title='([^']*)'")
_HB_CPU = re.compile(r"^\[HB [^\]]*\].*?\bcpu=(\d+)%")
_RECEIPT = re.compile(r"^\[POWER-RECEIPT\] when=(\S+)")


@dataclass(frozen=True)
class WaitPolicy:
    base_s: float
    step_s: float = EXTENSION_STEP_S
    cap_s: float = PROGRESS_CAP_S
    window_s: float = PROGRESS_WINDOW_S
    load5_threshold: float = LOAD5_CONFOUND_THRESHOLD
    cpu_share_threshold: float = CPU_SHARE_CONFOUND_MAX
    starvation_threshold: float = STARVATION_CONFOUND_MIN
    pcore_non_self_threshold: float = PCORE_NON_SELF_CONFOUND_MIN

    @classmethod
    def for_base(cls, base_s: float, env: Mapping[str, str] | None = None) -> "WaitPolicy":
        """The default policy for one call site, honouring the CAP_ENV opt-out.

        A malformed CAP_ENV value raises: silently falling back to a default would make a run
        claim a cap it did not use.
        """
        env = os.environ if env is None else env
        cap = PROGRESS_CAP_S
        raw = env.get(CAP_ENV)
        if raw is not None and raw.strip() != "":
            try:
                cap = float(raw)
            except ValueError as exc:
                raise ValueError(f"{CAP_ENV}={raw!r} is not a number of seconds") from exc
            if cap != cap or cap < 0:
                raise ValueError(f"{CAP_ENV}={raw!r} must be a non-negative number of seconds")
        return cls(base_s=float(base_s), cap_s=max(float(base_s), cap))

    def to_dict(self) -> dict[str, float]:
        return {
            "baseS": self.base_s,
            "stepS": self.step_s,
            "capS": self.cap_s,
            "progressWindowS": self.window_s,
            "load5Threshold": self.load5_threshold,
            "cpuShareThreshold": self.cpu_share_threshold,
            "starvationThreshold": self.starvation_threshold,
            "pcoreNonSelfThreshold": self.pcore_non_self_threshold,
        }


class ProgressScanner:
    """Turn boot-log text, fed incrementally, into in-band shutdown progress events.

    Pure: no clock, no I/O. `feed()` takes the next chunk of text (which may end mid-line) and
    the caller's notion of "now", and returns the progress events completed by that chunk.
    """

    def __init__(self) -> None:
        self._partial = ""
        self.armed = False
        self.request_kind: str | None = None
        self._phases: set[str] = set()
        self._apps: set[tuple[str, str, str]] = set()
        self.regions = 0
        self.confirmed = False
        self.acknowledged = False
        self.last_hb_cpu_percent: int | None = None
        self.receipts: list[str] = []

    def feed(self, text: str, now: float) -> list[dict[str, object]]:
        data = self._partial + text
        lines = data.split("\n")
        self._partial = lines.pop()
        events: list[dict[str, object]] = []
        for line in lines:
            event = self._line(line.rstrip("\r"))
            if event is not None:
                event["t"] = now
                events.append(event)
        return events

    def _line(self, line: str) -> dict[str, object] | None:
        if not self.armed:
            match = _REQUEST.match(line)
            if match:
                self.armed = True
                self.request_kind = match.group(1)
            return None
        hb = _HB_CPU.match(line)
        if hb:
            self.last_hb_cpu_percent = int(hb.group(1))
            return None
        if _RECEIPT.match(line):
            if len(self.receipts) < 16:
                self.receipts.append(line[:400])
            return None
        region = _REGION.match(line)
        if region:
            self.regions += 1
            return {"kind": "region", "detail": region.group(1).lower()}
        for name, prefix in _PHASES:
            if line.startswith(prefix):
                if name == "acknowledged" and "acknowledged" not in line:
                    return None
                if name == "confirmSent":
                    self.confirmed = True
                if name == "acknowledged":
                    self.acknowledged = True
                if name in self._phases:
                    return None
                self._phases.add(name)
                return {"kind": "phase", "detail": name}
        app = _APP.match(line)
        if app:
            key = (app.group(1), app.group(2), app.group(3))
            if key in self._apps:
                return None
            self._apps.add(key)
            return {"kind": "app", "detail": f"{key[0]}|modal={key[1]}|{key[2]}"[:120]}
        return None


def next_deadline(policy: WaitPolicy, deadline_s: float, elapsed_s: float,
                  since_progress_s: float) -> float | None:
    """At an expired deadline, return the extended deadline, or None to stop waiting.

    Extends by one step only when the last progress event is within the window and the cap has
    not been reached. All values are seconds since the request.
    """
    if since_progress_s > policy.window_s or deadline_s >= policy.cap_s:
        return None
    return min(max(deadline_s, elapsed_s) + policy.step_s, policy.cap_s)


def classify_expiry(
    policy: WaitPolicy,
    since_progress_s: float,
    load5: float | None = None,
    *,
    telemetry: Mapping[str, float | None] | None = None,
) -> tuple[str, str]:
    """Verdict and reason for a wait that expired without the process exiting.

    Never PASS. UNMEASURED needs BOTH in-band progress within the window at the final deadline
    AND load-confounded scheduler starvation / P-core saturation (or explicit legacy load5 > 4
    when unit tests supply a scalar load5 without v2 telemetry); anything else is FAIL.
    """
    progressing = since_progress_s <= policy.window_s
    if not progressing:
        if since_progress_s == math.inf:
            return "FAIL", ("shutdown stalled: no in-band progress after the request "
                            f"(window {policy.window_s:.0f} s)")
        return "FAIL", (f"shutdown stalled: no in-band progress for {since_progress_s:.0f} s "
                        f"(window {policy.window_s:.0f} s)")
    if telemetry is not None:
        assessment = host_load.assess_load_confound(
            d_wall=telemetry.get("d_wall"),
            d_cpu=telemetry.get("d_cpu"),
            d_runnable=telemetry.get("d_runnable"),
            pcore_non_self_busy=telemetry.get("pcore_non_self_busy"),
            cpu_share_threshold=policy.cpu_share_threshold,
            starvation_threshold=policy.starvation_threshold,
            pcore_threshold=policy.pcore_non_self_threshold,
        )
        if not assessment.readable:
            return "FAIL", (
                "slow shutdown: in-band progress continued to the cap but host P-core/"
                "rusage telemetry was unreadable (missing evidence is not a quiet host)"
            )
        if assessment.confounded:
            return "UNMEASURED", (
                f"{LOAD_CONFOUNDED}: in-band progress continued to the "
                f"{policy.cap_s:.0f} s cap ({assessment.reason})"
            )
        return "FAIL", (
            f"slow shutdown: in-band progress continued to the {policy.cap_s:.0f} s "
            f"cap without scheduler starvation ({assessment.reason})"
        )
    if load5 is None:
        return "FAIL", ("slow shutdown: in-band progress continued to the cap but host load "
                        "was unreadable (missing evidence is not a quiet host)")
    if load5 > policy.load5_threshold:
        return "UNMEASURED", (f"{LOAD_CONFOUNDED}: in-band progress continued to the "
                              f"{policy.cap_s:.0f} s cap at load5={load5:.2f} > "
                              f"{policy.load5_threshold:g}")
    return "FAIL", (f"slow shutdown: in-band progress continued to the {policy.cap_s:.0f} s "
                    f"cap on a host at load5={load5:.2f} <= {policy.load5_threshold:g}")


def read_load() -> dict[str, float] | None:
    """load1/load5 from the kernel (the same source as `sysctl -n vm.loadavg`)."""
    try:
        load1, load5, _load15 = os.getloadavg()
    except OSError:
        return None
    return {"load1": round(load1, 2), "load5": round(load5, 2)}


@dataclass
class WaitResult:
    policy: WaitPolicy
    exit_code: int | None = None
    verdict: str = "EXITED"
    reason: str = ""
    elapsed_s: float = 0.0
    deadline_s: float = 0.0
    since_progress_s: float = math.inf
    armed: bool = False
    extensions: list[dict[str, object]] = field(default_factory=list)
    events: list[dict[str, object]] = field(default_factory=list)
    event_count: int = 0
    regions: int = 0
    confirmed: bool = False
    load: dict[str, dict[str, float] | None] = field(default_factory=dict)
    telemetry: dict[str, object] | None = None
    hb_cpu_percent: int | None = None
    receipts: list[str] = field(default_factory=list)

    @property
    def timed_out(self) -> bool:
        return self.exit_code is None

    @property
    def unmeasured(self) -> bool:
        return self.verdict == "UNMEASURED"

    def error_text(self) -> str:
        """The failure line for a timed-out wait; keeps the historical phrase greppable."""
        if self.unmeasured:
            return f"UNMEASURED: {self.reason}; {TIMEOUT_TEXT} at the cap"
        return f"{TIMEOUT_TEXT} ({self.reason})"

    def to_dict(self) -> dict[str, object]:
        return {
            "schema": SCHEMA,
            "policy": self.policy.to_dict(),
            "outcome": "exited" if self.exit_code is not None else "timeout",
            "exitCode": self.exit_code,
            "verdict": self.verdict,
            "reason": self.reason,
            "elapsedS": round(self.elapsed_s, 1),
            "finalDeadlineS": round(self.deadline_s, 1),
            # None: no progress event at all since the request.
            "sinceLastProgressS": (None if self.since_progress_s == math.inf
                                   else round(self.since_progress_s, 1)),
            "requestSeenInLog": self.armed,
            "extensions": self.extensions,
            "progressEvents": self.event_count,
            "newJitRegions": self.regions,
            "confirmSeen": self.confirmed,
            "firstProgressEvents": self.events[:40],
            "load": self.load,
            "hostTelemetry": self.telemetry,
            "lastHeartbeatCpuPercent": self.hb_cpu_percent,
            "powerReceipts": self.receipts,
        }


class LogTail:
    """Incremental reader of a growing log file from a byte offset (no run identity: the
    caller supplies the path it already bound to the run)."""

    def __init__(self, path: Path | None, start: int | None = None) -> None:
        self.path = path
        self.offset = start if start is not None else self.size(path)

    @staticmethod
    def size(path: Path | None) -> int:
        try:
            return path.stat().st_size if path is not None else 0
        except OSError:
            return 0

    def read(self) -> str:
        if self.path is None:
            return ""
        try:
            with self.path.open("rb") as handle:
                handle.seek(self.offset)
                data = handle.read()
        except OSError:
            return ""
        # A trailing partial line is consumed here and buffered by ProgressScanner.feed().
        self.offset += len(data)
        return data.decode("utf-8", errors="replace")


class TextTail:
    """Incremental view of a callable returning the whole log text so far (sse2e Runner)."""

    def __init__(self, text: Callable[[], str]) -> None:
        self._text = text
        self.offset = len(text())

    def read(self) -> str:
        current = self._text()
        chunk = current[self.offset:]
        self.offset = len(current)
        return chunk


def popen_poll(proc: subprocess.Popen) -> Callable[[float], int | None]:
    def poll(timeout: float) -> int | None:
        try:
            return proc.wait(timeout=max(0.0, timeout))
        except subprocess.TimeoutExpired:
            return None
    poll._proc = proc  # type: ignore[attr-defined]
    return poll


def _emu_pid_from_log_path(log_path: Path | None) -> int | None:
    if log_path is None:
        return None
    try:
        lease_path = log_path.parent.parent.parent / "lease"
        if not lease_path.is_file():
            return None
        fields: dict[str, str] = {}
        for line in lease_path.read_text(errors="replace").splitlines():
            k, sep, v = line.partition("=")
            if sep:
                fields[k] = v
        rundir = fields.get("rundir", "")
        emu_pid = fields.get("emu_pid", "")
        if not rundir or not emu_pid.isdigit() or "end" in fields:
            return None
        if Path(rundir).resolve() == log_path.parent.resolve():
            return int(emu_pid)
    except OSError:
        return None
    return None


def _resolve_emu_pid(
    *,
    emu_pid: int | None,
    poll: Callable[[float], int | None],
    read_log: Callable[[], str] | None,
) -> int | None:
    if emu_pid is not None and int(emu_pid) > 0:
        return int(emu_pid)
    if read_log is not None:
        log_self = getattr(read_log, "__self__", None)
        log_path = getattr(log_self, "path", None)
        if isinstance(log_path, Path):
            from_lease = _emu_pid_from_log_path(log_path)
            if from_lease is not None:
                return from_lease
    proc = getattr(poll, "_proc", None)
    if proc is not None and hasattr(proc, "pid"):
        args = getattr(proc, "args", None)
        exe = args[0] if isinstance(args, (list, tuple)) and args else (
            args.split()[0] if isinstance(args, str) and args else ""
        )
        if os.path.basename(str(exe)) == "SheepShaver":
            return int(proc.pid)
    return None


def _take_live_snap(emu_pid: int | None) -> tuple[host_load.CpuLoadSnapshot, host_load.PidRusageSnapshot] | None:
    if emu_pid is None:
        return None
    try:
        cpu_snap = host_load.sample_processor_load()
        ru_snap = host_load.sample_pid_rusage(emu_pid)
        return (cpu_snap, ru_snap)
    except host_load.HostLoadError:
        return None


def _compute_live_telemetry(
    prev: tuple[host_load.CpuLoadSnapshot, host_load.PidRusageSnapshot] | None,
    curr: tuple[host_load.CpuLoadSnapshot, host_load.PidRusageSnapshot] | None,
) -> dict[str, object]:
    if prev is None or curr is None:
        return {
            "d_wall": None,
            "d_cpu": None,
            "d_runnable": None,
            "pcore_non_self_busy": None,
        }
    try:
        topo = host_load.resolve_cpu_topology()
        ru_delta = host_load.compute_rusage_delta(prev[1], curr[1])
        occ = host_load.compute_pcore_occupancy(
            prev[0],
            curr[0],
            topo.p_cores,
            self_cpu_s=ru_delta.d_cpu,
            d_wall_s=ru_delta.d_wall,
        )
        return {
            "emu_pid": ru_delta.pid,
            "p_cores": list(occ.p_cores),
            "topology_source": topo.source,
            "d_wall": round(ru_delta.d_wall, 6),
            "d_cpu": round(ru_delta.d_cpu, 6),
            "d_runnable": round(ru_delta.d_runnable, 6),
            "d_instructions": ru_delta.d_instructions,
            "cpu_share": round(ru_delta.cpu_share, 4),
            "starvation": round(ru_delta.starvation, 4),
            "pcore_busy_pct": occ.pcore_busy_pct,
            "pcore_non_self_busy": occ.pcore_non_self_busy,
            "overall_idle_pct": occ.overall_idle_pct,
        }
    except host_load.HostLoadError:
        return {
            "d_wall": None,
            "d_cpu": None,
            "d_runnable": None,
            "pcore_non_self_busy": None,
        }


_V2_TELEMETRY_KEYS = ("d_wall", "d_cpu", "d_runnable", "pcore_non_self_busy")


def _has_v2_telemetry_keys(mapping: Mapping[str, object] | None) -> bool:
    return mapping is not None and all(k in mapping for k in _V2_TELEMETRY_KEYS)


def wait_for_shutdown(*, poll: Callable[[float], int | None],
                      read_log: Callable[[], str] | None,
                      policy: WaitPolicy,
                      clock: Callable[[], float] = time.monotonic,
                      load: Callable[[], dict[str, float] | None] = read_load,
                      emu_pid: int | None = None,
                      telemetry: Callable[[], Mapping[str, float | None] | None] | None = None,
                      ) -> WaitResult:
    """Wait for the process to exit after a shutdown request, extending only on progress.

    `poll(t)` blocks up to t seconds and returns the exit code or None. `read_log()` returns
    the log text written since its previous call (None: no log, so no extension). Call this
    immediately after sending the request; `clock` zero is taken here.
    """
    start = clock()
    scanner = ProgressScanner()
    result = WaitResult(policy=policy)
    result.load["request"] = load()
    deadline = policy.base_s
    # None until the first progress event: the request itself is not progress, so a guest
    # that never answers it is never extended, even at a base shorter than the window.
    last_progress: float | None = None

    use_live_v2 = telemetry is None and load is read_load
    target_pid = _resolve_emu_pid(emu_pid=emu_pid, poll=poll, read_log=read_log) if use_live_v2 else None
    older_snap = _take_live_snap(target_pid) if use_live_v2 else None
    older_t = start
    newer_snap: tuple[host_load.CpuLoadSnapshot, host_load.PidRusageSnapshot] | None = None
    newer_t = start

    def since(now: float) -> float:
        return math.inf if last_progress is None else now - last_progress

    def drain(now: float) -> None:
        nonlocal last_progress
        if read_log is None:
            return
        events = scanner.feed(read_log(), now)
        if scanner.confirmed and "confirm" not in result.load:
            result.load["confirm"] = load()
        if events:
            last_progress = now
            result.event_count += len(events)
            for event in events:
                if len(result.events) < 40:
                    result.events.append({**event, "t": round(event["t"] - start, 1)})

    def finish(code: int | None, now: float) -> WaitResult:
        result.exit_code = code
        result.elapsed_s = now - start
        result.deadline_s = deadline
        result.since_progress_s = since(now)
        result.armed = scanner.armed
        result.regions = scanner.regions
        result.confirmed = scanner.confirmed
        result.hb_cpu_percent = scanner.last_hb_cpu_percent
        result.receipts = list(scanner.receipts)
        return result

    while True:
        now = clock()
        code = poll(min(POLL_S, max(0.0, start + deadline - now)))
        now = clock()
        drain(now)
        if use_live_v2 and target_pid is not None:
            if newer_snap is None and now - older_t >= 15.0:
                newer_snap = _take_live_snap(target_pid)
                newer_t = now
            elif newer_snap is not None and now - newer_t >= 15.0:
                older_snap, older_t = newer_snap, newer_t
                newer_snap = _take_live_snap(target_pid)
                newer_t = now
        if code is not None:
            result.verdict = "EXITED"
            return finish(code, now)
        elapsed = now - start
        if elapsed < deadline:
            continue
        quiet = since(now)
        extended = next_deadline(policy, deadline, elapsed, quiet)
        if extended is None:
            # One last read: a line printed between the final poll and here still counts.
            drain(clock())
            now = clock()
            load_now = load()
            result.load["timeout"] = load_now
            telemetry_now: Mapping[str, object] | None = None
            if telemetry is not None:
                telemetry_now = telemetry()
                result.telemetry = dict(telemetry_now) if telemetry_now is not None else {
                    "d_wall": None, "d_cpu": None, "d_runnable": None, "pcore_non_self_busy": None,
                }
            elif _has_v2_telemetry_keys(load_now):
                telemetry_now = load_now
                result.telemetry = dict(load_now)  # type: ignore[arg-type]
            elif use_live_v2:
                prev_snap = newer_snap if (newer_snap is not None and now - newer_t >= 5.0) else older_snap
                end_snap = _take_live_snap(target_pid)
                telemetry_now = _compute_live_telemetry(prev_snap, end_snap)
                result.telemetry = dict(telemetry_now)
            if telemetry_now is not None or telemetry is not None or use_live_v2:
                verdict, reason = classify_expiry(
                    policy,
                    since(now),
                    None if load_now is None else load_now.get("load5"),
                    telemetry=result.telemetry,
                )
            else:
                verdict, reason = classify_expiry(
                    policy, since(now), None if load_now is None else load_now["load5"])
            result.verdict, result.reason = verdict, reason
            return finish(None, now)
        result.extensions.append({
            "atS": round(elapsed, 1), "newDeadlineS": round(extended, 1),
            "sinceLastProgressS": round(quiet, 1), "load": load(),
        })
        deadline = extended


def pid_poll(pid: int) -> Callable[[float], int | None]:
    """`poll` for a process that is NOT our child (ss-slot-boot.sh's stop-after watcher).

    Returns 0 once `pid` is gone. The real exit status belongs to the parent that reaps it
    (the wrapper's own `wait` records EXIT=), so the CLI below reports exitCode as null.
    Relies on that parent reaping promptly: an unreaped zombie still answers kill(pid, 0).
    """
    def poll(timeout: float) -> int | None:
        end = time.monotonic() + max(0.0, timeout)
        while True:
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                return 0
            except PermissionError:
                pass  # alive, owned by someone else: keep waiting
            if time.monotonic() >= end:
                return None
            time.sleep(min(0.2, max(0.0, end - time.monotonic())))
    return poll


def main(argv: list[str] | None = None) -> int:
    """Request ONE guest Shut Down (SIGUSR1 to an exact emulator PID) and wait for its exit.

    The same request every e2e lifecycle runner sends: the emulator injects the ADB Power
    key, confirms the guest's own Shut Down dialog and exits on OP_POWEROFF. Used by
    ss-slot-boot.sh --stop-after. The log offset is taken BEFORE the signal, so only lines
    printed after the request count as progress. The bound is fixed (--cap defaults to
    --base): a stop-after run asked for a short end, not the e2e progress extension.
    Prints the WaitResult JSON; exit 0 = the process exited, 1 = still running at the bound.
    """
    import argparse
    import json
    import signal as _signal
    ap = argparse.ArgumentParser(description=main.__doc__)
    ap.add_argument("--pid", type=int, required=True)
    ap.add_argument("--log", type=Path, required=True)
    ap.add_argument("--base", type=float, required=True, help="seconds to wait after the request")
    ap.add_argument("--cap", type=float, default=None, help="progress-extension cap (default: --base)")
    args = ap.parse_args(argv)
    policy = WaitPolicy(base_s=args.base, cap_s=max(args.base, args.cap or args.base))
    tail = LogTail(args.log)
    os.kill(args.pid, _signal.SIGUSR1)
    result = wait_for_shutdown(
        poll=pid_poll(args.pid),
        read_log=tail.read,
        policy=policy,
        emu_pid=args.pid,
    )
    record = result.to_dict()
    record["exitCode"] = None  # not our child; see pid_poll
    print(json.dumps(record, indent=2))
    return 0 if record["outcome"] == "exited" else 1


if __name__ == "__main__":
    raise SystemExit(main())
