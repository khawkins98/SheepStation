"""Per-run VNC ports for direct e2e runners (parallel boots)."""
import fcntl
import os
import signal
import socket
import subprocess
import sys
import tempfile
from pathlib import Path

import pytest

from sse2e import ports


@pytest.fixture
def root(tmp_path, monkeypatch):
    claims = tmp_path / "claims"
    monkeypatch.setenv("NS_E2E_PORT_ROOT", str(claims))
    monkeypatch.delenv("NS_E2E_VNCPORT", raising=False)
    monkeypatch.delenv("NS_E2E_FIXED_VNCPORT", raising=False)
    # Private claim directories isolate the real flock checks, while all of
    # these cases still bind the same TCP pool. Keep sibling tests from
    # placing a listener between a case's bind probe and its allocator call.
    mutex = Path(tempfile.gettempdir()) / f"newsheep-e2e-port-fixture-{os.getuid()}.lock"
    with mutex.open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        try:
            yield claims
        finally:
            ports.release_all()


def test_explicit_and_fixed_overrides(monkeypatch):
    monkeypatch.setenv("NS_E2E_VNCPORT", "5977")
    assert ports.vnc_port(5950) == 5977
    monkeypatch.delenv("NS_E2E_VNCPORT")
    monkeypatch.setenv("NS_E2E_FIXED_VNCPORT", "1")
    assert ports.vnc_port(5950) == 5950


def test_two_claims_in_one_process_get_distinct_ports(root):
    a = ports.vnc_port(5950)
    b = ports.vnc_port(5950)
    assert a != b and a in ports.POOL and b in ports.POOL
    assert (root / f"{a}.lock").read_text() == f"pid={os.getpid()}\n"
    ports.release_all()


def _lock_is_free(root, port):
    fd = os.open(root / f"{port}.lock", os.O_RDONLY | os.O_CREAT)    # flock needs no write access
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    except OSError:
        return False
    finally:
        os.close(fd)


def _first_bindable():
    """The port the allocator will try first on THIS host right now. A parallel e2e run may
    hold a VNC listener on POOL.start, so tests must not assume it is free."""
    for port in ports.POOL:
        if ports._free(port):
            return port
    pytest.skip("no bindable port in the e2e VNC pool")


def _holder(root, hold_code="import time; time.sleep(60)"):
    """A separate process that claims a port and prints it."""
    code = ("import sys; sys.path.insert(0, %r); from sse2e import ports; "
            "print(ports.vnc_port(5950), flush=True); " % str(Path(__file__).resolve().parents[1])
            + hold_code)
    p = subprocess.Popen([sys.executable, "-c", code], env={**os.environ},
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    return p, int(p.stdout.readline())


def test_a_port_held_by_another_live_process_is_skipped(root):
    p, held = _holder(root)
    try:
        assert ports.vnc_port(5950) != held
    finally:
        ports.release_all()
        p.kill()
        p.wait()


def test_a_sigkilled_holder_frees_its_port_without_any_reclaim(root):
    # The #2221 mkdir claim needed a racy check-then-rmtree reclaim after a crash.
    p, held = _holder(root)
    p.send_signal(signal.SIGKILL)
    p.wait()
    assert _lock_is_free(root, held)
    assert ports.vnc_port(5950) == held
    ports.release_all()


def test_a_crash_before_the_pid_is_written_does_not_leak_the_port(root):
    # An empty lock file (holder died before writing its pid) is not a claim.
    root.mkdir(parents=True)
    port = _first_bindable()
    (root / f"{port}.lock").write_text("")
    assert ports.vnc_port(5950) == port
    ports.release_all()


def test_an_unwritable_lock_file_is_locked_read_only_not_fatal(root):
    # A lock file created by another uid (0644) must not abort the allocation.
    root.mkdir(parents=True)
    port = _first_bindable()
    (root / f"{port}.lock").write_text("pid=1\n")
    (root / f"{port}.lock").chmod(0o444)
    try:
        assert ports.vnc_port(5950) == port
        assert not _lock_is_free(root, port)
    finally:
        ports.release_all()
        (root / f"{port}.lock").chmod(0o644)


def test_live_legacy_mkdir_claim_is_honoured_and_dead_one_ignored(root):
    root.mkdir(parents=True)
    first = _first_bindable()
    (root / str(first)).mkdir()
    (root / str(first) / "owner").write_text(f"pid={os.getppid()}\n")    # live
    assert ports.vnc_port(5950) != first
    ports.release_all()
    (root / str(first) / "owner").write_text("pid=999999\n")             # dead
    assert ports.vnc_port(5950) == first
    ports.release_all()


def test_a_port_with_a_live_listener_is_not_handed_out(root):
    port = _first_bindable()
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 0)
    listener.bind(("127.0.0.1", port))
    listener.listen(1)
    try:
        assert ports.vnc_port(5950) != port
    finally:
        ports.release_all()
        listener.close()


