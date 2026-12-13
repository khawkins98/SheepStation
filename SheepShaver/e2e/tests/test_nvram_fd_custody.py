"""Issue #84: on the `make e2e` launch route, only the engine holds the .storage.lock FD."""
from __future__ import annotations

import fcntl
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

from sse2e import hilite, launch_custody, native_nvram
import run_installed_target_check as installed_check


TOOLS = Path(__file__).resolve().parents[2] / "tools"


def _pgid_processes(pgid: int) -> list[tuple[int, str]]:
    res = subprocess.run(
        ["ps", "-axo", "pgid=,pid=,stat="],
        capture_output=True, text=True, check=True, timeout=10,
    )
    pids = []
    for line in res.stdout.splitlines():
        parts = line.strip().split()
        if len(parts) < 3:
            continue
        p_pgid, p_pid, stat_s = int(parts[0]), int(parts[1]), parts[2]
        if p_pgid == pgid and not stat_s.startswith("Z"):
            pids.append(p_pid)
    rows = []
    for pid in pids:
        cmd_res = subprocess.run(
            ["ps", "-ww", "-p", str(pid), "-o", "command="],
            capture_output=True, text=True, timeout=5,
        )
        if cmd_res.returncode == 0:
            rows.append((pid, cmd_res.stdout.strip()))
    return rows


def _pids_holding_lock(lock_path: Path, pids: list[int]) -> dict[int, list[int]]:
    target_stat = os.stat(lock_path.resolve())
    target_id = (target_stat.st_dev, target_stat.st_ino)
    holders: dict[int, list[int]] = {}
    if Path("/proc").is_dir():
        for pid in pids:
            fd_dir = Path(f"/proc/{pid}/fd")
            if not fd_dir.is_dir():
                continue
            fds = []
            for entry in fd_dir.iterdir():
                try:
                    st = os.stat(entry)
                except OSError:
                    continue
                if (st.st_dev, st.st_ino) == target_id:
                    fds.append(int(entry.name))
            if fds:
                holders[pid] = sorted(fds)
        return holders
    if not pids:
        return holders
    res = subprocess.run(
        ["lsof", "-nP", "-p", ",".join(str(p) for p in pids), "-F", "pfn"],
        capture_output=True, text=True, timeout=10,
    )
    cur_pid: int | None = None
    cur_fd: int | None = None
    for line in res.stdout.splitlines():
        if not line:
            continue
        tag, val = line[0], line[1:]
        if tag == "p":
            cur_pid = int(val)
            cur_fd = None
        elif tag == "f":
            cur_fd = int(val) if val.isdigit() else None
        elif tag == "n" and cur_pid is not None and cur_fd is not None:
            try:
                st = os.stat(val)
            except OSError:
                continue
            if (st.st_dev, st.st_ino) == target_id:
                holders.setdefault(cur_pid, []).append(cur_fd)
    return {pid: sorted(fds) for pid, fds in holders.items()}


