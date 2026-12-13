"""Discover presentation metadata in a host-approved, previously verified APK.

The pin binds the repository to the staging receipt. Discovery neither
verifies signatures itself nor grants a launch slot to a dependency.
"""

import configparser
from dataclasses import dataclass
import gzip
import hashlib
import os
from pathlib import Path
import re
import tarfile

from icons import MIB, _Bounded, package_pngs
from icons.resources import suite
from mousepad.profiles import MANIFEST


@dataclass(frozen=True)
class Desktop:
    desktop_id: str
    label: str
    icon: str
    images: dict[int, bytes]


def _entry(raw, package):
    # Only the main, unlocalized section describes this launch. Settings
    # entries and action submenus can name the same program with other flags.
    parser = configparser.ConfigParser(
        interpolation=None, delimiters=("=",), default_section=""
    )
    parser.optionxform = str
    try:
        parser.read_string(raw.decode("utf-8"))
    except configparser.Error as exc:
        raise ValueError("malformed desktop entry") from exc
    if "Desktop Entry" not in parser:
        return None
    entry = parser["Desktop Entry"]
    if (
        entry.get("Type") != "Application"
        or any(
            entry.get(k, "false") != "false"
            for k in ("NoDisplay", "Hidden", "Terminal")
        )
        or "OnlyShowIn" in entry
        or "NotShowIn" in entry
    ):
        return None
    profile = MANIFEST[package]
    # The worker always uses the independently reviewed executable. An
    # unexpected Exec, wrapper or activation path signals changed semantics.
    if (
        entry.get("Exec") != f"{package} {profile.desktop_args}"
        or entry.get("DBusActivatable", "false") != "false"
        or "TryExec" in entry
        or "Path" in entry
    ):
        raise ValueError("unexpected desktop activation")
    name = entry.get("Name", "")
    if not name or name not in (profile.label, profile.alternate_name):
        raise ValueError("unexpected desktop application name")
    stem = entry.get("Icon", "")
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", stem) or ".." in stem:
        raise ValueError("expected an icon name")
    return stem


def _find(files, package):
    found = None
    seen = set()
    for i, member in enumerate(files):
        if i >= 32768:
            raise ValueError("too many APK members")
        if not re.fullmatch(r"usr/share/applications/[^/]+\.desktop", member.name):
            continue
        desktop_id = member.name.rsplit("/", 1)[1]
        if (
            not member.isreg()
            or member.name in seen
            or len(seen) >= 64
            or not 0 < member.size <= 65536
            or not re.fullmatch(
                r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}\.desktop", desktop_id
            )
            or ".." in desktop_id
        ):
            raise ValueError("unexpected desktop member")
        seen.add(member.name)
        with files.extractfile(member) as src:
            stem = _entry(src.read(), package)
        if stem is not None:
            if found is not None:
                raise ValueError("ambiguous desktop entries")
            found = desktop_id, stem
    if found is None:
        raise ValueError("no visible matching desktop entry")
    return found


def _discover(repo, digest, candidates):
    found = {}
    pattern = re.compile(
        r"community/aarch64/("
        + "|".join(map(re.escape, candidates))
        + r")-[0-9][A-Za-z0-9+._~-]{1,140}\.apk"
    )
    with Path(repo).open("rb") as stream:
        if (
            os.fstat(stream.fileno()).st_size > 300 * MIB
            or hashlib.file_digest(stream, "sha256").hexdigest() != digest
        ):
            raise ValueError("unapproved Alpine archive")
        stream.seek(0)
        with tarfile.open(fileobj=stream, mode="r:") as outer:
            for i, member in enumerate(outer):
                if i >= 512:
                    raise ValueError("too many repository members")
                match = pattern.fullmatch(member.name)
                if not match:
                    continue
                package = match[1]
                if (
                    package in found
                    or not member.isreg()
                    or not 0 < member.size <= 256 * MIB
                ):
                    raise ValueError("unexpected app package")
                with (
                    outer.extractfile(member) as apk,
                    gzip.GzipFile(fileobj=apk) as gz,
                    tarfile.open(
                        fileobj=_Bounded(gz, 512 * MIB), mode="r|", ignore_zeros=True
                    ) as files,
                ):
                    found[package] = _find(files, package)
    result = {}
    ids = set()
    for package, (desktop_id, stem) in found.items():
        if desktop_id in ids:
            raise ValueError("duplicate desktop identity")
        ids.add(desktop_id)
        # Icons can precede their desktop entry. Recheck the same pin and
        # decode only the two regular files used by the Classic icon suite.
        paths = {
            n: f"usr/share/icons/hicolor/{n}x{n}/apps/{stem}.png" for n in (16, 32)
        }
        images = package_pngs(repo, digest, package, paths)
        suite(images)
        result[package] = Desktop(desktop_id, MANIFEST[package].label, stem, images)
    return result


def discover_all(repo, digest):
    """Report reviewed desktop identities present in a verified closure."""
    return _discover(repo, digest, MANIFEST)


def discover(repo, digest, package):
    if package not in MANIFEST:
        raise ValueError("unapproved desktop application")
    result = _discover(repo, digest, (package,))
    if package not in result:
        raise ValueError("missing app package")
    return result[package]


def artwork(repo, digest, package):
    return discover(repo, digest, package).images
