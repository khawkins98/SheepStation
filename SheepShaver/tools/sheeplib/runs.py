"""`sheep runs`: which emulators are running right now, and whose are they (#2207).

With several agents booting at once, the maintainer sees a screen of SDL windows and has to map
each back to an issue, a worktree and a log by hand. `ss-reap.sh --list` is the authoritative
census, but it is built for the reap decision: ten lines per slot, including finished ones, and
no log output. This is the at-a-glance view: one row per RUNNING emulator, named the way its
window is named, plus the last line its log printed.

Hard contract: OBSERVE ONLY. Nothing here signals a process, writes, removes or locks anything
under the slot root, connects to VNC, or captures the screen. It reads leases, launch records
and logs, and asks `ps` about processes. That is what lets anyone run it at any moment on a
shared host, including during someone else's timing run. The test pins it by diffing a fixture
slot root before and after.

Deliberately NOT here:
  - the ownership / orphan / PID-reuse state machine. It lives in ss-reap.sh --list and a second
    copy would drift; anything that is not plainly "emulator alive" is left to that census.
  - parsing labels or branches for an issue number. The title the wrapper resolved (#2208) is
    already recorded in the lease's `env=` line and in the emulator's own environment; this
    reads it back rather than re-deriving it, so the row always matches the window.
"""
from __future__ import annotations

import importlib.util
import os
import re
import subprocess
import time
from dataclasses import dataclass
from pathlib import Path

MAX_SLOT = 15   # same bound as ss-reap.sh and ss-slot-boot.sh (#39)
ENDED_WINDOW_S = 15 * 60   # "just ended": long enough to glance back at the boot you watched
# The UI-AUTH exit block (where the $AF0 samples are) measured ~235 KB at the END of a
# ~650 KB boot.log; reading the last 1 MB keeps a 4x margin without reading a 100 MB log whole.
AF0_TAIL_BYTES = 1 << 20

# An env record is space-separated KEY=VALUE tokens, but values (the title, asset paths) can
# contain spaces, so a value runs until the next ` KEY=` token. Same rule as ns-load-ab's
# parse_launch_env. The format is ambiguous, so a label that itself contains ` X=` (say
# `--label "arm A=on"`) is cut there; that only shortens a displayed title.
_NEXT_KEY = re.compile(r" (?=[A-Za-z_][A-Za-z0-9_]*=)")


@dataclass
class Run:
    kind: str            # "slot" or "unleased" (an e2e run or a hand launch; holds no lease)
    where: str           # "slot0" / "pid 1234"
    emu_pid: int
    title: str           # the window title, or the best available stand-in
    elapsed_s: int | None
    timeout_s: int | None
    launcher: str        # the wrapper's parent command: who asked for this boot
    launcher_cwd: str    # ...and where it ran, which names the agent's worktree
    boot_log: Path | None
    last_line: str
    af0: str = ""        # live DSErrCode [$AF0] from AF0-LIVE lines (#2235); "" when not applicable


def env_value(record: str, key: str) -> str | None:
    """The value of KEY in a space-separated env record whose values may contain spaces."""
    for token in _NEXT_KEY.split(" " + record):
        token = token.strip()
        if token.startswith(key + "="):
            return token[len(key) + 1:]
    return None


