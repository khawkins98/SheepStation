"""Per-run VNC ports for the direct-launch e2e runners (parallel boots, #2216 follow-up).

WHY (technical): the direct runners (run_smoke.py, run_workload.py, run_benchmark.py, ...)
hard-coded VNCPORT 5950..5955, several sharing 5950, so two of them on one host collided on
the listener and the VNC client could drive the WRONG guest. Slot-wrapper boots already get
5900+slot. Plain terms: every direct e2e run now claims its own port, so up to
NS_BOOT_SHARED_MAX outcome-only runs can share the host (HOW-WE-WORK "Boots").

HOW: a port is claimed by an exclusive, non-blocking flock(2) on $NS_E2E_PORT_ROOT/<port>.lock,
held on an open descriptor for the life of the process, then checked free by binding
127.0.0.1:<port>. The kernel drops the lock when the process exits by ANY path (os._exit,
SIGKILL, crash), so there is no stale claim to detect or reclaim. The file carries the
holder's pid for humans only; nothing reads it to decide ownership. NS_E2E_VNCPORT pins an
explicit port; NS_E2E_FIXED_VNCPORT=1 restores the runner's historical fixed port.

WHY flock and not the #2221 mkdir claim: reclaiming a dead mkdir claim was check-then-rmtree,
so two reclaimers could delete each other's fresh claim and both use one port; a runner that
died between mkdir and writing its owner file leaked that port forever; and a dead owner whose
pid was reused looked live. A kernel lock has none of those states. Lock files are never
unlinked: unlinking would let a waiter lock an orphaned inode while a newcomer locks a new one.
A live legacy mkdir claim ($NS_E2E_PORT_ROOT/<port>/owner, from a checkout before this change)
is still honoured as taken, read-only.

NOT ESTABLISHED: exclusivity against processes that never claim here (an old checkout, a
hand-launched emulator). The bind check catches a listener that already exists, not one that
starts after it. The descriptor is close-on-exec, so the emulator child does not hold it; the
claim lasts exactly as long as the runner process.
"""
from __future__ import annotations

import atexit
import fcntl
import os
import signal
import socket
import subprocess
import sys
from collections.abc import Sequence
from pathlib import Path

_TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))
import ns_flock  # noqa: E402

POOL = range(5960, 6000)          # clear of the slot range 5900+N (0..15) and legacy 5950-5955
_CLAIMS: list[int] = []           # this process's locked descriptors, closed by release_all()


def _root() -> Path:
    return Path(os.environ.get("NS_E2E_PORT_ROOT", "/tmp/ns-e2e-vncports"))


def _alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def _free(port: int) -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        try:
            s.bind(("127.0.0.1", port))
        except OSError:
            return False
    return True


def _legacy_claim_live(port: int) -> bool:
    """A pre-flock checkout's mkdir claim whose owner pid is alive (never reclaimed here)."""
    try:
        for line in (_root() / str(port) / "owner").read_text().splitlines():
            if line.startswith("pid="):
                return _alive(int(line[4:]))
    except (OSError, ValueError):
        pass
    return False


def _claim(port: int, root: Path | None = None) -> int | None:
    """Return a descriptor holding the port's #3021-hardened flock under `root`,
    or None if another process holds it or the root/entry is unsafe."""
    if root is None:
        root = _root()
        if _legacy_claim_live(port):
            return None
    try:
        return ns_flock.claim_port_lock(root, port)
    except OSError:
        return None


def release_all() -> None:
    """Drop this process's claims. harness.hard_exit() calls it explicitly for symmetry; the
    kernel also drops the locks when the process exits, os._exit included. Safe to call more
    than once."""
    global _WEBDRIVER_PORT
    _WEBDRIVER_PORT = None     # a released claim must not be handed out again from the cache
    while _CLAIMS:
        try:
            os.close(_CLAIMS.pop())
        except OSError:
            pass


