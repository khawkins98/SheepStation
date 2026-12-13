"""Private persistent Mac boot copy. Caller holds the package library exclusively."""

from contextlib import contextmanager
import os
from pathlib import Path
import stat
import subprocess
import tempfile


def system_copy(root: Path, source: Path) -> Path:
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
    with stream:
        stream.write(str(os.getpid()) + "\n")
    try:
        yield
    finally:
        marker.unlink()
