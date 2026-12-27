#!/usr/bin/env python3
"""#3021-hardened kernel flock primitives for SheepStation host concurrency.

One audited implementation shared by:
  - /tmp/ns-boot-flock   (unified shared/exclusive boot pool; default cap 6)
  - /tmp/ns-gates-lock   (shared/exclusive host gate lock; default cap 3)
  - /tmp/ns-gui-lock     (exclusive macOS desktop-focus lock for WebView/GUI journeys)
  - sse2e/ports.py       (per-run VNC and WebDriver port locks)

WHY kernel flock(2) instead of mkdir + PID liveness:
  The kernel drops every flock when the owning process exits by any path
  (normal exit, crash, SIGKILL, os._exit). There are no stale lock directories,
  no 60 s dead-PID reclaim grace windows, no PID-reuse races, and no dual
  reclaimer races.

WHY #3021 path hardening is required here:
  All lock roots live under shared /tmp, where another local account can plant
  a symlink, FIFO, hard link, or non-sticky directory. Every directory walk starts
  from "/" using O_NOFOLLOW | O_NONBLOCK | O_DIRECTORY and verifies trusted
  ancestors (owned by root or euid, non-group/other-writable unless sticky).
  Every lock/metadata file is opened relative to the validated root dir_fd with
  O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC and verified with fstat(S_ISREG) (and
  st_nlink == 1 for appends/writes). Modes are set with fchmod on open fds,
  never by path. Text read back is bounded and sanitized to printable ASCII.

WHAT THIS DOES NOT ESTABLISH:
  Enforcement against a malicious non-cooperating local account (a foreign
  sticky-root owner can still deny service by cluttering its directory), or
  timing isolation for `shared` holders (use `exclusive` for wall-clock timing
  benchmarks).
"""
from __future__ import annotations

import argparse
import errno
import fcntl
import os
import secrets
import signal
import stat
import subprocess
import sys
import time
from pathlib import Path
from typing import Callable

sys.dont_write_bytecode = True

_DIR_FLAGS = (
    os.O_RDONLY
    | os.O_NOFOLLOW
    | os.O_NONBLOCK
    | os.O_CLOEXEC
    | getattr(os, "O_DIRECTORY", 0)
)
_MAX_TEXT_BYTES = 4096
_MAX_SYMLINKS = 40


class UnsafeLockRootError(OSError):
    """Raised when a lock root or ancestor violates #3021 trust invariants."""


def clean_text(raw: bytes | str, limit: int = _MAX_TEXT_BYTES) -> str:
    """Bound and sanitize untrusted text from shared /tmp metadata files."""
    if isinstance(raw, bytes):
        text = raw[:limit].decode("utf-8", errors="replace")
    else:
        text = raw[:limit]
    return "".join(
        ch if (32 <= ord(ch) < 127) or ch in "\t\n" else "?"
        for ch in text
    )


def _inode(st: os.stat_result) -> tuple[int, int]:
    return (st.st_dev, st.st_ino)


def _is_trusted_ancestor(st: os.stat_result) -> bool:
    euid = os.geteuid()
    if st.st_uid not in (0, euid):
        return False
    # Group/other writable is trusted only when protected by the sticky bit (e.g. /tmp).
    if (st.st_mode & 0o022) and not (st.st_mode & stat.S_ISVTX):
        return False
    return True


def _open_ancestors(path: Path, *, create_missing: bool = False) -> int:
    """Walk from '/' to `path` verifying #3021 ancestor invariants; return dir_fd."""
    raw = str(path)
    if ".." in path.parts or not raw:
        raise UnsafeLockRootError(
            f"parent traversal is not supported in lock path: {raw!r}"
        )
    parts = list(Path(os.path.abspath(raw)).parts[1:])
    fd = os.open("/", _DIR_FLAGS)
    links = 0
    try:
        while parts:
            name = parts.pop(0)
            if name in ("", "."):
                continue
            if name == "..":
                raise UnsafeLockRootError("parent traversal is not supported")
            try:
                st = os.stat(name, dir_fd=fd, follow_symlinks=False)
            except FileNotFoundError:
                if not create_missing:
                    raise
                try:
                    os.mkdir(name, 0o755, dir_fd=fd)
                except FileExistsError:
                    pass
                st = os.stat(name, dir_fd=fd, follow_symlinks=False)
            if stat.S_ISLNK(st.st_mode):
                links += 1
                if st.st_uid not in (0, os.geteuid()) or links > _MAX_SYMLINKS:
                    raise UnsafeLockRootError(
                        f"untrusted directory alias at component {name!r}"
                    )
                target = os.readlink(name, dir_fd=fd)
                if target.startswith("/"):
                    root_fd = os.open("/", _DIR_FLAGS)
                    os.close(fd)
                    fd = root_fd
                parts = target.split("/") + parts
                continue
            child = os.open(name, _DIR_FLAGS, dir_fd=fd)
            cst = os.fstat(child)
            if not stat.S_ISDIR(cst.st_mode) or not _is_trusted_ancestor(cst):
                os.close(child)
                raise UnsafeLockRootError(
                    f"unsafe ancestor {name!r}; choose a root under trusted directories"
                )
            os.close(fd)
            fd = child
        return fd
    except BaseException:
        os.close(fd)
        raise


def open_trusted_root(
    root: Path, *, create: bool = True, shared_sticky: bool = True
) -> int:
    """Open or create a #3021-verified lock root directory and return its dir_fd.

    When `shared_sticky=True`, a root owned by us is fchmod'd to 01777 so other
    local accounts can cooperate; a root owned by another non-root account is
    accepted ONLY if it already has mode 01777. When `shared_sticky=False`, the
    root must be owned by us and must not have group/other write bits.
    """
    if ".." in root.parts or not root.name:
        raise UnsafeLockRootError(f"parent traversal or empty root not supported: {root}")
    parent_fd = -1
    root_fd = -1
    try:
        parent_fd = _open_ancestors(root.parent, create_missing=create)
        try:
            root_fd = os.open(root.name, _DIR_FLAGS, dir_fd=parent_fd)
        except FileNotFoundError:
            if not create:
                raise
            try:
                os.mkdir(root.name, 0o755, dir_fd=parent_fd)
            except FileExistsError:
                pass
            root_fd = os.open(root.name, _DIR_FLAGS, dir_fd=parent_fd)
        st = os.fstat(root_fd)
        if not stat.S_ISDIR(st.st_mode):
            raise UnsafeLockRootError(f"{root}: not a directory")
        euid = os.geteuid()
        if shared_sticky:
            if st.st_uid == euid:
                if create and (st.st_mode & 0o7777) != 0o1777:
                    os.fchmod(root_fd, 0o1777)
                elif not create and (st.st_mode & 0o022) and not (st.st_mode & stat.S_ISVTX):
                    raise UnsafeLockRootError(
                        f"{root}: writable lock root lacks sticky bit"
                    )
            elif (st.st_mode & 0o1777) != 0o1777:
                raise UnsafeLockRootError(
                    f"{root}: foreign lock root must be shared sticky (1777)"
                )
        else:
            if st.st_uid != euid or (st.st_mode & 0o022):
                raise UnsafeLockRootError(
                    f"{root}: private root must be owned by current user without group/other write"
                )
        return root_fd
    except BaseException:
        if root_fd >= 0:
            os.close(root_fd)
        raise
    finally:
        if parent_fd >= 0:
            os.close(parent_fd)