def vnc_port(legacy: int) -> int:
    """Return this run's VNC port; `legacy` is the runner's historical fixed port."""
    explicit = os.environ.get("NS_E2E_VNCPORT", "")
    if explicit:
        return int(explicit)
    if os.environ.get("NS_E2E_FIXED_VNCPORT") == "1":
        return legacy
    root = _root()
    root.mkdir(parents=True, exist_ok=True)
    try:
        root.chmod(0o1777)
    except OSError:
        pass
    for port in POOL:
        claim = _claim(port)
        if claim is None:
            continue
        if not _free(port):
            os.close(claim)
            continue
        _CLAIMS.append(claim)
        atexit.register(release_all)
        print(f"  [e2e] VNC on port {port} (per-run; NS_E2E_VNCPORT pins one)", file=sys.stderr)
        return port
    raise RuntimeError(f"no free e2e VNC port in {POOL.start}-{POOL.stop - 1} "
                       f"(claims under {root}); set NS_E2E_VNCPORT to pin one")


# ---- packaged-WebView WebDriver ports (#3683) ---------------------------------------------------
#
# WHY (technical): the packaged app's embedded WebDriver server (tauri-plugin-wdio-webdriver)
# binds TAURI_WEBDRIVER_PORT, which @wdio/tauri-service defaults to 4445. When that port is taken
# the plugin only logs and the app runs WITHOUT a driver, while the service's readiness poll of
# 127.0.0.1:<port>/status succeeds at once against whichever app does hold it. Two WebView runs
# on one host therefore shared one session: one drove the other's Library and both failed as if
# the product were broken. Plain terms: every WebView run now gets its own driver port, claimed
# exactly the way vnc_port() claims VNC ports above.
#
# HOW: the same flock claim + bind probe as vnc_port(), on its own pool and claim root so the
# two allocators never contend. The pool starts above 4445 so a checkout older than this change
# (still on the 4445 default) cannot land on a claimed port. TAURI_WEBDRIVER_PORT pins one
# explicitly; the service and the plugin already honour that variable. One claim per process:
# the golden path runs several wdio stages one after another, and they reuse it.
#
# NOT ESTABLISHED: exclusivity against a launcher that never claims here (an older checkout, a
# hand-run wdio). test/webview/wdio.conf.ts's onPrepare preflight and post-session identity check
# are the fail-closed backstops.
WEBDRIVER_POOL = range(4450, 4500)
_WEBDRIVER_PORT: int | None = None


class PortUnavailable(RuntimeError):
    """No usable WebDriver port: the pool is exhausted or the explicit pin is malformed.

    A HOST/harness condition, never a product result. Runners turn it into their own
    FATAL-HARNESS / UNMEASURED verdict instead of a traceback (#3697 review)."""


def _webdriver_root() -> Path:
    return Path(os.environ.get("NS_E2E_WEBDRIVER_PORT_ROOT", "/tmp/ns-e2e-webdriverports"))


def _claim_from(pool: range, root: Path) -> tuple[int, int] | None:
    """Lock and bind-probe the first free port in `pool` under `root`: (port, descriptor)."""
    root.mkdir(parents=True, exist_ok=True)
    try:
        root.chmod(0o1777)
    except OSError:
        pass
    for port in pool:
        claim = _claim(port, root)
        if claim is None:
            continue
        if not _free(port):
            os.close(claim)
            continue
        return port, claim
    return None


def webdriver_port() -> int:
    """Return this process's packaged-WebView WebDriver port, held until the process exits."""
    global _WEBDRIVER_PORT
    explicit = os.environ.get("TAURI_WEBDRIVER_PORT", "")
    if explicit:
        return _parse_pin(explicit)
    if _WEBDRIVER_PORT is not None:
        return _WEBDRIVER_PORT
    root = _webdriver_root()
    claimed = _claim_from(WEBDRIVER_POOL, root)
    if claimed is None:
        raise PortUnavailable(
            f"FATAL-HARNESS: no free WebDriver port in {WEBDRIVER_POOL.start}-"
            f"{WEBDRIVER_POOL.stop - 1} (claims under {root}); the WebView run is UNMEASURED. "
            "Let other WebView runs finish, or set TAURI_WEBDRIVER_PORT to pin a free port")
    port, claim = claimed
    _CLAIMS.append(claim)
    atexit.register(release_all)
    _WEBDRIVER_PORT = port
    print(f"  [e2e] WebDriver on port {port} (per-run; TAURI_WEBDRIVER_PORT pins one)",
          file=sys.stderr)
    return port


