"""Workspace disk lifetime and identity shared by setup and launch.

The installed receipt binds a directory to its prepared configuration and
disk. It survives disconnect. Connection policy and launch generation live
in connection.py and must never be needed to validate a candidate kit.
"""

from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import tempfile

import catalog


@contextmanager
def directory(path, *, wait=False):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        if info.st_uid != os.geteuid() or info.st_mode & 0o077:
            raise ValueError("private workspace required")
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | (0 if wait else fcntl.LOCK_NB))
        except BlockingIOError:
            yield None
        else:
            yield fd
    finally:
        os.close(fd)


def prepared(kit, state, *, raw=None):
    """Validate a candidate or published kit, returning identity and fixed launch args."""
    if raw is None:
        raw = catalog._read(kit / "kit.json", 8192)
    config = json.loads(raw)
    desktop = config.pop("documents", False) if isinstance(config, dict) else None
    expanded = config.pop("expanded", False) if isinstance(config, dict) else None
    if (
        type(desktop) is not bool
        or type(expanded) is not bool
        or (expanded and not desktop)
        or set(config)
        != {
            "boot",
            "live",
            "system",
            "site",
            "sha256",
        }
    ):
        raise ValueError("invalid kit")
    catalog._hex(config["sha256"], r"[a-f0-9]{64}")
    args = ["--build", str(kit), "--state", str(state)]
    if desktop:
        args.append("--documents")
    if expanded:
        args.append("--expanded")
    files = [kit / "pins", kit / "trials/pins", state / ".uc-packages/active.json"]
    for key in ("boot", "live", "system", "site"):
        path = Path(config[key])
        if not path.is_absolute():
            raise ValueError("absolute input required")
        files.extend(
            [path / "vmlinuz-virt", path / "initramfs-virt"]
            if key == "boot"
            else [path]
        )
        args.extend(["--" + key, str(path)])
    if not all(path.is_file() for path in files):
        raise ValueError("missing workspace input")
    # Require an existing disk. A disconnected drive or moved library must
    # never silently look like a new, empty installation.
    disk = disk_identity(state / ".uc-packages/workspace.dsk", Path(config["system"]))
    identity = hashlib.sha256(raw + disk.encode()).hexdigest()
    return identity, [*args, config["sha256"], "--workspace-id", disk]


def receipt_prefix(kit):
    info = kit.lstat()
    if not kit.is_dir() or kit.is_symlink():
        raise ValueError("unexpected workspace directory")
    return f"{info.st_dev}.{info.st_ino} ".encode()


def installed_identity(kit):
    record = catalog._read(kit.parent / "installed", 128)
    prefix = receipt_prefix(kit)
    if not record.startswith(prefix):
        raise ValueError("unexpected workspace folder")
    identity = record[len(prefix) :].decode("ascii")
    catalog._hex(identity, r"[0-9a-f]{64}")
    return identity


def system_copy(root: Path, source: Path) -> Path:
    """Create the private boot copy once under the exclusive package lock."""
    # Only the Mac sees this writable copy. The separate Gallery is always
    # regenerated, so an old Finder client cannot replace a new launch plan.
    disk = root / "workspace.dsk"
    try:
        disk.lstat()
    except FileNotFoundError:
        with tempfile.TemporaryDirectory(dir=root) as tmp:
            candidate = Path(tmp) / "system"
            subprocess.run(
                ["/bin/cp", "-c", source.resolve(strict=True), candidate], check=True
            )
            candidate.chmod(0o600)
            # Publish once, never replace an existing user's working disk.
            os.link(candidate, disk)
    disk_identity(disk, source)
    return disk


def disk_identity(disk: Path, source: Path) -> str:
    info = disk.lstat()
    if (
        not stat.S_ISREG(info.st_mode)
        or info.st_uid != os.geteuid()
        or info.st_nlink != 1
        or stat.S_IMODE(info.st_mode) != 0o600
        or info.st_size != source.stat().st_size
        or disk.samefile(source)
    ):
        raise ValueError("invalid private workspace disk")
    return f"{info.st_dev}.{info.st_ino}"


class WorkspaceUse:
    """One launch. A failed drain must survive unrelated cleanup exceptions."""

    def __init__(self):
        self.mac_active = False


@contextmanager
def in_use(root):
    # The catalog flock dies with this process. A hard-killed supervisor
    # may leave a separately launched Mac writing the same disk. Fail
    # closed until the owner has checked for that guest.
    marker = root / "workspace.in-use"
    try:
        stream = marker.open("x")
    except FileExistsError:
        raise SystemExit(
            "Previous workspace may still be running. See workspace recovery in docs/dev/UNCLASSIC.md."
        ) from None
    guard = WorkspaceUse()
    try:
        with stream:
            stream.write(str(os.getpid()) + "\n")
        yield guard
    finally:
        if not guard.mac_active:
            marker.unlink()
