#!/usr/bin/env python3
"""ns_lease_reclaim -- remove a dead lock directory without the check-then-remove race (#3022).

Usage (shell callers):
  ns_lease_reclaim.py hostx LOCK_DIR            exit 0 = removed, 1 = kept
  ns_lease_reclaim.py release-orphan LOCK_DIR WRAPPER_PID
Python callers import reclaim_dead_lease() / release_orphaned_boot_lock().

WHY (technical): every remover of the machine-wide benchmark lease ($NS_HOST_EXCLUSIVE_ROOT/lock)
judged its owner dead and then removed the directory by PATH: ns-boot-lock.sh
reclaim_hostx_if_dead, ss-slot-boot.sh wait_for_host_exclusive and run_newworld.py
HostExclusiveLease._reclaim_stale (the golden-path gate's orphan release does the same to the
boot lock). Two waiters that judged the same dead lease could both pass the check. The first
removed it and a new owner claimed it, and then the second removed the NEW owner's live lease.
ss-slot-boot.sh also read `kill -0` EPERM (a live process of another account) as dead. Plain
terms: a gate or timing measurement could start while another run held the "nothing else
runs" lease. This is the boot-token race #3020 fixed, in a second lock.

HOW (#3020's shape): open the lock directory itself O_NOFOLLOW|O_DIRECTORY|O_NONBLOCK and take
a non-blocking flock on it. Require the locked inode to still be the one at the path. Re-read
the owner and re-judge liveness while holding the lock, then unlink the known lease files
through that fd and rmdir. Every reclaimer that uses this helper excludes every other one on
the same inode. A loser finds the lock busy, the path gone or holding a new inode, or a new
live owner, and keeps the lease. EPERM from a liveness probe means alive. An owner_pid that
is present but not a plain pid is kept (fail closed), as ns-boot-lock.sh always did.

Mixed checkouts: older reclaimers do not take this flock, so the original race still
applies when one participates. Directory descriptors bound removal to the accepted parent
and the opened lease; a noncooperating last-instant replacement can still affect rmdir of
an empty name. The process census does not establish that guest media is clean.
"""
from __future__ import annotations

from contextlib import contextmanager

import fcntl
import os
import re
import stat
import subprocess
import sys
import time
from pathlib import Path
from typing import Callable, Iterator

LEASE_FILES = ("evidence.tmp", "evidence.json", "token", "owner_pid")
OWNERLESS_GRACE_S = 5.0   # the Python owner's mkdir-then-write publication gap
_DIR_FLAGS = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | getattr(os, "O_DIRECTORY", 0)
_PID = re.compile(r"[1-9][0-9]{0,9}")


def pid_alive(pid: int) -> bool:
    """kill(pid, 0): EPERM is a live process we may not signal (another account's), not a dead one."""
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except (OSError, ValueError, OverflowError):
        return True   # EPERM and any uncertainty preserve the lease.
    return True


QEMU_NAME = "qemu-system-ppc.*"


def emulator_running_by_name() -> bool:
    """Match process names, so an unrelated waiter merely mentioning QEMU cannot block."""
    for name in (os.environ.get("NS_HOST_EXCLUSIVE_PGREP_NAME") or "SheepShaver",
                 os.environ.get("NS_HOST_EXCLUSIVE_PGREP_QEMU") or QEMU_NAME):
        try:
            # 15 s avoids false-positive "emulator running" timeouts under heavy CI
            # procfs load while still failing closed on a genuinely wedged census.
            rc = subprocess.run(["pgrep", "-x", name], stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL, timeout=15).returncode
        except (OSError, subprocess.TimeoutExpired):
            return True
        if rc != 1:   # Only 1 is a successful census with no matching process.
            return True
    return False


def _test_pause() -> None:
    """Test-only: stop between the re-verify and the removal. Needs BOTH markers (as
    ns-boot-lock.sh's hook), so one stray variable cannot stall a reclaim holding the lock."""
    pause = os.environ.get("NS_LEASE_RECLAIM_TEST_PAUSE_DIR", "")
    if os.environ.get("NS_LEASE_RECLAIM_TEST_HOOKS") != "1" or not pause:
        return
    try:
        Path(pause, f"paused.{os.getpid()}").touch()
    except OSError:
        return
    # Match test HANG_S=120 so a slow contender cannot outlast the pause on loaded runners.
    deadline = time.monotonic() + 120
    while not Path(pause, f"go.{os.getpid()}").exists() and time.monotonic() < deadline:
        time.sleep(0.05)


