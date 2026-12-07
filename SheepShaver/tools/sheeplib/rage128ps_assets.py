"""Identity and recovery rules for the optional Rage128Ps game census (#990).

The NDRV is proprietary, so the repository cannot carry it.  It is, however,
an exact contiguous byte range in the user-supplied installed-games disk.  Keep
the carve contract here so the census and the readiness report cannot disagree
about paths, hashes, or the recovery command.
"""

from __future__ import annotations

import hashlib
import os
from pathlib import Path
import shlex
import tempfile


DEFAULT_GAMES_DISK = Path("/Users/Shared/macemu/macos922-games-installed.dsk")
DEFAULT_NDRV = Path("/Users/Shared/macemu/pr863-ATY-Rage128Ps-21008.pef")
LEGACY_NDRV = Path("/private/tmp/pr863-ATY-Rage128Ps-21008.pef")
DEFAULT_DEUS_EX_OPTICAL = Path("/Users/Shared/macemu/Deus Ex.toast")
DEFAULT_SACRIFICE_OPTICAL = Path("/Users/Shared/macemu/Sacrifice [Mac].ISO")

NDRV_OFFSET = 162151296
NDRV_SIZE = 89832
NDRV_SHA256 = "6e87ea55617f5a5328b254ed5bc27a363e1511739f6acbcc0c5aa6b45059b4a7"

MEDIA_IDENTITIES = {
    # Re-pinned 2026-10-19 (#2527): the master was booted directly on 2026-10-02, so its bytes
    # no longer match the 2026-08-24 pin (e5c110ef...), and the recovery clones that held those
    # bytes are gone. The pin is now the copy in the maintainer's private asset store
    # (`macos922-games-installed`), so `sheep doctor --deep` checks against a restorable copy.
    # This identifies the bytes only; it does not re-certify the fresh-clone Finder boot.
    "games-disk": (
        DEFAULT_GAMES_DISK, 7794071040,
        "6f8b7cf3840ad837843b5a888ca397e466a6157de38126e262d080538c70d56a",
    ),
    "deus-ex-optical": (
        DEFAULT_DEUS_EX_OPTICAL, 672724992,
        "f1d5844b6cf00e8fa680748232779180913ca4c76520a1884e27f62da5ffb7f1",
    ),
    "sacrifice-optical": (
        DEFAULT_SACRIFICE_OPTICAL, 679229440,
        "3766eb0b07d92a54fd03e624b386340fc8368cebbc723f69d03331abe9f6aefe",
    ),
}


class NdrvRecoveryError(RuntimeError):
    """The exact stock NDRV could not be verified or recovered."""


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def resolved_games_disk() -> Path:
    return Path(os.environ.get("NS_RAGE128PS_GAMES_DISK", DEFAULT_GAMES_DISK)).expanduser()


def resolved_ndrv() -> Path:
    return Path(os.environ.get("NS_RAGE128PS_NDRV", DEFAULT_NDRV)).expanduser()


def resolved_optical(game: str) -> Path:
    if game == "deus-ex":
        return Path(os.environ.get(
            "NS_RAGE128PS_DEUS_EX_OPTICAL", DEFAULT_DEUS_EX_OPTICAL)).expanduser()
    if game == "sacrifice":
        return Path(os.environ.get(
            "NS_RAGE128PS_SACRIFICE_OPTICAL", DEFAULT_SACRIFICE_OPTICAL)).expanduser()
    raise ValueError(f"unknown Rage128Ps game: {game}")


def recovery_command(disk: Path, target: Path) -> str:
    """A copy/paste recovery command carrying the complete exact carve contract."""
    return (
        f"dd if={shlex.quote(str(disk))} of={shlex.quote(str(target))} "
        f"bs=1 skip={NDRV_OFFSET} count={NDRV_SIZE} && "
        f"shasum -a 256 {shlex.quote(str(target))}"
    )


def _failure(reason: str, disk: Path, target: Path) -> NdrvRecoveryError:
    return NdrvRecoveryError(
        f"{reason}\n"
        f"expected NDRV path: {target}\n"
        f"expected sha256: {NDRV_SHA256}\n"
        f"permanent location: {DEFAULT_NDRV}\n"
        f"recovery command: {recovery_command(disk, target)}"
    )


def carved_ndrv(disk: Path, target: Path = DEFAULT_NDRV) -> bytes:
    """Read and authenticate only the known contiguous NDRV range."""
    try:
        with disk.open("rb") as stream:
            stream.seek(NDRV_OFFSET)
            payload = stream.read(NDRV_SIZE)
    except OSError as exc:
        raise _failure(f"games disk cannot be read: {disk}: {exc}", disk, target) from exc
    actual = hashlib.sha256(payload).hexdigest()
    if len(payload) != NDRV_SIZE or actual != NDRV_SHA256:
        raise _failure(
            f"games disk does not contain the exact stock NDRV at offset {NDRV_OFFSET} "
            f"(read {len(payload)} bytes, sha256 {actual})", disk, target)
    return payload


def ensure_ndrv(target: Path, disk: Path) -> Path:
    """Return an exact NDRV, atomically carving it when the target is absent.

    A present wrong file is never overwritten.  That boundary prevents a typo
    in an explicit override from destroying unrelated user data while still
    making the ordinary purge/missing-file case self-healing.
    """
    target = target.expanduser().resolve()
    disk = disk.expanduser().resolve()
    if target.is_file():
        actual = sha256(target)
        if actual == NDRV_SHA256:
            return target
        raise _failure(f"NDRV exists but has sha256 {actual}; refusing to overwrite it",
                       disk, target)
    if target.exists():
        raise _failure("NDRV target exists but is not a regular file; refusing to replace it",
                       disk, target)

    payload = carved_ndrv(disk, target)
    try:
        target.parent.mkdir(parents=True, exist_ok=True)
        fd, temporary_name = tempfile.mkstemp(
            prefix=f".{target.name}.", suffix=".tmp", dir=target.parent)
        temporary = Path(temporary_name)
        try:
            with os.fdopen(fd, "wb") as stream:
                stream.write(payload)
                stream.flush()
                os.fsync(stream.fileno())
            temporary.chmod(0o644)
            # link(2) publishes without replacing a path created after our
            # initial check.  os.replace() would be atomic but could silently
            # destroy that racing file, violating the fail-closed boundary.
            try:
                os.link(temporary, target)
            except FileExistsError:
                if target.is_file() and sha256(target) == NDRV_SHA256:
                    temporary.unlink()
                    return target
                raise _failure(
                    "NDRV target appeared during recovery; refusing to overwrite it",
                    disk, target)
            temporary.unlink()
        except BaseException:
            temporary.unlink(missing_ok=True)
            raise
    except OSError as exc:
        raise _failure(f"could not stage recovered NDRV: {exc}", disk, target) from exc

    if sha256(target) != NDRV_SHA256:
        raise _failure("staged NDRV failed its post-write identity check", disk, target)
    return target