def open_sub_dir(
    root_fd: int, name: str, *, create: bool = True, shared_sticky: bool = True
) -> int:
    """Open or create a single-level child directory under an already-trusted root_fd."""
    if "/" in name or name in ("", ".", ".."):
        raise UnsafeLockRootError(f"invalid subdirectory name: {name!r}")
    fd = -1
    try:
        try:
            fd = os.open(name, _DIR_FLAGS, dir_fd=root_fd)
        except FileNotFoundError:
            if not create:
                raise
            try:
                os.mkdir(name, 0o755, dir_fd=root_fd)
            except FileExistsError:
                pass
            fd = os.open(name, _DIR_FLAGS, dir_fd=root_fd)
        st = os.fstat(fd)
        if not stat.S_ISDIR(st.st_mode):
            raise UnsafeLockRootError(f"{name}: not a directory")
        euid = os.geteuid()
        if shared_sticky:
            if st.st_uid == euid:
                if create and (st.st_mode & 0o7777) != 0o1777:
                    os.fchmod(fd, 0o1777)
                elif not create and (st.st_mode & 0o022) and not (st.st_mode & stat.S_ISVTX):
                    raise UnsafeLockRootError(f"{name}: writable subdir lacks sticky bit")
            elif (st.st_mode & 0o1777) != 0o1777:
                raise UnsafeLockRootError(f"{name}: foreign subdir is not sticky (1777)")
        return fd
    except BaseException:
        if fd >= 0:
            os.close(fd)
        raise


def open_safe_regular(
    dir_fd: int,
    name: str,
    flags: int,
    mode: int = 0o666,
    *,
    single_link: bool = False,
) -> int:
    """Open a regular file inside `dir_fd` refusing symlinks, FIFOs, and hard links."""
    if "/" in name or name in ("", ".", ".."):
        raise UnsafeLockRootError(f"invalid entry name: {name!r}")
    fd = os.open(
        name, flags | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC, mode, dir_fd=dir_fd
    )
    try:
        st = os.fstat(fd)
        if not stat.S_ISREG(st.st_mode):
            raise UnsafeLockRootError(f"{name}: not a regular file")
        if single_link and st.st_nlink != 1:
            raise UnsafeLockRootError(f"{name}: hard-linked file refused (nlink={st.st_nlink})")
        return fd
    except BaseException:
        os.close(fd)
        raise


def open_flock_file(dir_fd: int, name: str, *, mode: int = 0o666) -> tuple[int, bool]:
    """Open (or create) a lock file inside `dir_fd` safe for flock(2).

    Returns (fd, writable). Uses O_CREAT|O_EXCL then falls back to O_RDWR (no
    O_CREAT) so concurrent creators never hit XNU/APFS's transient ENOENT race
    on concurrent openat(O_RDWR|O_CREAT|O_NOFOLLOW). Falls back to O_RDONLY
    when another account owns a 0644 lock file inside a 1777 sticky directory:
    flock(2) works on O_RDONLY. Refuses symlinks, FIFOs, directories, and hard
    links on writable opens.
    """
    for attempt in range(4):
        try:
            fd = open_safe_regular(
                dir_fd, name, os.O_RDWR | os.O_CREAT | os.O_EXCL, mode, single_link=True
            )
            try:
                os.fchmod(fd, mode)
            except OSError:
                pass
            return fd, True
        except FileExistsError:
            pass
        try:
            fd = open_safe_regular(dir_fd, name, os.O_RDWR, mode, single_link=True)
            try:
                st = os.fstat(fd)
                if st.st_uid == os.geteuid() and (st.st_mode & 0o777) != mode:
                    os.fchmod(fd, mode)
            except OSError:
                pass
            return fd, True
        except FileNotFoundError:
            if attempt < 3:
                continue
            raise
        except PermissionError:
            fd = open_safe_regular(dir_fd, name, os.O_RDONLY, single_link=False)
            return fd, False
        except OSError as exc:
            if exc.errno in (errno.EACCES, errno.EPERM):
                fd = open_safe_regular(dir_fd, name, os.O_RDONLY, single_link=False)
                return fd, False
            raise
    raise FileNotFoundError(name)


def read_safe_entry(dir_fd: int, name: str, limit: int = _MAX_TEXT_BYTES) -> str:
    fd = open_safe_regular(dir_fd, name, os.O_RDONLY)
    try:
        return clean_text(os.read(fd, limit), limit)
    finally:
        os.close(fd)


def write_atomic_entry(dir_fd: int, name: str, text: str, mode: int = 0o644) -> None:
    tmp = f".{name}.{os.getpid()}.{secrets.token_hex(4)}.tmp"
    fd = os.open(
        tmp,
        os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC,
        mode,
        dir_fd=dir_fd,
    )
    try:
        os.fchmod(fd, mode)
        os.write(fd, text.encode("utf-8"))
        os.close(fd)
        fd = -1
        os.replace(tmp, name, src_dir_fd=dir_fd, dst_dir_fd=dir_fd)
    except BaseException:
        if fd >= 0:
            os.close(fd)
        try:
            os.unlink(tmp, dir_fd=dir_fd)
        except OSError:
            pass
        raise


def append_safe_entry(dir_fd: int, name: str, line: str, mode: int = 0o666) -> None:
    fd = open_safe_regular(
        dir_fd,
        name,
        os.O_WRONLY | os.O_APPEND | os.O_CREAT,
        mode,
        single_link=True,
    )
    try:
        st = os.fstat(fd)
        if st.st_uid == os.geteuid() and (st.st_mode & 0o777) != mode:
            try:
                os.fchmod(fd, mode)
            except OSError:
                pass
        os.write(fd, line.encode("utf-8"))
    finally:
        os.close(fd)