def _identity(st: os.stat_result) -> tuple[int, int]:
    return st.st_dev, st.st_ino


def _open_parent(path: Path, *, shared_endpoint: bool) -> int:
    """Bind the parent through trusted ancestors, as boot admission does (#3026)."""
    todo = list(path.absolute().parts[1:])
    fd = os.open("/", _DIR_FLAGS)
    links = 0
    try:
        while todo:
            part = todo.pop(0)
            if part in ("", "."):
                continue
            if part == "..":
                raise OSError("parent traversal is unsupported")
            entry = os.stat(part, dir_fd=fd, follow_symlinks=False)
            if stat.S_ISLNK(entry.st_mode):
                links += 1
                if entry.st_uid not in (0, os.geteuid()) or links > 40:
                    raise OSError("untrusted root alias")
                target = os.readlink(part, dir_fd=fd)
                if target.startswith("/"):
                    root = os.open("/", _DIR_FLAGS)
                    os.close(fd)
                    fd = root
                todo = target.split("/") + todo
                continue
            child = os.open(part, _DIR_FLAGS, dir_fd=fd)
            os.close(fd)
            fd = child
            st = os.fstat(fd)
            sticky = bool(st.st_mode & stat.S_ISVTX)
            trusted = st.st_uid in (0, os.geteuid()) and (not st.st_mode & 0o022 or sticky)
            shared = shared_endpoint and not todo and st.st_mode & 0o1777 == 0o1777
            if not (trusted or shared):
                raise OSError("untrusted lock ancestry")
        return fd
    except BaseException:
        os.close(fd)
        raise


@contextmanager
def _open_lock(lock: Path, parent_fd: int | None = None, *, exclusive: bool = True,
               shared_parent: bool = True, wait_s: float = 0) -> Iterator[tuple[int, int]]:
    """Open relative to an accepted parent, optionally locking the exact claim inode."""
    own_parent = parent_fd is None
    if parent_fd is None:
        parent_fd = _open_parent(lock.parent, shared_endpoint=shared_parent)
    try:
        fd = os.open(lock.name, _DIR_FLAGS, dir_fd=parent_fd)
        try:
            if exclusive:
                deadline = time.monotonic() + wait_s
                while True:
                    try:
                        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    except BlockingIOError:
                        if time.monotonic() >= deadline:
                            raise
                        time.sleep(0.02)
                    else:
                        break
            if not _same_lock(lock, parent_fd, fd):
                raise OSError("lock changed")
            yield parent_fd, fd
        finally:
            os.close(fd)
    finally:
        if own_parent:
            os.close(parent_fd)


def _same_lock(lock: Path, parent_fd: int, dir_fd: int) -> bool:
    return _identity(os.fstat(dir_fd)) == _identity(
        os.stat(lock.name, dir_fd=parent_fd, follow_symlinks=False))


def _read(dir_fd: int, name: str, limit: int = 4096) -> str | None:
    """Return None only for actual absence. Unknown contents cannot prove a dead owner."""
    try:
        fd = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=dir_fd)
    except FileNotFoundError:
        return None
    try:
        st = os.fstat(fd)
        if not stat.S_ISREG(st.st_mode) or st.st_nlink != 1 or st.st_mode & 0o444 == 0:
            raise OSError("unreadable owner record")
        data = os.read(fd, limit + 1)
        if len(data) > limit:
            raise OSError("oversized owner record")
        return data.decode("ascii")
    finally:
        os.close(fd)


def _remove(lock: Path, parent_fd: int, dir_fd: int, names: tuple[str, ...],
            current: Callable[[], object] | None = None) -> bool:
    if current is not None:
        current()
    if not _same_lock(lock, parent_fd, dir_fd):
        return False
    # Remove only known names from the held inode. Unexpected entries require manual
    # investigation; do not erase its owner record and leave a misclassified lock behind.
    if set(os.listdir(dir_fd)) - set(names):
        return False
    for name in names:
        try:
            os.unlink(name, dir_fd=dir_fd)
        except FileNotFoundError:
            pass
    if current is not None:
        current()
    if not _same_lock(lock, parent_fd, dir_fd):
        return False
    os.rmdir(lock.name, dir_fd=parent_fd)
    return True