def test_claims_are_released_when_the_process_exits(root):
    code = ("import sys; sys.path.insert(0, %r); from sse2e import ports; print(ports.vnc_port(5950))"
            % str(Path(__file__).resolve().parents[1]))
    out = subprocess.run([sys.executable, "-c", code], env={**os.environ},
                         capture_output=True, text=True, check=True, timeout=30)
    port = int(out.stdout.strip())
    assert "[e2e] VNC on port" in out.stderr
    assert _lock_is_free(root, port)


def test_hard_exit_releases_claims_despite_os_exit(root):
    # e2e runners leave through harness.hard_exit() -> os._exit, which skips atexit.
    code = ("import sys; sys.path.insert(0, %r); from sse2e import ports, harness; "
            "print(ports.vnc_port(5950), flush=True); harness.hard_exit(0)"
            % str(Path(__file__).resolve().parents[1]))
    out = subprocess.run([sys.executable, "-c", code], env={**os.environ},
                         capture_output=True, text=True, check=True, timeout=30)
    port = int(out.stdout.strip())
    assert _lock_is_free(root, port), "claim leaked through os._exit"


# ---- packaged-WebView WebDriver ports (#3683) ---------------------------------------------------

@pytest.fixture
def wd_root(tmp_path, monkeypatch):
    claims = tmp_path / "wd-claims"
    monkeypatch.setenv("NS_E2E_WEBDRIVER_PORT_ROOT", str(claims))
    monkeypatch.delenv("TAURI_WEBDRIVER_PORT", raising=False)
    ports.release_all()
    try:
        yield claims
    finally:
        ports.release_all()


def test_webdriver_port_is_claimed_from_its_own_pool_and_reused(wd_root):
    port = ports.webdriver_port()
    assert port in ports.WEBDRIVER_POOL and port != 4445
    assert (wd_root / f"{port}.lock").read_text() == f"pid={os.getpid()}\n"
    # One claim per process: the golden path's wdio stages share it.
    assert ports.webdriver_port() == port
    assert ports.with_webdriver_port({"A": "1"}) == {"A": "1", "TAURI_WEBDRIVER_PORT": str(port)}


def test_webdriver_explicit_pin_wins(wd_root, monkeypatch):
    monkeypatch.setenv("TAURI_WEBDRIVER_PORT", "4471")
    assert ports.webdriver_port() == 4471
    assert ports.with_webdriver_port({"TAURI_WEBDRIVER_PORT": "4472"})["TAURI_WEBDRIVER_PORT"] == "4472"
    assert not wd_root.exists()      # a pinned port claims nothing