def _busy(lock_path: Path) -> bool:
    probe = os.open(lock_path, os.O_RDWR)
    try:
        try:
            fcntl.flock(probe, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return False
        except BlockingIOError:
            return True
    finally:
        os.close(probe)


def _engine_exited(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return True
    res = subprocess.run(
        ["ps", "-o", "stat=", "-p", str(pid)],
        capture_output=True, text=True, timeout=5,
    )
    stat_s = res.stdout.strip()
    return not stat_s or stat_s.startswith("Z")


def test_e2e_runners_keep_transition_fd_non_inheritable(tmp_path: Path):
    lock_path = tmp_path / ".storage.lock"
    lock_path.write_bytes(b"")
    opened = os.open(lock_path, os.O_RDWR | os.O_CLOEXEC)
    fd = fcntl.fcntl(opened, fcntl.F_DUPFD_CLOEXEC, 64)
    os.close(opened)
    try:
        # Simulate inherited non-CLOEXEC descriptor handed down by silicon-sheep --nvram-exec.
        os.set_inheritable(fd, True)
        assert hilite.nvram_pass_fds(["--nvram-transition-fd", str(fd)]) == (fd,)
        assert not os.get_inheritable(fd)

        os.set_inheritable(fd, True)
        assert installed_check.launch_overlays([], ["--nvram-transition-fd", str(fd)]) == ([], (fd,))
        assert not os.get_inheritable(fd)
    finally:
        os.close(fd)


def test_e2e_launch_custody_and_boot_lock_only_engine_holds_fd_and_frees_on_exit(
    tmp_path: Path, monkeypatch,
):
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()
    lock_path = bundle / ".storage.lock"
    lock_path.write_bytes(b"")
    opened = os.open(lock_path, os.O_RDWR | os.O_CLOEXEC)
    fcntl.flock(opened, fcntl.LOCK_EX | fcntl.LOCK_NB)
    fd = fcntl.fcntl(opened, fcntl.F_DUPFD_CLOEXEC, 64)

    control = tmp_path / "control"
    control.mkdir()
    stub = tmp_path / "stub_engine.py"
    stub.write_text(
        f"#!{sys.executable}\n"
        "import fcntl, os, pathlib, sys, time\n"
        "ctrl = pathlib.Path(os.environ['NS_E2E_FD_TEST_CTRL'])\n"
        "fd = int(sys.argv[sys.argv.index('--nvram-transition-fd') + 1])\n"
        "fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)\n"
        "print('PowerPC CPU emulator by stub-fd-custody', flush=True)\n"
        "tmp = ctrl / 'engine.pid.tmp'\n"
        "tmp.write_text(str(os.getpid()))\n"
        "tmp.replace(ctrl / 'engine.pid')\n"
        "while not (ctrl / 'release').exists():\n"
        "    time.sleep(0.02)\n",
        encoding="utf-8",
    )
    stub.chmod(0o755)

    prefs = tmp_path / "prefs"
    prefs.write_text("machine newworld\n", encoding="utf-8")
    command = [
        str(TOOLS / "ns-boot-lock.sh"), "shared", "--purpose", "e2e-fd-custody", "--",
        str(TOOLS / "ss-slot-boot.sh"), "--slot", "0", "--timeout", "300", "--grace", "1",
        "--binary", str(stub), "--prefs", str(prefs),
        "--", "--nvram-transition-fd", str(fd),
    ]
    child_env = {
        **os.environ,
        "NS_BOOT_FLOCK_ROOT": str(tmp_path / "boot-flock"),
        "NS_BOOT_LOCK_ROOT": str(tmp_path / "legacy-lock"),
        "NS_BOOT_LOCK_POLL_S": "0.05",
        "NS_SLOTS_ROOT": str(tmp_path / "slots"),
        "NS_HOST_EXCLUSIVE_ROOT": str(tmp_path / "host-ex"),
        "NS_SLOT_ALLOW_NO_DISK": "1",
        "NS_SLOT_STREAM_BOOTLOG": "1",
        "NS_SLOT_CRASH_REPORT_WAIT": "0",
        "NS_E2E_FD_TEST_CTRL": str(control),
    }
    child_env.pop("NS_BOOT_ADMITTED", None)
    child_env.pop("NS_SHEEP_BOOT_NO_TOKEN", None)

    custody = launch_custody.LaunchCustody(
        command,
        directory=tmp_path / "custody",
        pass_fds=hilite.nvram_pass_fds(["--nvram-transition-fd", str(fd)]),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        env=child_env,
    )
    os.close(fd)
    os.close(opened)

    follower_pid: int | None = None
    try:
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not (control / "engine.pid").exists():
            time.sleep(0.02)
        assert (control / "engine.pid").exists(), "stub engine did not start"
        engine_pid = int((control / "engine.pid").read_text().strip())

        def find_follower() -> bool:
            nonlocal follower_pid
            for pid, cmd in _pgid_processes(custody.pid):
                if ".follow-until" in cmd and "python" in cmd.lower():
                    follower_pid = pid
                    return True
            return False

        deadline = time.monotonic() + 15
        while time.monotonic() < deadline and not find_follower():
            time.sleep(0.02)
        assert follower_pid is not None, "follow_bootlog helper did not start"

        rows = _pgid_processes(custody.pid)
        holders = _pids_holding_lock(lock_path, [pid for pid, _ in rows])
        cmds = dict(rows)
        assert holders == {engine_pid: [fd]}, (
            f"expected only engine {engine_pid} holding [{fd}], got: "
            f"{ {pid: (fds, cmds.get(pid, '')) for pid, fds in holders.items()} }"
        )
        assert _busy(lock_path)

        os.kill(follower_pid, signal.SIGSTOP)
        try:
            (control / "release").touch()
            deadline = time.monotonic() + 15
            while time.monotonic() < deadline and not _engine_exited(engine_pid):
                time.sleep(0.02)
            assert _engine_exited(engine_pid), "stub engine did not exit"
            live_cmds = dict(_pgid_processes(custody.pid))
            assert follower_pid in live_cmds, "paused follower exited prematurely"
            assert not _busy(lock_path), (
                f".storage.lock remained held after engine exit while helpers alive: {live_cmds}"
            )
        finally:
            try:
                os.kill(follower_pid, signal.SIGCONT)
            except ProcessLookupError:
                pass
        assert custody.wait(timeout=15) == 0
    finally:
        custody.close()