def _parse_pin(raw: str) -> int:
    try:
        port = int(raw)
    except ValueError:
        port = 0
    if not 1 <= port <= 65535:
        raise PortUnavailable(
            f"FATAL-HARNESS: TAURI_WEBDRIVER_PORT={raw!r} is not a TCP port number; "
            "the WebView run is UNMEASURED")
    return port


def with_webdriver_port(env: dict[str, str]) -> dict[str, str]:
    """`env` with TAURI_WEBDRIVER_PORT set to this run's claimed (or explicitly pinned) port.
    Raises PortUnavailable (FATAL-HARNESS) for a malformed pin or an exhausted pool."""
    if env.get("TAURI_WEBDRIVER_PORT"):
        return {**env, "TAURI_WEBDRIVER_PORT": str(_parse_pin(env["TAURI_WEBDRIVER_PORT"]))}
    return {**env, "TAURI_WEBDRIVER_PORT": str(webdriver_port())}


def run_with_webdriver_port(command: Sequence[str], env: dict[str, str] | None = None) -> int:
    """Run `command` as a child while this parent keeps the claimed WebDriver flock held.

    WHY Popen and not os.execvp: `_claim()` opens lock descriptors with `O_CLOEXEC` so the
    wdio/app descendants never keep a port claimed after the launcher exits. Replacing this process
    with `os.execvp` would close that descriptor at once and drop the lock before `wdio` started
    (#3698). Keeping Python as the waiting parent holds the flock across the whole child lifetime.
    """
    argv = list(command)
    if not argv:
        raise ValueError("command must not be empty")
    child_env = with_webdriver_port(dict(os.environ if env is None else env))
    child: subprocess.Popen[bytes] | None = None
    previous_handlers: dict[int, object] = {}

    def _forward_signal(signum: int, _frame: object) -> None:
        if child is not None and child.poll() is None:
            try:
                child.send_signal(signum)
            except ProcessLookupError:
                pass

    for sig in (signal.SIGINT, signal.SIGTERM):
        previous_handlers[sig] = signal.getsignal(sig)
        signal.signal(sig, _forward_signal)

    try:
        child = subprocess.Popen(argv, env=child_env)
        rc = child.wait()
        return 128 + (-rc) if rc < 0 else rc
    finally:
        for sig, handler in previous_handlers.items():
            signal.signal(sig, handler)
        release_all()


def isolate_vnc_port(vm_home: Path) -> int:
    """Rewrite a VM bundle's prefs to a kernel-flocked free VNC port (#39).

    Claims a unique port from POOL via vnc_port() (holding its #3021-hardened
    flock for the runner's lifetime) so concurrent isolated app libraries (e.g.
    e2e-nvram --backend app) never race on VNC ports under shared admission.
    """
    port = vnc_port(5900)
    prefs_path = vm_home / "prefs"
    if prefs_path.is_file():
        lines = [line for line in prefs_path.read_text().splitlines()
                 if not line.startswith("vncport ")]
        prefs_path.write_text("\n".join([*lines, f"vncport {port}"]) + "\n")
    return port


def main(argv: Sequence[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    if args and args[0] == "run-webdriver":
        args = args[1:]
    if args and args[0] == "--":
        args = args[1:]
    if not args:
        print("usage: python3 -m sse2e.ports -- <command> [args...]", file=sys.stderr)
        return 2
    try:
        return run_with_webdriver_port(args)
    except PortUnavailable as exc:
        print(str(exc), file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
