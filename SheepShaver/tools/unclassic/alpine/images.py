"""Alpine boot media SHA-256 pins and lightweight offline repo validation."""

import gzip
from pathlib import Path
import re
import tarfile

KERNEL = "fac19d8a244a8bf921081ff993c299220f9eafe2410343cc9c217a745eeeaa43"
INITRD = "4f060df9643210ddc4e6164758a906b0e28121fac59beb15dda7b7dbadd6eee6"
LIVE = "5a5c3af8b52faecae4bfae32ba103a96ab15ccbfc3ba36c079cc7b245fa2627a"

INDEXES = ("main/aarch64/APKINDEX.tar.gz", "community/aarch64/APKINDEX.tar.gz")
MIB = 1 << 20


def _version_at_least(version_bytes, minimum):
    text = version_bytes.decode("ascii", "strict").split("-", 1)[0]
    parts = []
    for piece in text.split("."):
        if not piece.isdigit():
            return False
        parts.append(int(piece))
    while len(parts) < len(minimum):
        parts.append(0)
    return tuple(parts[: len(minimum)]) >= minimum


def verify_wayvnc_repo(tar_path):
    """Host-side archive prerequisite check ensuring the offline Alpine repo
    tar indexes and carries wayvnc >= 0.9, neatvnc >= 0.9, and aml matching
    their APKINDEX-listed member sizes. Installation authenticity and integrity
    are enforced by guest apk signature verification against the pinned ISO."""
    path = Path(tar_path)
    if path.is_symlink() or not path.is_file() or path.stat().st_size == 0:
        raise ValueError("offline repository missing or unreadable")
    catalog = {}
    member_sizes = {}
    entry_re = re.compile(
        rb"(?:^|\n)P:([A-Za-z0-9+._-]+)\nV:([A-Za-z0-9+._~-]+)"
        rb"\nA:(?:aarch64|noarch)\nS:([0-9]{1,10})\n"
    )
    try:
        with tarfile.open(path, "r:") as tar:
            for member in tar:
                name = member.name
                if name in member_sizes or not member.isfile() or member.issparse() or member.size < 0:
                    raise ValueError("unexpected or duplicate repository member")
                member_sizes[name] = member.size
                if name in INDEXES:
                    with tar.extractfile(member) as stream, gzip.GzipFile(fileobj=stream) as gz:
                        raw = gz.read(32 * MIB + 1)
                    if len(raw) > 32 * MIB:
                        raise ValueError("oversized repository index")
                    prefix = str(Path(name).parent)
                    for pkg, ver, size in entry_re.findall(raw):
                        catalog[pkg, ver] = (
                            f"{prefix}/{(pkg + b'-' + ver + b'.apk').decode('ascii')}",
                            int(size),
                        )
    except (tarfile.TarError, gzip.BadGzipFile, EOFError, OSError, UnicodeDecodeError) as exc:
        raise ValueError("invalid offline repository archive") from exc
    if not set(INDEXES).issubset(member_sizes):
        raise ValueError("offline repository missing signed Alpine indexes")
    found = {}
    for required, min_ver in ((b"wayvnc", (0, 9)), (b"neatvnc", (0, 9)), (b"aml", (0,))):
        matched = None
        for (pkg, ver), (apk_member, idx_size) in catalog.items():
            if pkg != required or not _version_at_least(ver, min_ver):
                continue
            if member_sizes.get(apk_member) == idx_size and idx_size > 0:
                matched = ver.decode("ascii")
                break
        if matched is None:
            raise ValueError(
                f"offline repository missing {required.decode()} >= {'.'.join(map(str, min_ver))}; re-stage and re-export kit"
            )
        found[required.decode()] = matched
    return found