def pid_alive(pid: int) -> bool:
    """True when `pid` is live (including another account's process: EPERM)."""
    if pid <= 0:
        return False
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError:
        return False


def pid_is_ancestor(pid: int) -> bool:
    """True when `pid` is this process or one of its ancestors."""
    if pid <= 0:
        return False
    cursor = os.getpid()
    for _ in range(256):
        if cursor == pid:
            return True
        if cursor <= 1:
            return False
        try:
            proc = subprocess.run(
                ["ps", "-o", "ppid=", "-p", str(cursor)],
                capture_output=True,
                text=True,
                timeout=5,
            )
            parent = int(proc.stdout.strip() or 0)
        except (OSError, ValueError, subprocess.SubprocessError):
            return False
        if parent <= 0 or parent == cursor:
            return False
        cursor = parent
    return False


def legacy_boot_lock_live(legacy_root: Path) -> str | None:
    """Read-only transition check for a pre-PR mkdir /tmp/ns-boot-lock/owner.

    Returns a sanitized summary string if a live foreign pre-PR exclusive owner
    holds `legacy_root`, else None. Hand-rolled owner files (missing
    mode=exclusive), dead PIDs, and our own ancestors do not block. Never
    mutates or reclaims `legacy_root`.
    """
    if not legacy_root.name or ".." in legacy_root.parts:
        return None
    try:
        parent_fd = _open_ancestors(legacy_root.parent, create_missing=False)
    except OSError:
        return None
    dir_fd = -1
    try:
        dir_fd = os.open(legacy_root.name, _DIR_FLAGS, dir_fd=parent_fd)
        st = os.fstat(dir_fd)
        if not stat.S_ISDIR(st.st_mode):
            return None
        try:
            text = read_safe_entry(dir_fd, "owner")
        except OSError:
            return None
        rec: dict[str, str] = {}
        for line in text.splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                rec[k.strip()] = v.strip()
        if rec.get("mode", "") != "exclusive":
            return None
        pid_s = rec.get("pid", "")
        if pid_s.isdigit():
            pid = int(pid_s)
            if pid_alive(pid) and not pid_is_ancestor(pid):
                purpose = rec.get("purpose", "?")
                return f"legacy {legacy_root} pid={pid_s} purpose={purpose}"
        return None
    except OSError:
        return None
    finally:
        if dir_fd >= 0:
            os.close(dir_fd)
        os.close(parent_fd)


def claim_port_lock(root: Path, port: int) -> int | None:
    """#3021-hardened non-blocking exclusive flock for a port lock file."""
    root_fd = open_trusted_root(root, create=True, shared_sticky=True)
    try:
        fd, writable = open_flock_file(root_fd, f"{port}.lock", mode=0o666)
    except OSError:
        return None
    finally:
        os.close(root_fd)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        os.close(fd)
        return None
    if writable:
        try:
            os.ftruncate(fd, 0)
            os.write(fd, f"pid={os.getpid()}\n".encode("ascii"))
        except OSError:
            pass
    return fd


def holder_entry_live(hfd: int, name: str) -> str | None:
    """Return holder record text iff `hfd`/`name` is kernel-flocked by a live holder.

    Because flock(2) binds to open file descriptions (and the kernel drops it
    immediately on process exit or SIGKILL), probing LOCK_EX|LOCK_NB on a fresh
    O_RDONLY open distinguishes live holders from dead-holder residue even under
    PID reuse.
    """
    try:
        fd = open_safe_regular(hfd, name, os.O_RDONLY)
    except OSError:
        return None
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return clean_text(os.read(fd, _MAX_TEXT_BYTES), _MAX_TEXT_BYTES)
        except OSError:
            return None
        try:
            fcntl.flock(fd, fcntl.LOCK_UN)
        except OSError:
            pass
        return None
    finally:
        os.close(fd)


