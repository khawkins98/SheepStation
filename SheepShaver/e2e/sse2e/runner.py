"""Spawn the emulator, capture stderr, and guarantee teardown."""
from __future__ import annotations

import atexit
import datetime
import os
import re
import signal
import subprocess
import sys
import threading
import time
import weakref
from pathlib import Path
from typing import Any

# The doctors and this runner must report ONE verdict about the host GUI session; the shared
# measurement lives in sheeplib. e2e is deliberately not installed as a package, so expose
# SheepShaver/tools the same way sse2e/bootvol.py does.
TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
from sheeplib import readiness  # noqa: E402


def binary_build_info(emulator: str) -> str:
    """One-line "when was this binary built" line, printed at the start of a run so you can confirm
    you're testing the binary you just built — not a stale one. Uses the binary's mtime (set by the
    link step) and warns if any emulator source file is newer (you forgot to `make build-ss`)."""
    p = Path(emulator)
    if not p.exists():
        return f"emulator binary not found: {emulator} — run `make build-ss`"
    mtime = p.stat().st_mtime
    built = datetime.datetime.fromtimestamp(mtime).strftime("%Y-%m-%d %H:%M:%S")
    age = max(0.0, time.time() - mtime)
    age_str = (f"{age/60:.0f} min ago" if age < 3600
               else f"{age/3600:.1f} h ago" if age < 86400 else f"{age/86400:.1f} d ago")
    msg = f"emulator: built {built} ({age_str})"
    try:
        if _source_newer_than(mtime, p):
            msg += "  — WARNING: emulator source is NEWER; run `make build-ss` (or `make e2e`)"
    except Exception:
        pass  # staleness check is best-effort; never block a run on it
    return msg


def binary_freshness_error(emulator: str | Path) -> str | None:
    """Return a fail-closed stale/missing-binary error for measured campaigns.

    Ordinary journeys keep the historical warning because they can rebuild via
    Make. A host-exclusive measurement must acquire the lease before doing any
    CPU-heavy work, so its public target launches an already-built binary and
    uses this check instead of compiling ahead of the lease owner.
    """
    path = Path(emulator)
    if not path.is_file():
        return f"emulator binary not found: {path}; build it before entering the benchmark queue"
    try:
        if _source_newer_than(path.stat().st_mtime, path):
            return f"emulator binary is older than its sources: {path}; build it before entering the benchmark queue"
    except OSError as exc:
        return f"cannot verify emulator binary freshness for {path}: {exc}"
    return None


def _source_newer_than(mtime: float, emulator: Path) -> bool:
    """True if any compiled-language emulator input is newer than the binary."""
    unix = emulator.resolve().parent                       # …/SheepShaver/src/Unix
    roots = [unix.parent, unix.parents[2] / "BasiliskII" / "src" / "SDL"]  # SheepShaver/src, BasiliskII/src/SDL
    # This is a conservative measurement gate, not Make's dependency engine.
    # Include every source/header language present in the emulator build so a
    # changed C, C++, Objective-C, or assembly input cannot admit stale bytes.
    suffixes = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx",
                ".m", ".mm", ".s", ".S", ".asm", ".inc", ".in"}
    for root in roots:
        if not root.is_dir():
            continue
        for source in root.rglob("*"):
            if source.is_file() and source.suffix in suffixes and source.stat().st_mtime > mtime:
                return True
    return False


def gui_session_ok() -> bool:
    """True if a GUI (Aqua) session is available for the emulator's SDL window.

    CONSERVATIVE — returns True on any uncertainty so it never false-blocks a legitimate run; only
    returns False when macOS clearly reports a non-GUI context (a bare SSH session, a launchd
    daemon). Lets a run fail fast with a clear message instead of waiting out the 90s boot timeout
    (the SDL window can't open without an active WindowServer).

    The MEASUREMENT is `sheeplib.readiness.aqua_session_name()` — the same one both doctors report,
    so a run and a doctor can never disagree about this machine's session type. The POLICY above
    (uncertainty = go) stays here, and is deliberately more permissive than the doctors' WARN."""
    name = readiness.aqua_session_name()
    return not (name and name != "Aqua")