def read_kv(path: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    try:
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            k, sep, v = line.partition("=")
            if sep:
                out[k] = v   # last wins: the lease appends emu_pid / exit_status later
    except OSError:
        pass
    return out


def _ps(pid: int, field: str) -> str:
    try:
        out = subprocess.run(["ps", "-p", str(pid), "-o", f"{field}="],
                             capture_output=True, text=True, timeout=5)
    except (OSError, subprocess.SubprocessError):
        return ""
    return out.stdout.strip()


def pid_alive(pid: int | None) -> bool:
    if not pid:
        return False
    try:
        os.kill(pid, 0)   # signal 0: existence check only, delivers nothing
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    # A zombie still answers kill(0); it is not a running emulator.
    return not _ps(pid, "stat").startswith("Z")


def is_emulator(pid: int, binary_name: str) -> bool:
    """PID reuse guard: a live pid only counts if it is still the launched binary."""
    return os.path.basename(_ps(pid, "comm")) == binary_name


def last_log_line(path: Path | None, width: int) -> str:
    """The last non-blank line of a log, read from its tail only (boot logs reach 100s of MB)."""
    if path is None:
        return ""
    try:
        with path.open("rb") as f:
            f.seek(0, os.SEEK_END)
            size = f.tell()
            f.seek(max(0, size - 8192))
            chunk = f.read().decode("utf-8", errors="replace")
    except OSError:
        return ""
    for line in reversed(chunk.splitlines()):
        if line.strip():
            return line.strip()[:width]
    return ""


def _strip_interpreter(args: str) -> str:
    # Same reason as ss-reap.sh's describe_pid: a long python path hides the script and its
    # --label, which are the part that identifies the run.
    first, _, rest = args.partition(" ")
    if rest and re.search(r"/[Pp]ython[^/ ]*$", first):
        return rest
    return args


def process_cwd(pid: int) -> str:
    try:
        return os.readlink(f"/proc/{pid}/cwd")   # Linux
    except OSError:
        pass
    try:   # macOS: lsof's field output, the `n` line of the cwd descriptor
        out = subprocess.run(["lsof", "-a", "-p", str(pid), "-d", "cwd", "-Fn"],
                             capture_output=True, text=True, timeout=5).stdout
    except (OSError, subprocess.SubprocessError):
        return ""
    return next((ln[1:] for ln in out.splitlines() if ln.startswith("n")), "")


_SHELLS = {"sh", "bash", "zsh", "dash", "fish"}


def launcher_of(wrapper_pid: int | None) -> tuple[str, str]:
    """Who asked for this boot: the wrapper's parent command.

    An agent usually launches through `zsh -c '<long harness preamble> && ss-slot-boot.sh ...'`,
    and that command line names nothing useful. For a shell parent the working directory is
    shown instead, because agents work in their own worktrees and the directory names the agent.
    """
    if not wrapper_pid:
        return "", ""
    ppid = _ps(wrapper_pid, "ppid")
    if not ppid.isdigit():
        return "", ""
    # The cwd is reported for every launcher: a non-shell launcher's arguments are often
    # relative (`run_smoke.py`, `./tools/sheep boot`), naming the tool but not whose checkout.
    cwd = process_cwd(int(ppid))
    if os.path.basename(_ps(int(ppid), "comm")).lstrip("-") in _SHELLS:
        return "a shell", cwd
    return relative_to_cwd(_strip_interpreter(_ps(int(ppid), "args")), cwd), cwd


def relative_to_cwd(args: str, cwd: str) -> str:
    """The `in` line prints the cwd, so a command that names it again (an absolute path to
    the worktree's own tools, as `sheep boot` launches show) is shortened to the part after
    it; otherwise the repeated path pushed the flags that identify the run off-screen."""
    if not cwd or cwd == "/":   # "/" would turn every absolute command into ./usr/...
        return args
    prefix = cwd.rstrip("/") + "/"
    return "./" + args[len(prefix):] if args.startswith(prefix) else args


def slot_runs(root: Path, now: float, width: int) -> tuple[list[Run], set[int]]:
    runs: list[Run] = []
    leased: set[int] = set()
    for n in range(MAX_SLOT + 1):
        lease = read_kv(root / f"slot{n}" / "lease")
        if not lease:
            continue
        epid = int(lease["emu_pid"]) if lease.get("emu_pid", "").isdigit() else None
        if epid:
            leased.add(epid)
        binary = os.path.basename(lease.get("binary", "")) or "SheepShaver"
        if not (pid_alive(epid) and is_emulator(epid, binary)):
            continue   # finished, orphaned or reused: ss-reap.sh --list owns those states
        start = int(lease["start"]) if lease.get("start", "").isdigit() else None
        # Leases stay on disk for days. If a LATER SheepShaver (say an e2e run) is handed an old
        # lease's pid, it passes both checks above and would be shown under that slot's old
        # title and log. A reused pid belongs to a process started AFTER the original died, so
        # it is younger than the lease -- an "older than the lease" test can never see it (that
        # was #2224's check, and was wrong). ss-slot-boot.sh records the emulator's own start as
        # `emu_start=` (#2246); a process more than 5 s YOUNGER than that is not this lease's
        # emulator, as in ss-reap.sh's kill path (one-sided: "older" can only be a clock step).
        # Leases written before that have no emu_start and fall back to the name check. A
        # mismatch is dropped from `leased`, so the unleased scan lists the process under its
        # own name instead.
        emu_start = int(lease["emu_start"]) if lease.get("emu_start", "").isdigit() else None
        etime = _etime_seconds(_ps(epid, "etime"))
        if emu_start is not None and etime is not None and etime < (now - emu_start) - 5:
            leased.discard(epid)
            continue
        timeout = int(lease["timeout"]) if lease.get("timeout", "").isdigit() else None
        rundir = Path(lease["rundir"]) if lease.get("rundir") else None
        log = rundir / "boot.log" if rundir else None
        wpid = int(lease["wrapper_pid"]) if lease.get("wrapper_pid", "").isdigit() else None
        title = env_value(lease.get("env", ""), "NS_WINDOW_TITLE") or \
            f"slot {n} · {lease.get('label', '?')}"
        runs.append(Run("slot", f"slot{n}", epid, title,
                        int(now - start) if start else None, timeout,
                        *launcher_of(wpid), log, last_log_line(log, width),
                        live_af0(log, int(now - start) if start else None) if log else ""))
    return runs, leased


def process_env(pid: int) -> dict[str, str]:
    """A same-user process's environment: /proc on Linux, `ps -E` on macOS.

    The e2e harness puts its window title there, which is the only place an unleased run
    records it. `ps -E` output is the command line followed by the env, space-joined, so a value
    containing spaces is recovered with the same next-` KEY=` rule as a lease record; a command
    argument shaped like KEY=V could shadow a real key, which is harmless for a display title.
    """
    try:
        raw = Path(f"/proc/{pid}/environ").read_bytes()
        return dict(kv.split("=", 1) for kv in raw.decode(errors="replace").split("\0") if "=" in kv)
    except OSError:
        pass
    try:
        text = subprocess.run(["ps", "-E", "-p", str(pid), "-o", "command="],
                              capture_output=True, text=True, timeout=5).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return {}
    out = {}
    for token in _NEXT_KEY.split(" " + text):
        k, sep, v = token.strip().partition("=")
        if sep and re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", k):
            out[k] = v
    return out


def _etime_seconds(etime: str) -> int | None:
    # ps etime: [[dd-]hh:]mm:ss
    m = re.fullmatch(r"(?:(?:(\d+)-)?(\d+):)?(\d+):(\d+)", etime.strip())
    if not m:
        return None
    d, h, mi, s = (int(x) if x else 0 for x in m.groups())
    return ((d * 24 + h) * 60 + mi) * 60 + s


def unleased_runs(leased: set[int], width: int, name: str = "SheepShaver") -> list[Run]:
    """Emulators outside the slot system (a `make e2e` run, a hand launch).

    `name` is overridable only for the tests: a stand-in process literally named SheepShaver
    would count as a foreign emulator to ss-slot-boot.sh's host-exclusive check and stall a
    real benchmark launch by another agent for as long as it lived.
    """
    try:
        ps = subprocess.run(["ps", "-eo", "pid=,comm="], capture_output=True, text=True,
                            timeout=5).stdout
    except (OSError, subprocess.SubprocessError):
        return []
    runs = []
    for line in ps.splitlines():
        pid_s, _, comm = line.strip().partition(" ")
        if os.path.basename(comm.strip()) != name or not pid_s.isdigit():
            continue
        pid = int(pid_s)
        if pid in leased:
            continue
        # `ps -E` appends the process environment (own-user processes only on macOS). The
        # e2e harness puts its title there, so this row is named like its window.
        title = process_env(pid).get("NS_WINDOW_TITLE") or \
            "(no title: launched outside the harness)"
        # No log line: the e2e runner holds the emulator's output in memory and writes it to
        # its result dir only at exit, so there is nothing on disk to read yet.
        runs.append(Run("unleased", f"pid {pid}", pid, title, _etime_seconds(_ps(pid, "etime")),
                        None, *launcher_of(pid), None, ""))
    return runs


@dataclass
class Ended:
    where: str
    ended_ago_s: int
    title: str
    outcome: str         # how it ended: timed out / exit code / BOOT-VERDICT, or "no verdict"
    af0: str             # DSErrCode [$AF0] as the exit samples recorded it


_SV_MODULE = None


def _screen_verdict_module():
    # One DSErrCode parser, not two: ss-screen-verdict.py owns the [UI-AUTH] line shape and
    # the rule that 0000/ffff are not errors (#1969). Loaded by path (the name has a hyphen),
    # once per process. A failure is returned, not raised: a broken or mid-edit parser must
    # cost the $AF0 field, never the whole board with its live rows.
    global _SV_MODULE
    if _SV_MODULE is None:
        try:
            path = Path(__file__).resolve().parent.parent / "ss-screen-verdict.py"
            spec = importlib.util.spec_from_file_location("ss_screen_verdict", path)
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            mod.dserr_from_log, mod.DSERR_NAMES   # the two names this file relies on
            _SV_MODULE = mod
        except Exception as exc:   # noqa: BLE001 -- any failure means "no parser"
            return f"{type(exc).__name__}: {exc}"
    return _SV_MODULE


def af0_summary(log: Path, armed: bool) -> str:
    """DSErrCode [$AF0] for a finished run, from its exit samples. Never 'clean' by absence.

    `armed` is whether NS_UI_AUTH=1 is in the run's launch record. It only picks the wording
    of an unmeasured result (an ambient export can arm a run without appearing there).
    """
    try:
        with log.open("rb") as f:
            f.seek(0, os.SEEK_END)
            start = max(0, f.tell() - AF0_TAIL_BYTES)
            f.seek(start)
            text = f.read().decode("utf-8", errors="replace")
    except OSError:
        return "unmeasured (no boot.log)"
    # The exit block is printed PER PHASE (ppc-cpu.cpp): phase 0's samples, including its
    # first error, come before phase 1's. A tail that starts between them would keep only a
    # clean phase 1 and turn a bomb into "no error". So a truncated read must contain the
    # block's own BEGIN line, or the answer is unmeasured. Today ~55 KB follows the ~230 KB
    # block, but nothing bounds exit-time output.
    if start > 0 and "[UI-AUTH] BEGIN " not in text and "[UI-AUTH] SNAPSHOT UNAVAILABLE" not in text:
        return f"unmeasured (exit block not within the last {AF0_TAIL_BYTES >> 20} MB)"
    sv = _screen_verdict_module()
    if isinstance(sv, str):
        return f"unmeasured (parser unavailable: {sv})"
    d = sv.dserr_from_log(text)
    # #2245: the parser itself now falls back to AF0-LIVE lines when the exit block is
    # absent (source="live"), and never calls them clean. The board keeps its own
    # wording for that case so the row says where the value came from.
    if d.get("source") == "live" or d["status"] == "unmeasured":
        # #2235: a run that never printed its exit block (a TERM drain that skipped the
        # atexit summary, a snapshot timeout) may still have printed AF0-LIVE lines as it
        # ran, and then those are the only $AF0 record there is. Labelled as such.
        cut = d.get("exit_block") == "incomplete"   # #2251: killed mid-print
        live = _live_reading(text, start == 0, sv.DSERR_NAMES)
        if live is not None:
            return f"{live} -- from live lines, exit block {'cut off' if cut else 'absent'}"
        if cut:
            return "unmeasured (exit block cut off; its error records may be missing)"
        if "[UI-AUTH] SNAPSHOT UNAVAILABLE" in text:
            return "unmeasured (UI-AUTH snapshot unavailable at exit)"
        return ("unmeasured (armed, but no exit samples)" if armed
                else "unmeasured (NS_UI_AUTH=1 not in the launch record)")
    if d["status"] == "clean":
        # Strided samples (100 ms): an error raised and cleared between two samples is
        # missed, and this is not a screen verdict. "No error sampled", never "clean".
        return "no error sampled (" + ">".join(d["transitions"]) + ")"
    first = d["code"]
    out = f"BOMB {first} {sv.DSERR_NAMES.get(first, 'unnamed code')}"
    last = d["transitions"][-1] if d["transitions"] else first
    if last != first:
        out += f", last {last}"
    return out


_AF0_LIVE_RE = re.compile(r"^\[UI-AUTH\] AF0-LIVE t_ms=(\d+) phase=\d+ from=(\w+) to=([0-9a-f]{4})$",
                          re.M)
_AF0_HOLD_RE = re.compile(r"^\[UI-AUTH\] AF0-LIVE HOLD t_ms=(\d+) phase=(\d+) value=([0-9a-f]{4})", re.M)
LIVE_SCAN_BYTES = 8 << 20   # AF0-LIVE lines can be anywhere; a live boot.log is ~0.1-1 MB


def _read_head_tail(log: Path, tail_bytes: int) -> tuple[str, str, bool]:
    """(first 64 KB, last tail_bytes, whether the tail is the whole file)."""
    size = log.stat().st_size
    with log.open("rb") as f:
        head = f.read(64 << 10).decode("utf-8", errors="replace")
        f.seek(max(0, size - tail_bytes))
        tail = f.read().decode("utf-8", errors="replace")
    return head, tail, size <= tail_bytes


def _live_reading(text: str, whole: bool, names: dict, elapsed_s: int | None = None) -> str | None:
    """Summarise AF0-LIVE lines, or None when there are none.

    Truth rules (CLAUDE.md section 4, ss-screen-verdict.py rule 0): an error that cleared
    still counts; a window that does not start at the first sample ("from=none") may have
    lost an earlier error, so it never says "no error"; after the CAP line the emulator
    stopped reporting, so the last printed value is not the current one.
    """
    hits = _AF0_LIVE_RE.findall(text)
    if not hits:
        return None

    def named(code: str) -> str:
        return f"{code} {names.get(code, 'unnamed code')}"

    complete = whole or hits[0][1] == "none"
    capped = "[UI-AUTH] AF0-LIVE CAP" in text
    errors = []   # (seconds after the first sample, code), in order; both ends of each change
    for t, frm, to in hits:
        for code in (frm, to):
            if code not in ("none", "0000", "ffff") and code not in [c for _, c in errors]:
                errors.append((int(t) // 1000, code))
    t_last, _, cur = hits[-1]
    when = f"t+{int(t_last) // 1000}s"
    if capped:
        state = f"last value before the cap {cur} ({when}); current value unknown until exit"
    else:
        state = f"now {cur}, last change {when}"
        # HOLD lines (one per 60 s without a change) are what separate "unchanged" from
        # "sampling stopped": show the latest time sampling was seen alive.
        holds = [h for h in _AF0_HOLD_RE.findall(text) if int(h[0]) > int(t_last)]
        last_seen_s = int(holds[-1][0]) // 1000 if holds else int(t_last) // 1000
        if holds:
            state += f", still sampled at t+{last_seen_s}s (phase {holds[-1][1]})"
        # A HOLD line is due every 60 s. t counts from the first sample, a few seconds after
        # launch, so an elapsed run time 90 s past the last line means sampling has stopped:
        # UI-AUTH is only called while the guest runs in the 68k DR arena (census hook), and
        # a boot that stalls before or leaves it produces no samples at all.
        if elapsed_s is not None and elapsed_s - last_seen_s > 90:
            state += f"; NO SAMPLE for {elapsed_s - last_seen_s}s: sampling stopped, value is stale"
        elif not holds:
            state += ", no later sample line yet"
    if errors:
        first_t, first = errors[0]
        out = f"BOMB {named(first)} at t+{first_t}s; {state}"
    elif complete:
        out = f"no error sampled yet; {state}"
    else:
        out = f"no error in the last {LIVE_SCAN_BYTES >> 20} MB of log (earlier lines not read); {state}"
    return out + " (t = since the first UI-AUTH sample)"


def live_af0(log: Path, elapsed_s: int | None = None) -> str:
    """DSErrCode [$AF0] while the run is still going, from the emulator's AF0-LIVE lines.

    Without any AF0-LIVE line it says why, never implying health.
    """
    try:
        head, text, whole = _read_head_tail(log, LIVE_SCAN_BYTES)
    except OSError:
        return ""
    sv = _screen_verdict_module()
    reading = _live_reading(text, whole, sv.DSERR_NAMES if not isinstance(sv, str) else {}, elapsed_s)
    if reading is not None:
        return reading + " (live)"
    if "[UI-AUTH] UNARMABLE" in head:
        m = re.search(r"\[UI-AUTH\] UNARMABLE ([^;\n]*)", head)
        return f"not sampled (UI-AUTH unarmable: {m.group(1) if m else '?'})"
    if "[UI-AUTH] ARMED" in head:
        return "armed, no live sample yet (or a build from before #2235)"
    return ("not sampled (no [UI-AUTH] ARMED line in the first 64 KB; arming needs "
            "NS_UI_AUTH=1; heavy-finder-v0227-vmon sets it)")


def _outcome(rundir: Path, verdict: dict[str, str]) -> str:
    # `exit=` in the verdict file is the WRAPPER's code for an adjudicated run (PASS=0, FAIL=3,
    # INCONCLUSIVE=4), not the emulator's; only a NONE run records the emulator's own code, and
    # a timed-out run with the NS_TERM_DUMP drain completes as 0. The watchdog's sentinel is
    # never removed, so it is the record that the timeout fired.
    timed_out = (rundir / ".timeout-fired").exists()
    v = verdict.get("verdict", "?")
    parts = ["timed out"] if timed_out else []
    if v == "NONE":
        code = verdict.get("exit", "?")
        if not timed_out or code not in ("0", "124"):
            parts.append(f"emulator exit {code}")
        parts.append("boot verdict NONE (no --expect)")
    else:
        parts.append(f"boot verdict {v}")
    return " · ".join(parts)


def ended_runs(root: Path, now: float, window_s: int = ENDED_WINDOW_S) -> list[Ended]:
    """Slot runs that ended within the window, newest first.

    A rundir's `verdict` file is written by the wrapper as the run ends, so its presence
    means finished and its mtime is the end time. A run stopped by a signal (Ctrl-C, a reap,
    SIGKILL) writes none, so a rundir WITHOUT a verdict whose wrapper is gone is listed too,
    as "no verdict", timed by its boot.log -- leaving it out would make the section look
    complete when it is not. Rundirs, not leases: a lease only remembers its slot's latest run.
    """
    out = []
    for n in range(MAX_SLOT + 1):
        lease = read_kv(root / f"slot{n}" / "lease")
        wpid = int(lease["wrapper_pid"]) if lease.get("wrapper_pid", "").isdigit() else None
        live_rundir = lease.get("rundir", "").rstrip("/") if pid_alive(wpid) else ""
        for rundir in (root / f"slot{n}" / "runs").glob("*/"):
            if str(rundir).rstrip("/") == live_rundir:
                continue   # still running (or still launching): it is a live row, not ended
            verdict_file = rundir / "verdict"
            has_verdict = verdict_file.exists()
            try:
                ended = (verdict_file if has_verdict else rundir / "boot.log").stat().st_mtime
            except OSError:
                continue
            if now - ended > window_s:
                continue
            launch = read_kv(rundir / "launch")
            env = launch.get("env", "")
            title = env_value(env, "NS_WINDOW_TITLE") or f"slot {n} · {launch.get('label', '?')}"
            outcome = (_outcome(rundir, read_kv(verdict_file)) if has_verdict
                       else "no verdict: interrupted or killed (see ss-reap.sh --list)")
            out.append(Ended(f"slot{n}", int(now - ended), title, outcome,
                             af0_summary(rundir / "boot.log", env_value(env, "NS_UI_AUTH") == "1")))
    return sorted(out, key=lambda e: e.ended_ago_s)


def fmt_age(s: int | None) -> str:
    if s is None:
        return "?"
    if s >= 3600:
        return f"{s // 3600}h{(s % 3600) // 60:02d}m"
    if s >= 60:
        return f"{s // 60}m{s % 60:02d}s"
    return f"{s}s"


def keep_tail(text: str, n: int) -> str:
    """Trim from the LEFT: the end of a path (the worktree) is the part that names the agent."""
    n = max(n, 10)
    return text if len(text) <= n else "…" + text[-(n - 1):]


def render(runs: list[Run], width: int, ended: list[Ended] | None = None,
           window_s: int = ENDED_WINDOW_S) -> str:
    lines = [] if runs else ["no emulators running"]
    for r in runs:
        clock = fmt_age(r.elapsed_s)
        if r.timeout_s:
            clock += f" of {fmt_age(r.timeout_s)}"
            if r.elapsed_s is not None and r.elapsed_s > r.timeout_s:
                clock += " OVER"
        lines.append(f"{r.where:<9} {clock:<20} {r.title}")
        if r.launcher:
            lines.append(f"{'':<9} by   {r.launcher[:width - 15]}")
        if r.launcher_cwd:
            lines.append(f"{'':<9} in   {keep_tail(r.launcher_cwd, width - 15)}")
        if r.af0:
            lines.append(f"{'':<9} $AF0 {r.af0[:width - 15]}")
        if r.last_line:
            lines.append(f"{'':<9} log  {r.last_line[:width - 15]}")
        elif r.kind == "unleased":
            lines.append(f"{'':<9} log  (not a slot run: its log is not on disk until it exits)")
    if ended:
        lines.append("")
        lines.append(f"slot runs ended in the last {window_s // 60} min "
                     "($AF0 = DSErrCode from the run's exit samples; not a screen verdict):")
        for e in ended:
            lines.append(f"{e.where:<9} {fmt_age(e.ended_ago_s) + ' ago':<20} {e.title}")
            lines.append(f"{'':<9} {e.outcome[:width - 15]}")
            lines.append(f"{'':<9} $AF0 {e.af0[:width - 20]}")
    lines.append("")
    lines.append("read-only. follow one log: sheep runs --tail SLOT   "
                 "older and stuck slots: ss-reap.sh --list")
    return "\n".join(lines) + "\n"


def board_json(root: Path, now: float, window_s: int = ENDED_WINDOW_S) -> dict:
    """The board as data, for SheepStation's Runs window (#2207) and any other reader.

    Same rows and the same truth rules as the text board: this is a serialisation of
    collect() + ended_runs(), not a second interpretation, so the app and the terminal can
    never disagree about what is running or what an $AF0 reading means.
    """
    width = 400   # untruncated: the reader decides how to fit text
    def row(r) -> dict:
        d = {k: (str(v) if isinstance(v, Path) else v) for k, v in vars(r).items()}
        return d
    return {
        "schema": "sheep-runs/1",
        "generated_at": int(now),
        "ended_window_s": window_s,
        "running": [row(r) for r in collect(root, width)],
        "ended": [row(e) for e in ended_runs(root, now, window_s)],
    }


def collect(root: Path, width: int) -> list[Run]:
    runs, leased = slot_runs(root, time.time(), width)
    return runs + unleased_runs(leased, width)


def boot_log_for_slot(root: Path, slot: int) -> Path | None:
    rundir = read_kv(root / f"slot{slot}" / "lease").get("rundir")
    return Path(rundir) / "boot.log" if rundir else None
