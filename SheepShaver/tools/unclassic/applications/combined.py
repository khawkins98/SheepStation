"""Build disposable offline installation media from approved Alpine archives.

The original base and trial archives remain the sources for policy, desktop
discovery and artwork. Alpine must still resolve and install the requested
packages in one signed, no-network transaction before starting any managers.
"""

import hashlib
import re
import tarfile

import trials
from alpine import stage
from alpine.stage import INDEXES, MIB
from mousepad.profiles import ALL_MANAGED, EXPANDED, MANIFEST as MANIFEST
from shared import digest

# Each stage transaction is bounded to 256 APKs / 256 MiB (320 / 384 MiB
# for wayvnc+apps and 384 / 448 MiB for standalone Writer). Standard combined
# unions permit <= 384 APKs / 448 MiB; expanded workspaces adding Writer + 2048
# permit <= 576 APKs / 704 MiB on the RAM-backed guest.
MAX_APKS = 384
MAX_BYTES = 448 * MIB
EXPANDED_MAX_APKS = 576
EXPANDED_MAX_BYTES = 704 * MIB
_APK = re.compile(r"(?:main|community)/aarch64/[A-Za-z0-9][A-Za-z0-9+._~-]{1,140}\.apk")


def _append(
    out,
    path,
    seen,
    size,
    *,
    max_apks=MAX_APKS,
    max_bytes=MAX_BYTES,
    source_apks=256,
    source_bytes=300 * MIB,
):
    # Bound input separately from the union. Duplicated members still
    # consume host work even when their bytes are omitted from the output.
    if path.stat().st_size > source_bytes:
        raise ValueError("oversized source repository")
    local = set()
    with tarfile.open(path, "r:") as source:
        for member in source:
            name = member.name
            if (
                name in local
                or len(local) >= source_apks + len(INDEXES)
                or not member.isfile()
                or member.issparse()
                or not 0 < member.size <= source_bytes
                or (name not in INDEXES and not _APK.fullmatch(name))
            ):
                raise ValueError("unexpected repository member")
            local.add(name)
            with source.extractfile(member) as stream:
                # A path collision includes both signed indexes. Never let
                # tar extraction order choose which snapshot the guest sees.
                fingerprint = hashlib.file_digest(stream, "sha256").digest()
                if name in seen:
                    if seen[name] != fingerprint:
                        raise ValueError("conflicting repository member")
                    continue
                seen[name] = fingerprint
                size += member.size
                if size > max_bytes or len(seen) > max_apks + len(INDEXES):
                    raise ValueError("combined repository exceeds limit")
                stream.seek(0)
                info = tarfile.TarInfo(name)
                info.size = member.size
                out.addfile(info, stream)
    if not set(INDEXES).issubset(local) or len(local) == len(INDEXES):
        raise ValueError("incomplete repository")
    return size


def prepare(work, base, names):
    """Return (path, sha256) for shared.launch under the caller's package lock.

    Pass a fresh private session directory, the original args.repo and a
    nonempty selection of approved trial names. Never publish to the cache.
    """
    path, pin = base
    names = tuple(names)
    if not names or len(set(names)) != len(names) or not set(names) <= ALL_MANAGED.keys():
        raise ValueError("invalid trial selection")
    expanded = bool(set(names) & EXPANDED.keys())
    max_apks = EXPANDED_MAX_APKS if expanded else MAX_APKS
    max_bytes = EXPANDED_MAX_BYTES if expanded else MAX_BYTES
    if (
        not re.fullmatch(r"[a-f0-9]{64}", pin)
        or path.name != pin + ".tar"
        or path.is_symlink()
        or not path.is_file()
        or path.stat().st_size > 384 * MIB
        or digest(path) != pin
    ):
        raise ValueError("unapproved base archive")
    stage.verify_wayvnc_repo(path)
    sources = [("base", path, 320, 384 * MIB)]
    for name in sorted(names):
        approved = trials.approval(path.parent, pin, name)
        if approved is None:
            raise ValueError("missing trial approval")
        is_writer = name == "libreoffice-writer"
        sources.append((name, approved[0], 384 if is_writer else 256, (448 if is_writer else 300) * MIB))

    target = work / "combined.tar"
    with target.open("xb") as file:
        try:
            seen, size = {}, 0
            with tarfile.open(
                fileobj=file, mode="w", format=tarfile.USTAR_FORMAT
            ) as out:
                for _, source, source_apks, source_bytes in sources:
                    size = _append(
                        out,
                        source,
                        seen,
                        size,
                        max_apks=max_apks,
                        max_bytes=max_bytes,
                        source_apks=source_apks,
                        source_bytes=source_bytes,
                    )
            file.flush()
            target.chmod(0o400)
            return target, digest(target)
        except BaseException:
            target.unlink()
            raise