def is_configured(emulator: str) -> bool:
    """True if the autoconf build tree has been configured (config.status sits next to the binary).
    `make build-ss` FAILS on an un-configured tree, so the doctor / run can point at the one-time
    `configure` step instead of a cryptic build error."""
    return (Path(emulator).resolve().parent / "config.status").exists()


def disk_holders(path: str) -> list[int]:
    """PIDs holding `path` open (via `lsof -t`); empty if free or lsof absent."""
    try:
        out = subprocess.run(["lsof", "-t", "--", path], capture_output=True, text=True)
        return [int(p) for p in out.stdout.split()]
    except (FileNotFoundError, ValueError):
        return []


def preflight(*boot_images: str, read_only: bool = False) -> str | None:
    """Fail closed when an explicitly requested boot image is already in use.

    `read_only=True` (CD/ISO media) skips the refusal: the emulator opens read-only media with a
    shared lock and, if that is contended, retries unlocked (`shared/Unix/sys_unix.cpp`, "read-only
    media cannot be corrupted by concurrent access"), so two runs may share one ISO. Writable
    images keep the refusal -- the emulator takes an exclusive lock and would boot to "?".

    This legacy direct-runner preflight owns only the media named by its caller. It must never kill
    SheepShaver processes by name: another checkout, slot, benchmark, or interactive user session
    may own them. Slot launchers and the machine-wide benchmark lease provide broader concurrency
    control and exact-PID teardown where a workflow needs it.
    """
    if read_only:
        return None
    for img in boot_images:
        if not img:
            continue
        holders = disk_holders(img)
        # Exclude our own process just in case; any other holder means the image is in use.
        holders = [p for p in holders if p != os.getpid()]
        if holders:
            return (f"boot image {img!r} is held open by pid(s) {holders} — refusing to launch "
                    f"(SheepShaver couldn't get the disk → would boot to the '?' icon).")
    return None


# Mirrors _wt_explicit_ref/_wt_branch_ref in ss-slot-boot.sh, so a slot window and an e2e window
# name the same work the same way; see the comment there for why a bare number counts only in a
# branch, and only at the start of a path segment (`qemu_922` is Mac OS 9.2.2, not issue #922).
_EXPLICIT_REF = (r"#([0-9]{3,5})(?![0-9])",
                 r"(?:^|[^0-9A-Za-z])(?:[iI]|[pP][rR])([0-9]{3,5})(?![0-9])")
_BRANCH_SEGMENT_REF = r"(?:^|/)([0-9]{3,5})(?:-|/|$)"


def _issue_ref(text: str, *, branch: bool = False) -> str | None:
    """`#2043` from an explicit `#2043`/`i2043`/`pr2043`; with branch=True also `fix/2043-x`."""
    for pattern in _EXPLICIT_REF + ((_BRANCH_SEGMENT_REF,) if branch else ()):
        m = re.search(pattern, text)
        if m:
            return f"#{m.group(1)}"
    return None


def _git(bindir: Path, *args: str) -> str:
    # GIT_DIR/GIT_WORK_TREE override `git -C` and would name the caller's repository. Any
    # failure is swallowed: the title is cosmetic and must never abort an e2e run.
    env = {k: v for k, v in os.environ.items() if k not in ("GIT_DIR", "GIT_WORK_TREE")}
    try:
        out = subprocess.run(["git", "-C", str(bindir), *args], capture_output=True,
                             text=True, timeout=5, env=env)
    except (OSError, subprocess.SubprocessError):
        return ""
    return out.stdout.strip() if out.returncode == 0 else ""


def _checkout_branch(binary: str) -> str | None:
    """The branch checked out where the binary lives (`@<sha>` if detached); None outside git."""
    bindir = Path(binary).parent
    if not bindir.is_dir():
        return None
    branch = _git(bindir, "rev-parse", "--abbrev-ref", "HEAD")
    if branch == "HEAD":
        sha = _git(bindir, "rev-parse", "--short", "HEAD")
        branch = f"@{sha}" if sha else ""
    return branch or None