def test_two_processes_get_distinct_webdriver_ports(wd_root):
    """The #3683 collision: a second WebView run on the host must not get the first run's port."""
    code = ("import sys; sys.path.insert(0, %r); from sse2e import ports; "
            "print(ports.webdriver_port(), flush=True); import time; time.sleep(60)"
            % str(Path(__file__).resolve().parents[1]))
    holder = subprocess.Popen([sys.executable, "-c", code], env={**os.environ},
                              stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    try:
        theirs = int(holder.stdout.readline())
        ours = ports.webdriver_port()
        assert ours != theirs and theirs in ports.WEBDRIVER_POOL and ours in ports.WEBDRIVER_POOL
    finally:
        holder.kill()
        holder.wait()


def test_a_bound_webdriver_port_is_skipped(wd_root):
    """A listener that never claimed (e.g. an older checkout's app) is skipped by the bind probe."""
    for port in ports.WEBDRIVER_POOL:
        if ports._free(port):
            break
    else:
        pytest.skip("no bindable port in the WebDriver pool")
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", port))
        s.listen()
        assert ports.webdriver_port() != port


def test_exhausted_webdriver_pool_is_a_harness_verdict(wd_root, monkeypatch):
    """#3697 review: no free port is FATAL-HARNESS/UNMEASURED, not a bare RuntimeError."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        s.listen()
        busy = s.getsockname()[1]
        monkeypatch.setattr(ports, "WEBDRIVER_POOL", range(busy, busy + 1))
        with pytest.raises(ports.PortUnavailable, match=r"FATAL-HARNESS: no free WebDriver port.*UNMEASURED"):
            ports.webdriver_port()


@pytest.mark.parametrize("raw", ["abc", "0", "70000", "44.5"])
def test_malformed_webdriver_pin_is_a_harness_verdict(wd_root, monkeypatch, raw):
    monkeypatch.setenv("TAURI_WEBDRIVER_PORT", raw)
    with pytest.raises(ports.PortUnavailable, match="FATAL-HARNESS: TAURI_WEBDRIVER_PORT"):
        ports.webdriver_port()
    monkeypatch.delenv("TAURI_WEBDRIVER_PORT")
    with pytest.raises(ports.PortUnavailable, match="FATAL-HARNESS"):
        ports.with_webdriver_port({"TAURI_WEBDRIVER_PORT": raw})


def test_ports_cli_holds_flock_across_child_and_propagates_exit_code(wd_root, tmp_path):
    """#3698: the CLI wrapper keeps O_CLOEXEC lock fds held in Python while wdio runs."""
    child_script = tmp_path / "probe_child.py"
    report = tmp_path / "report.txt"
    child_script.write_text(
        "import fcntl, os, sys\n"
        "from pathlib import Path\n"
        "port = os.environ['TAURI_WEBDRIVER_PORT']\n"
        "lock_path = Path(os.environ['NS_E2E_WEBDRIVER_PORT_ROOT']) / f'{port}.lock'\n"
        "fd = os.open(lock_path, os.O_RDONLY)\n"
        "try:\n"
        "    try:\n"
        "        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)\n"
        "        locked_by_parent = False\n"
        "    except BlockingIOError:\n"
        "        locked_by_parent = True\n"
        "finally:\n"
        "    os.close(fd)\n"
        "Path(sys.argv[1]).write_text(f'{port}:{locked_by_parent}')\n"
        "raise SystemExit(int(sys.argv[2]))\n"
    )
    e2e_dir = Path(__file__).resolve().parents[1]
    env = {**os.environ, "PYTHONPATH": str(e2e_dir)}
    proc = subprocess.run(
        [sys.executable, "-m", "sse2e.ports", "--", sys.executable, str(child_script), str(report), "7"],
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert proc.returncode == 7
    port_text, locked_text = report.read_text().split(":", 1)
    port = int(port_text)
    assert port in ports.WEBDRIVER_POOL
    assert locked_text == "True", "parent dropped O_CLOEXEC flock before child ran (exec bug)"
    assert _lock_is_free(wd_root, port), "lock remained held after CLI exited"


@pytest.mark.parametrize("publication_delay", [0, 0.15])
def test_ports_cli_forwards_sigterm_and_releases_lock(wd_root, tmp_path, publication_delay):
    ready = tmp_path / "ready"
    got_sigterm = tmp_path / "sigterm"
    child_script = tmp_path / "wait_child.py"
    child_script.write_text(
        "import os, signal, sys, time\n"
        "from pathlib import Path\n"
        "def on_term(_sig, _frame):\n"
        "    Path(sys.argv[2]).write_text('term')\n"
        "    raise SystemExit(143)\n"
        "signal.signal(signal.SIGTERM, on_term)\n"
        # Existence must certify complete content: CI observed the empty file
        # between write_text's create and write. Delay that boundary deliberately.
        "ready = Path(sys.argv[1])\n"
        "pending = ready.with_suffix('.tmp')\n"
        "with pending.open('w') as stream:\n"
        "    time.sleep(float(sys.argv[3]))\n"
        "    stream.write(os.environ['TAURI_WEBDRIVER_PORT'])\n"
        "pending.replace(ready)\n"
        "time.sleep(30)\n"
    )
    e2e_dir = Path(__file__).resolve().parents[1]
    wrapper = subprocess.Popen(
        [sys.executable, "-m", "sse2e.ports", "--", sys.executable, str(child_script),
         str(ready), str(got_sigterm), str(publication_delay)],
        env={**os.environ, "PYTHONPATH": str(e2e_dir)},
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        import time
        deadline = time.monotonic() + 10.0
        while not ready.exists() and time.monotonic() < deadline:
            assert wrapper.poll() is None
            time.sleep(0.05)
        assert ready.exists(), "child never started"
        port = int(ready.read_text())
        wrapper.terminate()
        rc = wrapper.wait(timeout=10)
        assert got_sigterm.read_text() == "term"
        assert rc == 143
        assert _lock_is_free(wd_root, port)
    finally:
        if wrapper.poll() is None:
            wrapper.kill()
            wrapper.wait()


def test_ports_cli_refuses_malformed_pin_without_starting_child(wd_root, tmp_path):
    marker = tmp_path / "ran"
    e2e_dir = Path(__file__).resolve().parents[1]
    proc = subprocess.run(
        [sys.executable, "-m", "sse2e.ports", "--", sys.executable, "-c",
         f"from pathlib import Path; Path({str(marker)!r}).write_text('ran')"],
        env={**os.environ, "PYTHONPATH": str(e2e_dir), "TAURI_WEBDRIVER_PORT": "not-a-port"},
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert proc.returncode == 2
    assert "FATAL-HARNESS: TAURI_WEBDRIVER_PORT" in proc.stderr
    assert not marker.exists()
