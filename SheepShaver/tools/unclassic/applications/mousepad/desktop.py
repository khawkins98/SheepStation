"""Discover presentation metadata in a host-approved, previously verified APK."""

import configparser
import gzip
import hashlib
import os
from pathlib import Path
import re
import tarfile

from icons import MIB, _Bounded, package_pngs
from mousepad.profiles import PROFILES


def _entry(raw, package):
    # This is a conservative presentation-only subset. Never evaluate Exec,
    # its arguments, desktop actions, TryExec or locale-dependent strings.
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
        or entry.get("Exec", "").partition(" ")[0] != package
    ):
        return None
    label = PROFILES[package]
    name = entry.get("Name", "")
    if name != label and not (
        label == "Ristretto" and name == "Ristretto Image Viewer"
    ):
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
        if (
            not member.isreg()
            or member.name in seen
            or len(seen) >= 64
            or not 0 < member.size <= 65536
        ):
            raise ValueError("unexpected desktop member")
        seen.add(member.name)
        with files.extractfile(member) as src:
            stem = _entry(src.read(), package)
        if stem is not None:
            if found is not None:
                raise ValueError("ambiguous desktop entries")
            found = stem
    if found is None:
        raise ValueError("no visible matching desktop entry")
    return found


def artwork(repo, digest, package):
    if package not in PROFILES:
        raise ValueError("unapproved desktop application")
    pattern = re.compile(
        r"community/aarch64/"
        + re.escape(package)
        + r"-[0-9][A-Za-z0-9+._~-]{1,140}\.apk"
    )
    with Path(repo).open("rb") as stream:
        if (
            os.fstat(stream.fileno()).st_size > 300 * MIB
            or hashlib.file_digest(stream, "sha256").hexdigest() != digest
        ):
            raise ValueError("unapproved Alpine archive")
        stream.seek(0)
        with tarfile.open(fileobj=stream, mode="r:") as outer:
            match = None
            for i, member in enumerate(outer):
                if i >= 512:
                    raise ValueError("too many repository members")
                if pattern.fullmatch(member.name):
                    if match or not member.isreg() or not 0 < member.size <= 256 * MIB:
                        raise ValueError("unexpected app package")
                    match = member
            if match is None:
                raise ValueError("missing app package")
            with (
                outer.extractfile(match) as apk,
                gzip.GzipFile(fileobj=apk) as gz,
                tarfile.open(
                    fileobj=_Bounded(gz, 512 * MIB), mode="r|", ignore_zeros=True
                ) as files,
            ):
                stem = _find(files, package)
    # Icons can precede the desktop entry. Recheck the same pin and read
    # only these two exact regular members with the shared icon validator.
    paths = {n: f"usr/share/icons/hicolor/{n}x{n}/apps/{stem}.png" for n in (16, 32)}
    return package_pngs(repo, digest, package, paths)