def window_title_env(argv: list[str], env: dict[str, str] | None,
                     script: str | None = None) -> dict[str, str] | None:
    """Return the child env with NS_WINDOW_TITLE naming the e2e script that launched it (#849).

    An e2e boot used to be indistinguishable on screen from a slot boot or the user's own
    instance — every window carried the same generic title. That matters beyond tidiness: the
    slot protocol's reap tooling must never touch an e2e run (it holds no lease), so "which
    window is the e2e one?" is a question with consequences.

    Three deliberate non-actions:
      - a caller-supplied NS_WINDOW_TITLE is left alone (explicit beats derived);
      - ss-slot-boot.sh launches are skipped — the wrapper derives its own title from --label,
        and an inherited value here would silently outrank the slot number it puts on screen;
      - env=None stays None unless we have something to add, so callers that deliberately
        inherit the parent environment keep doing exactly that.
    """
    if env is not None and "NS_WINDOW_TITLE" in env:
        return env
    if os.environ.get("NS_WINDOW_TITLE"):
        return env
    if any("ss-slot-boot" in str(a) for a in argv):
        return env
    name = script or Path(sys.argv[0]).stem or "e2e"
    merged = dict(os.environ if env is None else env)
    # Same shape as a slot window (`slot N · #ISSUE · branch · label`), so a screen of mixed
    # windows can be traced back to the issue and worktree behind each one. The script name
    # rarely carries an issue number, so the branch is usually where the ref comes from.
    branch = _checkout_branch(argv[0]) if argv else None
    ref = _issue_ref(name) or (_issue_ref(branch, branch=True) if branch else None) or "#?"
    merged["NS_WINDOW_TITLE"] = " · ".join(
        ["e2e", ref, *([branch] if branch else []), name])
    return merged


# #1938: the emulator log a run retains in its result dir, on PASS as well as FAIL.  An
# armed run (NS_GUEST_CLOCK, NS_VIRT_TICK, ...) can only prove it was armed from its own
# receipts, and before this a passing `make e2e` kept no log at all.  Bounded so a chatty
# diagnostic run cannot fill the disk: 8 MiB comfortably holds a normal smoke boot whole.
RETAINED_LOG_MAX_BYTES = 8 * 1024 * 1024
TRUNCATION_MARKER = "[E2E-LOG] TRUNCATED"