class FlockPool:
    """FIFO-fair shared/exclusive kernel flock pool under a #3021-verified root.

    Layout under `root`:
      lock            main flock file (LOCK_SH for shared, LOCK_EX for exclusive)
      shared/slot.K   per-slot flock files (K in 0..cap-1, LOCK_EX by shared holder)
      queue/<ts>.<pid>.<mode>  FIFO tickets (LOCK_EX held while waiting; kernel drops on crash)
      holders/<pid>   sanitized metadata for live holders (advisory; flock is truth)
      owner           most recent holder metadata (backward-compatible reader support)
      history.log     optional single-line append log (gates.sh)
    """

    def __init__(
        self,
        root: Path,
        *,
        mode: str,
        cap: int,
        owner_pid: int,
        tier: str = "",
        purpose: str = "",
        cwd: str = "",
        record_history: bool = False,
        legacy_boot_root: Path | None = None,
    ) -> None:
        if mode not in ("shared", "exclusive"):
            raise ValueError(f"invalid lock mode: {mode!r}")
        if mode == "shared" and cap < 1:
            raise ValueError(f"shared cap must be >= 1, got {cap}")
        self.root = root
        self.mode = mode
        self.cap = cap if mode == "shared" else 1
        self.owner_pid = owner_pid
        self.tier = clean_text(tier, 100).replace("\n", " ")
        self.purpose = clean_text(purpose, 300).replace("\n", " ")
        self.cwd = clean_text(cwd or os.getcwd(), 500).replace("\n", " ")
        self.record_history = record_history
        self.legacy_boot_root = legacy_boot_root

        self.root_fd = open_trusted_root(root, create=True, shared_sticky=True)
        self.queue_fd = open_sub_dir(self.root_fd, "queue", create=True, shared_sticky=True)
        self.holders_fd = open_sub_dir(self.root_fd, "holders", create=True, shared_sticky=True)
        self.shared_fd = open_sub_dir(self.root_fd, "shared", create=True, shared_sticky=True)
        self.main_fd, _ = open_flock_file(self.root_fd, "lock", mode=0o666)

        self.slot_fd: int | None = None
        self.slot_index: int | None = None
        self.ticket_fd: int | None = None
        self.ticket_name: str | None = None
        self.holder_fd: int | None = None
        self.held = False
        self.arrived = time.time()
        self.acquired: float | None = None
        self._closed = False

    def _create_ticket(self) -> None:
        suffix = "ex" if self.mode == "exclusive" else "sh"
        for _ in range(8):
            name = f"{time.time_ns():020d}.{os.getpid()}.{suffix}"
            tmp = f".{name}.{secrets.token_hex(4)}.tmp"
            fd = -1
            try:
                # Lock under a dot-prefixed temp name BEFORE publishing so a
                # concurrent waiter scanning queue/ can never observe an
                # unlocked ticket and unlink it out from under us.
                fd = os.open(
                    tmp,
                    os.O_RDWR | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC,
                    0o666,
                    dir_fd=self.queue_fd,
                )
                try:
                    os.fchmod(fd, 0o666)
                except OSError:
                    pass
                fcntl.flock(fd, fcntl.LOCK_EX)
                os.replace(tmp, name, src_dir_fd=self.queue_fd, dst_dir_fd=self.queue_fd)
                self.ticket_fd = fd
                self.ticket_name = name
                return
            except FileExistsError:
                if fd >= 0:
                    os.close(fd)
                try:
                    os.unlink(tmp, dir_fd=self.queue_fd)
                except OSError:
                    pass
                continue
            except BaseException:
                if fd >= 0:
                    os.close(fd)
                try:
                    os.unlink(tmp, dir_fd=self.queue_fd)
                except OSError:
                    pass
                raise
        raise OSError("could not allocate unique FIFO queue ticket")

    def _drop_ticket(self) -> None:
        if self.ticket_name is not None:
            try:
                os.unlink(self.ticket_name, dir_fd=self.queue_fd)
            except OSError:
                pass
            self.ticket_name = None
        if self.ticket_fd is not None:
            try:
                os.close(self.ticket_fd)
            except OSError:
                pass
            self.ticket_fd = None

    def _ticket_live(self, name: str) -> bool:
        try:
            # Never pass O_CREAT when probing another waiter's ticket: a ticket
            # dropped right before our open must stay gone, not be recreated.
            pfd = open_safe_regular(self.queue_fd, name, os.O_RDONLY)
        except OSError:
            return False
        try:
            fcntl.flock(pfd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            os.close(pfd)
            return True
        except OSError:
            os.close(pfd)
            return False
        # Dead waiter's ticket: clean up if permitted.
        try:
            os.unlink(name, dir_fd=self.queue_fd)
        except OSError:
            pass
        os.close(pfd)
        return False

    def _can_attempt_now(self) -> bool:
        """FIFO fairness without blocking parallel shared arrivals behind each other.

        - Exclusive waiters must be first live ticket in line.
        - Shared waiters must not jump ahead of any earlier live ticket
          (which guarantees a queued exclusive waiter is never starved by
          later shared arrivals, and preserves strict arrival order when the
          shared cap is full).
        """
        if self.ticket_name is None:
            return True
        try:
            names = sorted(
                n for n in os.listdir(self.queue_fd) if not n.startswith(".")
            )
        except OSError:
            return True
        for name in names:
            if name >= self.ticket_name:
                return True
            if self._ticket_live(name):
                return False
        return True

    def _try_shared(self) -> bool:
        for k in range(self.cap):
            try:
                sfd, _ = open_flock_file(self.shared_fd, f"slot.{k}", mode=0o666)
            except OSError:
                continue
            try:
                fcntl.flock(sfd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                os.close(sfd)
                continue
            except OSError:
                os.close(sfd)
                continue
            try:
                fcntl.flock(self.main_fd, fcntl.LOCK_SH | fcntl.LOCK_NB)
            except BlockingIOError:
                os.close(sfd)
                return False
            except OSError:
                os.close(sfd)
                return False
            self.slot_fd = sfd
            self.slot_index = k
            return True
        return False

    def _try_exclusive(self) -> bool:
        try:
            fcntl.flock(self.main_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return True
        except BlockingIOError:
            return False

    def _history(self, event: str) -> None:
        if not self.record_history:
            return
        now = time.time()
        waited = int((self.acquired if self.acquired is not None else now) - self.arrived)
        held_s = (
            str(int(now - self.acquired))
            if (event == "release" and self.acquired is not None)
            else "-"
        )
        cwd_enc = self.cwd.replace(" ", "%20").replace("\t", "?")
        tier_enc = (self.tier or "?").replace(" ", "%20")
        line = (
            f"event={event} at={int(now)} tier={tier_enc} pid={self.owner_pid} "
            f"arrived={int(self.arrived)} waited_s={waited} held_s={held_s} "
            f"cwd={cwd_enc} mode={self.mode}\n"
        )
        try:
            append_safe_entry(self.root_fd, "history.log", line, mode=0o666)
        except OSError:
            pass

    def _publish_holder(self) -> None:
        now = time.time()
        iso = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(now))
        lines = [
            f"pid={self.owner_pid}",
            f"holder_pid={os.getpid()}",
            f"tier={self.tier}",
            f"reason={self.purpose}",
            f"purpose={self.purpose}",
            f"cwd={self.cwd}",
            f"started={iso}",
            f"started_epoch={int(now)}",
            f"user={clean_text(os.environ.get('USER', '?'), 64)}",
            f"mode={self.mode}",
            f"cap={self.cap}",
        ]
        if self.slot_index is not None:
            lines.append(f"slot={self.slot_index}")
        record = "\n".join(lines) + "\n"
        tmp = f".{self.owner_pid}.{os.getpid()}.{secrets.token_hex(4)}.tmp"
        hfd = -1
        try:
            hfd = os.open(
                tmp,
                os.O_RDWR | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC,
                0o644,
                dir_fd=self.holders_fd,
            )
            os.fchmod(hfd, 0o644)
            os.write(hfd, record.encode("utf-8"))
            fcntl.flock(hfd, fcntl.LOCK_EX)
            os.replace(
                tmp,
                str(self.owner_pid),
                src_dir_fd=self.holders_fd,
                dst_dir_fd=self.holders_fd,
            )
            if self.holder_fd is not None:
                try:
                    os.close(self.holder_fd)
                except OSError:
                    pass
            self.holder_fd = hfd
            hfd = -1
        except OSError:
            if hfd >= 0:
                os.close(hfd)
            try:
                os.unlink(tmp, dir_fd=self.holders_fd)
            except OSError:
                pass
        try:
            write_atomic_entry(self.root_fd, "owner", record, mode=0o644)
        except OSError:
            pass

    def _newest_other_holder(self) -> str | None:
        best: tuple[int, str] | None = None
        try:
            names = os.listdir(self.holders_fd)
        except OSError:
            return None
        me = str(self.owner_pid)
        for name in names:
            if name == me or not name.isdigit():
                continue
            text = holder_entry_live(self.holders_fd, name)
            if text is None:
                try:
                    os.unlink(name, dir_fd=self.holders_fd)
                except OSError:
                    pass
                continue
            stamp = 0
            for line in text.splitlines():
                if line.startswith("started_epoch="):
                    val = line.split("=", 1)[1].strip()
                    if val.isdigit():
                        stamp = int(val)
                    break
            if best is None or stamp > best[0]:
                best = (stamp, text)
        return best[1] if best else None

    def describe_holders(self) -> str:
        """One-line description of live holders for queue messages."""
        parts: list[str] = []
        if self.legacy_boot_root is not None:
            leg = legacy_boot_lock_live(self.legacy_boot_root)
            if leg:
                parts.append(leg)
        try:
            names = sorted(n for n in os.listdir(self.holders_fd) if n.isdigit())
        except OSError:
            names = []
        for name in names:
            text = holder_entry_live(self.holders_fd, name)
            if text is None:
                continue
            kv = dict(l.split("=", 1) for l in text.splitlines() if "=" in l)
            desc = f"pid={kv.get('pid', name)}"
            if kv.get("tier"):
                desc += f" tier={kv['tier']}"
            if kv.get("purpose") or kv.get("reason"):
                desc += f" purpose={kv.get('purpose') or kv.get('reason')}"
            if kv.get("started_epoch", "").isdigit():
                desc += f" ({max(0, int(time.time()) - int(kv['started_epoch']))}s)"
            desc += f" mode={kv.get('mode', '?')}"
            parts.append(desc)
        if not parts:
            try:
                text = read_safe_entry(self.root_fd, "owner")
                kv = dict(l.split("=", 1) for l in text.splitlines() if "=" in l)
                if kv.get("pid", "").isdigit() and pid_alive(int(kv["pid"])):
                    parts.append(" ".join(text.split()))
            except OSError:
                pass
        return "; ".join(parts) if parts else "lock busy (holder publishing metadata)"

    def acquire(
        self,
        *,
        wait_s: float,
        poll_s: float = 0.25,
        notice_s: float = 300.0,
        parent_pid: int | None = None,
        parent_alive: Callable[[], bool] | None = None,
        on_wait=None,
    ) -> bool:
        """Acquire the lock within `wait_s` seconds. Returns True if acquired."""
        self._create_ticket()
        deadline = self.arrived + wait_s
        last_notice = 0.0
        announced = False
        while True:
            legacy_held = (
                legacy_boot_lock_live(self.legacy_boot_root)
                if self.legacy_boot_root is not None
                else None
            )
            if legacy_held is None and self._can_attempt_now():
                ok = self._try_shared() if self.mode == "shared" else self._try_exclusive()
                if ok:
                    self.held = True
                    self.acquired = time.time()
                    self._drop_ticket()
                    self._publish_holder()
                    self._history("acquire")
                    return True
            if parent_alive is not None:
                if not parent_alive():
                    self._drop_ticket()
                    self._history("abandon")
                    return False
            elif parent_pid is not None and os.getppid() != parent_pid:
                self._drop_ticket()
                self._history("abandon")
                return False
            now = time.time()
            if now >= deadline:
                self._drop_ticket()
                self._history("abandon")
                return False
            if on_wait is not None and (not announced or (now - last_notice) >= notice_s):
                waited = int(now - self.arrived)
                if waited >= 1 or wait_s == 0 or not announced:
                    on_wait(waited, self.describe_holders())
                    announced = True
                    last_notice = now
            remaining = deadline - time.time()
            if remaining <= 0:
                self._drop_ticket()
                self._history("abandon")
                return False
            time.sleep(min(poll_s, remaining))

    def release(self) -> None:
        if self._closed:
            return
        self._closed = True
        was_waiting = self.ticket_fd is not None and not self.held
        self._drop_ticket()
        if was_waiting:
            self._history("abandon")
        if self.held:
            self._history("release")
            try:
                os.unlink(str(self.owner_pid), dir_fd=self.holders_fd)
            except OSError:
                pass
            try:
                mine = f"pid={self.owner_pid}\n" in read_safe_entry(self.root_fd, "owner")
            except OSError:
                mine = False
            if mine:
                other = self._newest_other_holder() if self.mode == "shared" else None
                try:
                    if other:
                        write_atomic_entry(self.root_fd, "owner", other, mode=0o644)
                    else:
                        os.unlink("owner", dir_fd=self.root_fd)
                except OSError:
                    pass
            self.held = False
        for fd in (
            self.holder_fd,
            self.slot_fd,
            self.main_fd,
            self.shared_fd,
            self.holders_fd,
            self.queue_fd,
            self.root_fd,
        ):
            if fd is not None and fd >= 0:
                try:
                    os.close(fd)
                except OSError:
                    pass
        self.holder_fd = None
        self.slot_fd = None


def probe_status(root: Path, cap: int, legacy_boot_root: Path | None = None) -> int:
    """Print live kernel-flock state for `root` (read-only, never mutates)."""
    if legacy_boot_root is not None:
        leg = legacy_boot_lock_live(legacy_boot_root)
        if leg:
            print(f"legacy exclusive lock: LIVE ({leg})")
    try:
        root_fd = open_trusted_root(root, create=False, shared_sticky=True)
    except FileNotFoundError:
        print(f"pool {root}: IDLE (not initialized)")
        return 0
    except OSError as exc:
        print(f"pool {root}: UNUSABLE ({exc})", file=sys.stderr)
        return 2
    try:
        main_state = "FREE"
        try:
            mfd, _ = open_flock_file(root_fd, "lock", mode=0o666)
            try:
                try:
                    fcntl.flock(mfd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    fcntl.flock(mfd, fcntl.LOCK_UN)
                    main_state = "FREE"
                except BlockingIOError:
                    try:
                        fcntl.flock(mfd, fcntl.LOCK_SH | fcntl.LOCK_NB)
                        fcntl.flock(mfd, fcntl.LOCK_UN)
                        main_state = "SHARED"
                    except BlockingIOError:
                        main_state = "EXCLUSIVE"
            finally:
                os.close(mfd)
        except OSError:
            main_state = "FREE"
        print(f"pool {root}: {main_state} (shared cap {cap})")
        try:
            hfd = open_sub_dir(root_fd, "holders", create=False, shared_sticky=True)
            try:
                names = sorted(n for n in os.listdir(hfd) if n.isdigit())
                shown = 0
                for name in names:
                    raw = holder_entry_live(hfd, name)
                    if raw is None:
                        continue
                    text = " ".join(raw.split())
                    print(f"  holder {name}: {text}")
                    shown += 1
                if shown == 0 and main_state != "FREE":
                    print("  holder: active (metadata unavailable)")
            finally:
                os.close(hfd)
        except OSError:
            pass
    finally:
        os.close(root_fd)
    return 0


# #81: the wrapped command is spawned with close_fds=False, on BOTH routes below.
# WHY (plain): before #42 this wrapper exec'd the command, so every descriptor the caller handed
# down reached it. Python's subprocess default (close_fds=True) instead closes every inherited
# descriptor >= 3, so `sheep boot`'s native NVRAM lease (`--nvram-transition-fd 64`, passed with
# Popen(pass_fds=...)) and the install-claim FDs never reached the emulator, and `make e2e`
# refused at launch owner admission. WHY this is safe: Python (PEP 446) and this module open
# every descriptor O_CLOEXEC/non-inheritable, including the pool lock fds, so only descriptors a
# caller explicitly made inheritable cross, exactly the set the old exec carried.
# NOT established: that any forwarded descriptor is valid; the receiver (e.g. the engine's
# LaunchOwner) still checks what it is handed.
FORWARD_INHERITED_FDS = False  # subprocess close_fds value; must stay False (see above)


def _nvram_transition_fds_in_command(command: list[str]) -> list[int]:
    """Return bounded NVRAM transition FDs named in `command` so parents drop them after Popen."""
    fds: list[int] = []
    for i, token in enumerate(command[:-1]):
        if token != "--nvram-transition-fd":
            continue
        raw = command[i + 1]
        if raw.isdigit() and 64 <= int(raw) <= 2147483647:
            fds.append(int(raw))
    return fds


def _run_wrapped(
    pool: FlockPool,
    command: list[str],
    *,
    env_updates: dict[str, str],
) -> int:
    """Run `command` while holding `pool`, forwarding signals cleanly."""
    child_env = {**os.environ, **env_updates}
    child: subprocess.Popen[bytes] | None = None

    def forward(signum: int, _frame: object) -> None:
        if child is not None and child.poll() is None:
            try:
                child.send_signal(signum)
            except ProcessLookupError:
                pass

    prev: dict[int, object] = {}
    for sig in (signal.SIGTERM, signal.SIGHUP, signal.SIGUSR1, signal.SIGUSR2):
        prev[sig] = signal.getsignal(sig)
        signal.signal(sig, forward)
    try:
        child = subprocess.Popen(command, env=child_env, close_fds=FORWARD_INHERITED_FDS)
        for fd in _nvram_transition_fds_in_command(command):
            try:
                os.close(fd)
            except OSError:
                pass
        while True:
            try:
                rc = child.wait()
                return (128 + (-rc)) if rc < 0 else rc
            except InterruptedError:
                continue
    finally:
        for sig, handler in prev.items():
            signal.signal(sig, handler)
        pool.release()


def cmd_run(args: argparse.Namespace) -> int:
    command = args.command
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        print("ns_flock: command required after --", file=sys.stderr)
        return 2

    # Admission pass-through for boot/GUI pools (NS_BOOT_ADMITTED=shared|exclusive,
    # NS_GUI_ADMITTED=1|exclusive, or #3696 live ancestor holder in <root>/holders
    # when the admission marker was stripped).
    if args.admit_env:
        parent_mode = os.environ.get(args.admit_env, "")
        if args.admit_env == "NS_GUI_ADMITTED" and parent_mode == "1":
            parent_mode = "exclusive"
        if parent_mode not in ("shared", "exclusive"):
            parent_mode = _ancestor_holder_mode(Path(args.root)) or ""
        if parent_mode == "exclusive":
            if not args.quiet:
                print(
                    f"{args.label}: already admitted exclusive by a parent; "
                    f"running {args.mode} command directly",
                    file=sys.stderr,
                    flush=True,
                )
            return _exec_passthrough(command, env_updates={args.admit_env: "exclusive"})
        if parent_mode == "shared":
            if args.mode == "exclusive":
                print(
                    f"ns_flock: ERROR: exclusive requested under SHARED admission "
                    f"({args.admit_env}=shared); run the parent under exclusive instead",
                    file=sys.stderr,
                )
                return 2
            if not args.quiet:
                print(
                    f"{args.label}: already admitted shared by a parent; "
                    f"running shared command directly",
                    file=sys.stderr,
                    flush=True,
                )
            return _exec_passthrough(command, env_updates={args.admit_env: "shared"})

    legacy_root = Path(args.legacy_boot_root) if args.legacy_boot_root else None
    try:
        pool = FlockPool(
            Path(args.root),
            mode=args.mode,
            cap=args.cap,
            owner_pid=os.getpid(),
            tier=args.tier,
            purpose=args.purpose,
            cwd=os.getcwd(),
            record_history=args.history,
            legacy_boot_root=legacy_root,
        )
    except OSError as exc:
        print(f"ns_flock: ERROR: refusing lock root {args.root}: {exc}", file=sys.stderr)
        return 2

    def on_wait(waited: int, desc: str) -> None:
        print(
            f"{args.label}: waiting for {args.mode} lock ({args.root}, "
            f"{waited}s/{int(args.wait)}s) held by: {desc}",
            file=sys.stderr,
            flush=True,
        )

    acquired = False
    try:
        acquired = pool.acquire(
            wait_s=args.wait,
            poll_s=args.poll,
            notice_s=args.notice,
            on_wait=on_wait,
        )
    except KeyboardInterrupt:
        pool.release()
        return 130
    if not acquired:
        desc = pool.describe_holders()
        pool.release()
        print(
            f"{args.label}: timed out after {int(args.wait)}s waiting for "
            f"{args.mode} lock ({args.root}); held by: {desc}",
            file=sys.stderr,
            flush=True,
        )
        return args.refuse_rc

    env_updates: dict[str, str] = {}
    if args.admit_env:
        env_updates[args.admit_env] = args.mode
    if not args.quiet:
        if args.mode == "shared":
            print(
                f"{args.label}: shared slot {pool.slot_index} of {args.cap} acquired ({args.purpose or args.tier})",
                file=sys.stderr,
                flush=True,
            )
        else:
            print(
                f"{args.label}: exclusive lock acquired ({args.purpose or args.tier})",
                file=sys.stderr,
                flush=True,
            )
    return _run_wrapped(pool, command, env_updates=env_updates)


BOOT_FLOCK_ROOT_DEFAULT = "/tmp/ns-boot-flock"


def boot_flock_root(
    env: "os._Environ[str] | dict[str, str] | None" = None,
    default: "str | Path" = BOOT_FLOCK_ROOT_DEFAULT,
) -> Path:
    """The boot-pool root every boot-lock writer and reader resolves.

    One chain: NS_BOOT_FLOCK_ROOT, then the NS_BOOT_SHARED_ROOT alias isolated
    suites set, then NS_HOST_EXCLUSIVE_ROOT (the pre-#39 machine-wide lease root,
    which isolated tool suites still set on its own), then `default`.  The same
    chain is spelled out in ns-boot-lock.sh (FLOCK_ROOT), ss-slot-boot.sh
    (BOOT_FLOCK_ROOT) and tools/gates.sh, which cannot import this; Python
    readers call this instead of restating it.  #62: the e2e admission check
    read a pre-#42 `token*/owner` layout under its own default and so refused
    every wrapper.  test_ns_boot_admission.py pins the shell/Python parity.
    """
    env = os.environ if env is None else env
    return Path(env.get("NS_BOOT_FLOCK_ROOT") or env.get("NS_BOOT_SHARED_ROOT")
                or env.get("NS_HOST_EXCLUSIVE_ROOT") or str(default))


def _parse_record(text: str) -> dict[str, str]:
    record: dict[str, str] = {}
    for line in text.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            record.setdefault(key.strip(), value.strip())
    return record


def live_ancestor_holders(
    root: Path,
    ancestors: "set[int] | frozenset[int] | Callable[[], set[int]] | None" = None,
) -> list[tuple[int, dict[str, str]]]:
    """Live holders in `root`/holders whose pid is an ancestor, as (pid, record).

    The one admission primitive for "this process runs under a held lock": the
    pass-through in `run` and the e2e boot-admission check both use it (#62).
    A holder counts only if its holders/<pid> file is kernel-flocked right now
    (holder_entry_live), so dead-holder residue and PID reuse are refused.
    `ancestors` restricts the match to that pid set (callers that want an OUTER
    admission pass their ancestors without their own pid), or a callable that
    returns that set, called at most once and only when a live holder exists (it
    walks `ps`); None walks ppid from this process (inclusive).  Read-only:
    never unlinks or rewrites another holder's files.  Sorted by pid.
    """
    found: list[tuple[int, dict[str, str]]] = []
    try:
        root_fd = open_trusted_root(root, create=False, shared_sticky=True)
    except OSError:
        return found
    try:
        try:
            hfd = open_sub_dir(root_fd, "holders", create=False, shared_sticky=True)
        except OSError:
            return found
        try:
            for name in sorted(os.listdir(hfd), key=lambda n: (len(n), n)):
                if not name.isdigit():
                    continue
                pid = int(name)
                # pid 0/1 is never a real holder, and launchd (1) is every
                # process's ancestor: a planted, flocked holders/1 would
                # otherwise admit everything on the host.
                if pid <= 1:
                    continue
                # Kernel-flocked holder check eliminates PID-reuse false positives
                # if an earlier holder died via SIGKILL before unlinking holders/<pid>.
                # It runs first because it is a local syscall and ancestry is a ps walk.
                text = holder_entry_live(hfd, name)
                if text is None:
                    continue
                if callable(ancestors):
                    ancestors = set(ancestors())
                if ancestors is not None:
                    if pid not in ancestors:
                        continue
                elif not pid_is_ancestor(pid):
                    continue
                found.append((pid, _parse_record(text)))
        finally:
            os.close(hfd)
    finally:
        os.close(root_fd)
    return found


def _ancestor_holder_mode(root: Path) -> str | None:
    """Return 'exclusive' or 'shared' if a live ancestor holds a lock in `root`/holders."""
    for _pid, record in live_ancestor_holders(root):
        mode = record.get("mode", "")
        if mode in ("exclusive", "shared"):
            return mode
    return None


def _exec_passthrough(
    command: list[str], env_updates: dict[str, str] | None = None
) -> int:
    child_env = os.environ.copy()
    if env_updates:
        child_env.update(env_updates)
    try:
        proc = subprocess.Popen(command, env=child_env, close_fds=FORWARD_INHERITED_FDS)
    except FileNotFoundError:
        print(f"ns_flock: ERROR: command not found: {command[0]}", file=sys.stderr)
        return 127
    for fd in _nvram_transition_fds_in_command(command):
        try:
            os.close(fd)
        except OSError:
            pass
    while True:
        try:
            rc = proc.wait()
            return (128 + (-rc)) if rc < 0 else rc
        except InterruptedError:
            continue


def _parent_holder_live(parent_pid: int, *, direct_parent: bool) -> bool:
    """True while `parent_pid` remains a live ancestor of this holder process.

    Direct children use getppid() (zero subprocess overhead, immune to PID reuse
    because parent exit reparents the child). When launched through a non-exec
    shim/wrapper (where `parent_pid` is a higher ancestor), inspect the process
    ancestry instead so the holder stays alive until `parent_pid` actually exits.
    """
    if parent_pid <= 0:
        return False
    if direct_parent:
        return os.getppid() == parent_pid
    return pid_is_ancestor(parent_pid)


def cmd_hold_for_parent(args: argparse.Namespace) -> int:
    """Background lock holder for shell callers (tools/gates.sh).

    Acquires the lock, writes 'acquired\\n' to --status-file, then stays alive
    until --parent-pid exits or SIGTERM/SIGINT/SIGHUP arrives.
    """
    direct_parent = os.getppid() == args.parent_pid
    parent_alive = lambda: _parent_holder_live(
        args.parent_pid, direct_parent=direct_parent
    )
    if not parent_alive():
        print(
            f"ns_flock: ERROR: --parent-pid {args.parent_pid} is not a live ancestor",
            file=sys.stderr,
        )
        return 2

    legacy_root = Path(args.legacy_boot_root) if args.legacy_boot_root else None
    try:
        pool = FlockPool(
            Path(args.root),
            mode=args.mode,
            cap=args.cap,
            owner_pid=args.parent_pid,
            tier=args.tier,
            purpose=args.purpose,
            cwd=args.cwd,
            record_history=args.history,
            legacy_boot_root=legacy_root,
        )
    except OSError as exc:
        print(f"ns_flock: ERROR: refusing lock root {args.root}: {exc}", file=sys.stderr)
        return 2

    def finish(*_args: object) -> None:
        pool.release()
        os._exit(0)

    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(sig, finish)

    if not pool.acquire(
        wait_s=args.wait,
        poll_s=args.poll,
        parent_pid=args.parent_pid,
        parent_alive=parent_alive,
    ):
        pool.release()
        if not parent_alive():
            print(
                f"ns_flock: ERROR: --parent-pid {args.parent_pid} exited before lock acquisition",
                file=sys.stderr,
            )
            return 2
        return 3

    status_path = Path(args.status_file)
    try:
        status_path.write_text("acquired\n", encoding="utf-8")
    except OSError:
        pool.release()
        return 2

    while parent_alive():
        time.sleep(0.5)
    pool.release()
    return 0


def cmd_describe(args: argparse.Namespace) -> int:
    """Print live holder description for a lock root (used by gates.sh queue notice)."""
    root = Path(args.root)
    try:
        root_fd = open_trusted_root(root, create=False, shared_sticky=True)
    except OSError:
        print("no holder")
        return 0
    try:
        parts: list[str] = []
        try:
            hfd = open_sub_dir(root_fd, "holders", create=False, shared_sticky=True)
            try:
                names = sorted(n for n in os.listdir(hfd) if n.isdigit())
                for name in names:
                    text = holder_entry_live(hfd, name)
                    if text is None:
                        continue
                    kv = dict(l.split("=", 1) for l in text.splitlines() if "=" in l)
                    started = kv.get("started_epoch", "")
                    age = f" (running {max(0, int(time.time()) - int(started))}s)" if started.isdigit() else ""
                    parts.append(
                        f"pid={kv.get('pid', name)} tier={kv.get('tier', '?')} "
                        f"reason={kv.get('reason', '')} cwd={kv.get('cwd', '')} "
                        f"started={kv.get('started', '')}{age} mode={kv.get('mode', 'exclusive')}"
                    )
            finally:
                os.close(hfd)
        except OSError:
            pass
        if len(parts) > 1:
            print(f"{len(parts)} shared holders: " + "; ".join(parts))
        elif parts:
            print(parts[0])
        else:
            try:
                text = read_safe_entry(root_fd, "owner")
                kv = dict(l.split("=", 1) for l in text.splitlines() if "=" in l)
                if kv.get("pid", "").isdigit() and pid_alive(int(kv["pid"])):
                    started = kv.get("started_epoch", "")
                    age = f" (running {max(0, int(time.time()) - int(started))}s)" if started.isdigit() else ""
                    print(
                        f"pid={kv.get('pid', '?')} tier={kv.get('tier', '?')} "
                        f"reason={kv.get('reason', '')} cwd={kv.get('cwd', '')} "
                        f"started={kv.get('started', '')}{age} mode={kv.get('mode', 'exclusive')}"
                    )
                else:
                    print("no holder")
            except OSError:
                print("no holder")
    finally:
        os.close(root_fd)
    return 0


def cmd_ancestor_mode(args: argparse.Namespace) -> int:
    """Print 'exclusive' or 'shared' if a kernel-verified live ancestor holds `root`."""
    mode = _ancestor_holder_mode(Path(args.root))
    if mode:
        print(mode)
    return 0


def cmd_check_slots_root(args: argparse.Namespace) -> int:
    """Validate (or create if missing) a private slot root under trusted ancestors (#3021)."""
    try:
        fd = open_trusted_root(Path(args.path), create=True, shared_sticky=False)
    except OSError as exc:
        print(f"ns_flock: ERROR: refusing slot root {args.path}: {exc}", file=sys.stderr)
        return 1
    os.close(fd)
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="ns_flock.py")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_run = sub.add_parser("run", help="Acquire lock, run command, release on exit")
    p_run.add_argument("--root", required=True)
    p_run.add_argument("--mode", choices=("shared", "exclusive"), required=True)
    p_run.add_argument("--cap", type=int, default=6)
    p_run.add_argument("--wait", type=float, default=7200.0)
    p_run.add_argument("--poll", type=float, default=0.25)
    p_run.add_argument("--notice", type=float, default=300.0)
    p_run.add_argument("--refuse-rc", type=int, default=3)
    p_run.add_argument("--tier", default="")
    p_run.add_argument("--purpose", default="")
    p_run.add_argument("--label", default="ns-flock")
    p_run.add_argument("--admit-env", default="")
    p_run.add_argument("--legacy-boot-root", default="")
    p_run.add_argument("--history", action="store_true")
    p_run.add_argument("--quiet", action="store_true")
    p_run.add_argument("command", nargs=argparse.REMAINDER)
    p_run.set_defaults(func=cmd_run)

    p_hold = sub.add_parser("hold-for-parent", help="Hold lock until parent exits")
    p_hold.add_argument("--root", required=True)
    p_hold.add_argument("--mode", choices=("shared", "exclusive"), required=True)
    p_hold.add_argument("--cap", type=int, default=3)
    p_hold.add_argument("--parent-pid", type=int, required=True)
    p_hold.add_argument("--status-file", required=True)
    p_hold.add_argument("--tier", default="")
    p_hold.add_argument("--purpose", default="")
    p_hold.add_argument("--cwd", default="")
    p_hold.add_argument("--wait", type=float, default=7200.0)
    p_hold.add_argument("--poll", type=float, default=0.5)
    p_hold.add_argument("--legacy-boot-root", default="")
    p_hold.add_argument("--history", action="store_true")
    p_hold.set_defaults(func=cmd_hold_for_parent)

    p_anc = sub.add_parser("ancestor-mode", help="Check if a live ancestor holds the pool")
    p_anc.add_argument("--root", required=True)
    p_anc.set_defaults(func=cmd_ancestor_mode)

    p_stat = sub.add_parser("status", help="Inspect live flock pool status")
    p_stat.add_argument("--root", required=True)
    p_stat.add_argument("--cap", type=int, default=6)
    p_stat.add_argument("--legacy-boot-root", default="")
    p_stat.set_defaults(
        func=lambda a: probe_status(
            Path(a.root),
            a.cap,
            Path(a.legacy_boot_root) if a.legacy_boot_root else None,
        )
    )

    p_desc = sub.add_parser("describe", help="Describe live holders in one line")
    p_desc.add_argument("--root", required=True)
    p_desc.set_defaults(func=cmd_describe)

    p_slots = sub.add_parser("check-slots-root", help="Validate or create private slot root")
    p_slots.add_argument("path")
    p_slots.set_defaults(func=cmd_check_slots_root)

    args = ap.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
