"""Private persistent Mac boot copy. Caller holds the package library exclusively."""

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
        info = disk.lstat()
    except FileNotFoundError:
        with tempfile.TemporaryDirectory(dir=root) as tmp:
            candidate = Path(tmp) / "system"
            subprocess.run(
                ["/bin/cp", "-c", source.resolve(strict=True), candidate], check=True
            )
            candidate.chmod(0o600)
            # Publish once, never replace an existing user's working disk.
            os.link(candidate, disk)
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
    return disk