def write_bounded_log(text: str, path: Path, max_bytes: int = RETAINED_LOG_MAX_BYTES) -> dict:
    """Write ``text`` to ``path``, keeping at most ~``max_bytes`` of it.

    Over the bound it keeps the HEAD and the TAIL (half the budget each, cut at line
    boundaries) around one ``[E2E-LOG] TRUNCATED ...`` line naming the omitted byte count:
    arming receipts print at launch and exit receipts ([TICK-HEALTH], [GCLK], [AUDIO]) at
    teardown, so the middle is the part a verdict can lose.  A file with no marker line is
    the whole log.  Returns what was kept, for the caller's receipt line.
    """
    data = text.encode("utf-8", errors="replace")
    total = len(data)
    path.parent.mkdir(parents=True, exist_ok=True)
    if total <= max_bytes:
        path.write_bytes(data)
        return {"path": str(path), "bytes_total": total, "bytes_kept": total, "truncated": False}
    half = max(1, max_bytes // 2)
    head = data[:half]
    cut = head.rfind(b"\n")
    head = head[:cut + 1] if cut >= 0 else head
    tail = data[total - half:]
    cut = tail.find(b"\n")
    tail = tail[cut + 1:] if 0 <= cut < len(tail) - 1 else tail
    omitted = total - len(head) - len(tail)
    marker = (f"{TRUNCATION_MARKER}: kept the first {len(head)} and last {len(tail)} bytes of "
              f"{total}; {omitted} bytes omitted in between (bound {max_bytes})\n").encode()
    path.write_bytes(head + marker + tail)
    return {"path": str(path), "bytes_total": total, "bytes_kept": len(head) + len(tail),
            "truncated": True}


_ACTIVE_RUNNERS: "weakref.WeakSet[Runner]" = weakref.WeakSet()
_CLEANUP_HOOKS_INSTALLED = False
_CLEANUP_LOCK = threading.Lock()


def _kill_process_group(pgid: int, sig: int) -> None:
    if pgid <= 0:
        return
    try:
        os.killpg(pgid, sig)
    except (ProcessLookupError, PermissionError, OSError):
        pass


def _cleanup_active_runners() -> None:
    for active in list(_ACTIVE_RUNNERS):
        try:
            active.terminate()
        except Exception:
            pass


def _ensure_cleanup_hooks() -> None:
    global _CLEANUP_HOOKS_INSTALLED
    with _CLEANUP_LOCK:
        if not _CLEANUP_HOOKS_INSTALLED:
            atexit.register(_cleanup_active_runners)
            if threading.current_thread() is threading.main_thread():
                for sig in (signal.SIGTERM, signal.SIGHUP):
                    try:
                        prev = signal.getsignal(sig)
                        if prev is signal.SIG_DFL:
                            def _on_term(signum, _frame, _sig=sig):
                                _cleanup_active_runners()
                                raise SystemExit(128 + signum)
                            signal.signal(sig, _on_term)
                    except (ValueError, OSError):
                        pass
            _CLEANUP_HOOKS_INSTALLED = True


def thread_qos_env(argv: list[str], env: dict[str, str] | None) -> dict[str, str] | None:
    """Default NS_THREAD_QOS=interactive for direct SheepShaver boots (#219), preserving overrides."""
    if not argv or any("ss-slot-boot" in str(a) for a in argv):
        return env
    if Path(argv[0]).name != "SheepShaver":
        return env
    if env is not None and "NS_THREAD_QOS" in env:
        return env
    if env is None and "NS_THREAD_QOS" in os.environ:
        return env
    merged = dict(os.environ if env is None else env)
    merged.setdefault("NS_THREAD_QOS", "interactive")
    return merged


class Runner:
    def __init__(self, argv: list[str], env: dict[str, str] | None = None):
        self.argv = argv
        self.env = thread_qos_env(argv, window_title_env(argv, env))
        from . import session
        if self.env is None and session.resolve_console_transport() in ("shm", "rpc"):
            self.env = dict(os.environ)
        session.apply_console_transport_env(self.env)
        self._proc: subprocess.Popen | None = None
        self._pgid: int | None = None
        self._buf: list[str] = []
        self._lock = threading.Lock()
        self._reader: threading.Thread | None = None
        self.was_killed = False

    def __enter__(self) -> "Runner":
        return self

    def __exit__(self, *_args: object) -> None:
        self.terminate()

    def start(self) -> None:
        # Capture BOTH streams merged: the boot-ready signal is on stderr, but the
        # "Shutdown complete." clean-exit marker (OP_POWEROFF) is on stdout. observe.py
        # needs both, so merge stderr into stdout and drain the one pipe.
        # Isolate the child in its own session/process group so any wrapper or
        # descendant SheepShaver process cannot survive parent timeout/SIGTERM
        # reparented to PID 1.
        _ensure_cleanup_hooks()
        self._proc = subprocess.Popen(
            self.argv,
            env=self.env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            start_new_session=True,
        )
        pid = getattr(self._proc, "pid", None)
        self._pgid = pid if isinstance(pid, int) and pid > 0 else None
        _ACTIVE_RUNNERS.add(self)
        self._reader = threading.Thread(target=self._drain, daemon=True)
        self._reader.start()

    def _drain(self) -> None:
        assert self._proc and self._proc.stdout
        for line in self._proc.stdout:
            with self._lock:
                self._buf.append(line)

    def log_text(self) -> str:
        # If the process has exited, ensure the background reader thread has drained the pipe (#3436).
        if self._proc and self._proc.poll() is not None and self._reader and self._reader.is_alive():
            self._reader.join(timeout=2.0)
        with self._lock:
            return "".join(self._buf)

    def save_log(self, path: Path, max_bytes: int = RETAINED_LOG_MAX_BYTES) -> dict:
        """Retain this run's merged stdout/stderr at ``path`` (bounded; see
        write_bounded_log).  Call it whatever the verdict was."""
        return write_bounded_log(self.log_text(), path, max_bytes)

    def is_running(self) -> bool:
        """Whether the launched wrapper/emulator process is still alive."""
        return self._proc is not None and self._proc.poll() is None

    def attach_console(
        self,
        *,
        timeout: float = 15.0,
        legacy_port: int | None = None,
        console_transport: str | None = None,
        session_id: int = 1,
    ):
        """Attach the active console (``vnc`` or ``shm``/``rpc``) for this child process."""
        from . import rpc, session
        from .vnc import Vnc

        transport = session.resolve_console_transport(console_transport)
        if transport == "vnc":
            if legacy_port is None or legacy_port <= 0:
                raise ValueError(f"Runner.attach_console() requires legacy_port for vnc transport, got {legacy_port!r}")
            if not session.wait_for_port(legacy_port, timeout=timeout):
                raise RuntimeError(f"VNC port {legacy_port} did not accept connections")
            return Vnc(port=legacy_port)
        deadline = time.monotonic() + float(timeout)
        endpoint = None
        while True:
            endpoint = rpc.socket_path_from_log(self.log_text())
            if endpoint is not None:
                break
            if not self.is_running():
                raise RuntimeError("emulator exited before publishing C2.0 RPC endpoint")
            if time.monotonic() >= deadline:
                raise RuntimeError("timed out waiting for C2.0 RPC endpoint in runner log")
            time.sleep(0.1)
        remaining = max(0.5, deadline - time.monotonic())
        expected_pid = self._proc.pid if self._proc is not None else None
        rpc_client = rpc.RpcClient.connect(endpoint, timeout=remaining)
        try:
            return session.attach_console(
                rpc_client,
                console_transport=transport,
                session_id=session_id,
                expected_peer_pid=expected_pid,
                timeout=remaining,
                owns_rpc=True,
            )
        except Exception:
            try:
                rpc_client.close()
            except Exception:
                pass
            raise

    def request_shutdown(self) -> None:
        """Ask the guest to cleanly shut down via the host->guest hook.

        Sends SIGUSR1; the emulator's idle hook injects the ADB Power key + Return, so the
        guest runs its real shutdown (flush/unmount) from its own event loop. No VNC needed.
        """
        if self._proc and self._proc.poll() is None:
            try:
                os.kill(self._proc.pid, signal.SIGUSR1)
            except ProcessLookupError:
                pass  # the guest exited between poll() and kill() — nothing to signal

    def request_restart(self) -> None:
        """Ask the guest to cleanly restart via SIGHUP signal (Issue #447).

        Sends SIGHUP; the emulator's idle hook injects the ADB Power key + 'R', so the
        guest runs its real restart (flush/unmount -> Cuda RESET_SYSTEM -> CPU unwind)
        from its own event loop.
        """
        if self._proc and self._proc.poll() is None:
            try:
                os.kill(self._proc.pid, signal.SIGHUP)
            except ProcessLookupError:
                pass


    def wait(self, timeout: float) -> int | None:
        """Return exit code, or None if it did not exit within `timeout`."""
        assert self._proc
        start = time.monotonic()
        try:
            code = self._proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            return None
        # Once the child process exits, join the stdout reader thread so all output is buffered (#3436).
        if self._reader is not None:
            remaining = max(0.0, timeout - (time.monotonic() - start))
            self._reader.join(timeout=min(remaining, 5.0))
        return code

    def terminate(self) -> None:
        """Tear down a timed-out run, escalating to the child process group.

        The normal argv starts with tools/sheep, whose TERM handler forwards to
        ss-slot-boot.sh.  Giving that chain a chance to run is what releases the
        slot lease and lets the emulator flush its diagnostics.  After the grace
        window (or when a direct child exited abnormally), kill the dedicated
        session process group so no descendant SheepShaver can leak to PID 1.
        """
        if not self._proc:
            return
        pgid = self._pgid
        self._pgid = None
        try:
            if self._proc.poll() is None:
                self.was_killed = True
                self._proc.terminate()
                try:
                    self._proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    if pgid is not None:
                        _kill_process_group(pgid, signal.SIGKILL)
                    self._proc.kill()
                    self._proc.wait(timeout=5)
        finally:
            if pgid is not None:
                _kill_process_group(pgid, signal.SIGKILL)


def attach_runner_console(
    emu: Any,
    *,
    legacy_port: int,
    vnc_factory: Any = None,
    timeout: float = 15.0,
):
    """Attach active console for a ``Runner`` (or mock guest in unit tests)."""
    from . import session

    if session.resolve_console_transport() == "vnc":
        if vnc_factory is None:
            from .vnc import Vnc as vnc_factory
        return vnc_factory(port=legacy_port)
    return emu.attach_console(timeout=timeout, legacy_port=legacy_port)