def reclaim_dead_lease(lock: Path, *, alive: Callable[[int], bool] = pid_alive,
                       emulator_running: Callable[[], bool] = emulator_running_by_name,
                       ownerless_grace_s: float = OWNERLESS_GRACE_S,
                       parent_fd: int | None = None,
                       current: Callable[[], object] | None = None) -> tuple[bool, str]:
    """Return (removed, owner observation) after checking the lease under its own flock."""
    owner = ""
    try:
        with _open_lock(lock, parent_fd) as (parent, fd):
            text = _read(fd, "owner_pid", 64)
            if text is None:
                owner = "missing"
                if time.time() - os.fstat(fd).st_mtime < ownerless_grace_s:
                    return False, owner
            else:
                owner = text.removesuffix("\n")
                if not _PID.fullmatch(owner) or alive(int(owner)):
                    return False, ""
            if emulator_running():
                return False, owner
            _test_pause()
            # A record change while the census ran invalidates the original decision.
            if _read(fd, "owner_pid", 64) != text:
                return False, owner
            # Empty directories can be removed atomically. A late publisher
            # would make rmdir fail, so ownerless recovery never unlinks files.
            names = () if text is None else LEASE_FILES
            return _remove(lock, parent, fd, names, current), owner
    except (OSError, ValueError, OverflowError):
        return False, ""


def read_lease_record(lock: Path, name: str) -> str:
    """Bound an observation for lease inheritance or a wait message."""
    try:
        with _open_lock(lock, exclusive=False, shared_parent=name != "owner") as (_, fd):
            return _read(fd, name, 4096 if name == "owner" else 128) or ""
    except (OSError, ValueError):
        return ""


def release_owned_lease(lock: Path, owner_pid: int, token: str,
                        identity: tuple[int, int] | None = None) -> bool:
    """Live owner cleanup uses the same flock and its PID/token (or exact partial claim)."""
    try:
        # A live-owner probe normally releases immediately. Allow a short,
        # bounded retry so routine contention cannot strand the finished lease.
        with _open_lock(lock, wait_s=1.0) as (parent, fd):
            owner = _read(fd, "owner_pid", 64)
            recorded = _read(fd, "token", 128)
            if identity is not None:
                if _identity(os.fstat(fd)) != identity:
                    return False
                if owner not in (None, f"{owner_pid}\n") or recorded not in (None, f"{token}\n"):
                    return False
            elif owner != f"{owner_pid}\n" or recorded != f"{token}\n":
                return False
            return _remove(lock, parent, fd, LEASE_FILES)
    except (OSError, ValueError):
        return False


def release_orphaned_boot_lock(lock_root: Path, wrapper_pid: int,
                               alive: Callable[[int], bool] = pid_alive) -> bool:
    """Remove a boot lock naming the reaped wrapper under the boot lock's own flock."""
    try:
        with _open_lock(lock_root, shared_parent=False) as (parent, fd):
            text = _read(fd, "owner") or ""
            owners = [line for line in text.split("\n") if line.startswith("pid=")]
            if owners != [f"pid={wrapper_pid}"] or wrapper_pid <= 0 or alive(wrapper_pid):
                return False
            _test_pause()
            if _read(fd, "owner") != text:
                return False
            return _remove(lock_root, parent, fd, ("dead-since", "owner"))
    except (OSError, ValueError, OverflowError):
        return False


def main(argv: list[str]) -> int:
    if len(argv) == 2 and argv[0] == "hostx":
        removed, owner = reclaim_dead_lease(Path(argv[1]))
        if removed:
            print(owner)
        return 0 if removed else 1
    if len(argv) == 3 and argv[0] == "release-orphan" and argv[2].isdigit():
        return 0 if release_orphaned_boot_lock(Path(argv[1]), int(argv[2])) else 1
    if len(argv) == 3 and argv[0] == "read" and argv[2] in ("owner_pid", "token"):
        print(read_lease_record(Path(argv[1]), argv[2]), end="")
        return 0
    if len(argv) == 4 and argv[0] == "release-owned" and argv[2].isdigit():
        return 0 if release_owned_lease(Path(argv[1]), int(argv[2]), argv[3]) else 1
    print(__doc__.split("WHY")[0].strip(), file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
