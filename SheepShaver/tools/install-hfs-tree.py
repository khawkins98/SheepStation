#!/usr/bin/env python3
"""Install a host directory tree onto a raw HFS image without losing Mac forks.

The source tree is expected to come from ``unar`` on macOS, where FinderInfo and
resource forks are represented as extended attributes.  Each regular file is
wrapped as MacBinary II before being passed to hfsutils' ``hcopy -m``.

The destination directory must not already exist.  This deliberately avoids an
implicit merge or replacement policy on a reusable workload disk.
"""

from __future__ import annotations

import argparse
import contextlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from typing import Callable

ProgressFn = Callable[[str], None]


def _print_progress(message: str) -> None:
    print(message)


MAC_EPOCH_DELTA = 2_082_844_800


def _run(*argv: str, check: bool = True,
         env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
    # hmount echoes the volume name in its own banner ("current volume is now
    # ..."); callers pass a MacRoman-encoded volume name (see e.g.
    # software_stage._validate_volume_name), so any
    # accented title comes back through this same subprocess's stdout/stderr.
    # `text=True`'s default UTF-8 decode raised UnicodeDecodeError on those
    # bytes -- decode as MacRoman instead, the encoding the name actually is.
    return subprocess.run(argv, check=check, encoding="mac_roman", capture_output=True, env=env)


def _mkdir(path: str, env: dict[str, str] | None = None) -> None:
    """`hmkdir`, tolerating a folder that is already there.

    `sheep stage` always builds a fresh image, so every folder it creates is new and this
    never mattered. SheepStation's writable volumes (#1012) install into a volume that
    already has contents -- a "put back" writes a hand-over folder onto the same disk it
    came from -- where an existing folder is the ORDINARY case, not an error. Measured:
    `hmkdir ":Games:"` exits 1 with `file exists`, which aborted the whole install.

    Only that exact condition is tolerated; every other hmkdir failure still raises.
    """
    result = _run("hmkdir", path, check=False, env=env)
    if result.returncode == 0:
        return
    if "file exists" in (result.stderr or "").lower():
        return
    raise subprocess.CalledProcessError(
        result.returncode, ("hmkdir", path), result.stdout, result.stderr)


def _crc16(data: bytes) -> int:
    crc = 0
    for value in data:
        crc ^= value << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def _finder_info(path: Path) -> bytes:
    result = _run("xattr", "-px", "com.apple.FinderInfo", str(path), check=False)
    if result.returncode != 0:
        return bytes(32)
    try:
        value = bytes.fromhex("".join(result.stdout.split()))
    except ValueError as exc:
        raise RuntimeError(f"invalid FinderInfo on {path}: {exc}") from exc
    return (value + bytes(32))[:32]


def _resource_fork(path: Path) -> bytes:
    fork = Path(f"{path}/..namedfork/rsrc")
    try:
        return fork.read_bytes()
    except FileNotFoundError:
        return b""


HFS_NAME_MAX = 31

# How long a tail after the last dot is still an extension rather than part of the
# name. Mirrors volumes.rs's `split_extension`.
_MAX_EXTENSION_LEN = 8


def _macroman(name: str) -> bytes:
    """`name` as the MacRoman bytes HFS stores, or raise.

    Judges ONLY representability -- not length, not ':'. Those two are decided
    where the guest-side name is chosen, because a caller that shortens
    (`_fitted_name`) fixes both, while one that does not (`_mac_name`) refuses
    both. A character MacRoman cannot carry is refused either way: shortening
    would not have helped it, and transliterating it is #1017's problem.
    """
    try:
        encoded = name.encode("mac_roman")
    except UnicodeEncodeError as exc:
        offending = list(dict.fromkeys(char for char in name
                                       if _cannot_encode_macroman(char)))
        described = ", ".join(
            f"'{char}' (U+{ord(char):04X})" for char in offending)
        raise ValueError(
            f"'{name}' contains "
            f"{'a character' if len(offending) == 1 else 'characters'} that classic Mac OS "
            f"cannot store in MacRoman: {described}. Shortening cannot fix unsupported "
            "characters. Rename the file or folder using MacRoman-compatible Western letters, "
            "numbers, or punctuation, then try again. Nothing was copied.") from exc
    if not encoded:
        raise ValueError(f"'{name}' has no characters left once HFS-encoded")
    return encoded


def _cannot_encode_macroman(character: str) -> bool:
    try:
        character.encode("mac_roman")
        return False
    except UnicodeEncodeError:
        return True


def _mac_name(name: str) -> bytes:
    """The strict form: the name must already be one HFS can hold, or the copy is
    refused. Used by every caller that has NOT asked for shortening -- the CLI, and
    through it SheepStation's interactive drop / put-back paths, which do their own
    shortening (with the user's consent) before the tree ever reaches this script."""
    if ":" in name:
        raise ValueError(
            f"'{name}' contains a colon, which classic Mac OS reserves as its "
            "path separator; rename the file (or the entry inside the archive) "
            "and try again")
    encoded = _macroman(name)
    if len(encoded) > HFS_NAME_MAX:
        raise ValueError(
            f"'{name}' is longer than the {HFS_NAME_MAX} characters classic Mac OS "
            "filenames allow; rename it (or the entry inside the archive) and try "
            "again")
    return encoded


def _split_extension(name: str) -> tuple[str, str]:
    """Split into the stem to truncate and the extension to keep.

    A leading dot is not an extension -- `.profile` is a whole name -- and neither is
    a long tail after the last dot, which is far more likely to be part of the name
    than a type suffix.
    """
    dot = name.rfind(".")
    if dot > 0 and len(name) - dot <= _MAX_EXTENSION_LEN:
        return name[:dot], name[dot:]
    return name, ""


def _fitted_name(name: str, taken: set[str]) -> str:
    """The name Mac OS would give this file, avoiding everything in `taken`.

    SECOND IMPLEMENTATION OF ONE RULE. The first is
    `SheepStation/src-tauri/src/volumes.rs::hfs_fitted_name`, which is Rust because
    it also has to be what renames the user's own files for the interactive paths.
    This one is Python because `sheep stage` is a Python CLI that SheepStation
    shells. Neither language can call the other's copy without a process boundary
    that neither path can afford, so the two are held together by a shared table of
    cases instead: `tools/testdata/hfs-fitted-names.json` is read by BOTH this
    module's tests and volumes.rs's, so a change to either implementation that
    changes an answer fails a gate in both languages.

    `taken` holds LOWERCASED names, and must be scoped to ONE guest directory: HFS
    is case-insensitive, so `Report.txt` and `report.txt` are one file on the volume
    and the second copy silently replaces the first -- but two files of the same name
    in different folders are not a collision at all, and de-duplicating them would
    rename a file for no reason.

    The ` 2` suffix is counted INTO the 31-character budget rather than appended
    after truncating, so de-duplicating can never push a name back over the limit --
    which would refuse the copy for the very reason the shortening happened.

    Measured in CHARACTERS where HFS measures MacRoman BYTES; MacRoman is a
    single-byte encoding, so for every name that survives `_macroman` above the two
    counts are the same number.
    """
    cleaned = "".join("-" if c in (":", "\0") else c for c in name).strip()
    if cleaned in ("", ".", ".."):
        raise ValueError(f"'{name}' is not a name classic Mac OS can use")
    _macroman(cleaned)
    stem, ext = _split_extension(cleaned)
    for attempt in range(1, 1000):
        suffix = "" if attempt == 1 else f" {attempt}"
        room = max(0, HFS_NAME_MAX - len(ext) - len(suffix))
        candidate = stem[:room] + suffix + ext
        if not candidate:
            raise ValueError(f"'{name}' is not a name classic Mac OS can use")
        if candidate.lower() not in taken:
            return candidate
    raise ValueError(
        f"'{name}' cannot be given a shorter name that is not already used in this "
        "folder")


def _fit_tree(entries) -> tuple[dict[tuple[str, ...], tuple[str, ...]], list[dict]]:
    """Map every source-relative path to the path it will have on the guest volume.

    `entries` is (relative parts, is_dir) in parent-before-child order -- which is
    exactly what `_walk_tree` yields, since it sorts by (depth, path).

    De-duplication is PER GUEST DIRECTORY, keyed by the fitted parent path: that is
    what the Finder will actually show, and it is where two names that truncate to
    the same thing would silently become one file.

    Returns (mapping, changes), where each change is the {folder, from, to} shape
    volumes.rs's `NameChange` serializes -- `folder` being the folder's FITTED path,
    since that is where the user will go looking for the file.
    """
    fitted: dict[tuple[str, ...], tuple[str, ...]] = {(): ()}
    taken: dict[tuple[str, ...], set[str]] = {}
    changes: list[dict] = []
    for parts, _is_dir in entries:
        parent, name = parts[:-1], parts[-1]
        parent_fitted = fitted[parent]
        used = taken.setdefault(parent_fitted, set())
        chosen = _fitted_name(name, used)
        used.add(chosen.lower())
        fitted[parts] = (*parent_fitted, chosen)
        if chosen != name:
            changes.append({"folder": "/".join(parent_fitted),
                            "from": name, "to": chosen})
    return fitted, changes


def _hfs_path(parts: tuple[str, ...], *, directory: bool = False) -> str:
    value = ":" + ":".join(parts)
    return value + ":" if directory else value


def _write_macbinary(source: Path, output: Path, *, guest_name: str | None = None) -> None:
    # `guest_name` is the name the file will have ON THE VOLUME, which is not the
    # host name whenever it had to be shortened to fit. The MacBinary header carries
    # a name of its own and hcopy honours it, so a header still naming the long
    # original would land the file under a name the destination path did not choose.
    name = _mac_name(guest_name if guest_name is not None else source.name)
    data = source.read_bytes()
    resource = _resource_fork(source)
    finfo = _finder_info(source)

    header = bytearray(128)
    header[1] = len(name)
    header[2:2 + len(name)] = name
    header[65:69] = finfo[0:4]
    header[69:73] = finfo[4:8]
    header[73:74] = finfo[8:9]
    header[75:79] = finfo[10:14]
    header[79:81] = finfo[14:16]
    struct.pack_into(">I", header, 83, len(data))
    struct.pack_into(">I", header, 87, len(resource))
    mac_time = max(0, int(source.stat().st_mtime) + MAC_EPOCH_DELTA)
    struct.pack_into(">I", header, 91, mac_time)
    struct.pack_into(">I", header, 95, mac_time)
    header[101:102] = finfo[9:10]
    header[122] = 129
    header[123] = 129
    struct.pack_into(">H", header, 124, _crc16(bytes(header[:124])))

    def padded(value: bytes) -> bytes:
        return value + bytes((-len(value)) % 128)

    output.write_bytes(bytes(header) + padded(data) + padded(resource))


def _walk_tree(source: Path):
    """Yield (path, is_dir) for every entry under `source`, in the same
    (depth, path) order _inventory() has always used -- after validating
    each entry is something this pipeline can actually represent: every path
    component is representable in MacRoman, and the entry is a real directory
    or a real file, NEVER a symlink (broken or not) or anything else.

    It deliberately does NOT judge a component's LENGTH, or a ':' in it: both
    are decided by whoever chooses the guest-side name (_inventory() below,
    strictly or by shortening), not by the walk. Judging them here would
    refuse a tree `sheep stage` can now shorten and copy perfectly well, in a
    function two of software_stage.py's callers use only to SIZE and HASH the
    payload -- neither of which cares what the names come out as.

    Shared by _inventory() (install()'s own preflight) AND, via
    software_stage.py's `_installer()._walk_tree(...)`, by
    plan_volume_bytes() and source_key() -- so a symlink is refused at the
    FIRST point ANY of them touches the tree. Before this was hoisted here,
    only _inventory() checked, which ran LAST in the actual `sheep stage`
    pipeline (source_key() and plan_volume_bytes() both walk the same tree
    earlier): a valid symlink's target got read (and its bytes hashed into a
    cache key that was then discarded) before _inventory() ever got a
    chance to refuse it, and a BROKEN symlink -- an explicitly routine R4
    trigger, e.g. a `.zip` shipping a dangling reference -- would silently
    vanish from source_key()'s walk instead (is_file()/is_dir() both return
    False for a target that doesn't exist, so it was neither hashed nor
    rejected there) rather than being refused with a clear diagnosis.
    """
    for path in sorted(source.rglob("*"), key=lambda item: (len(item.parts), str(item))):
        relative = path.relative_to(source)
        for part in relative.parts:
            _macroman(part)
        if path.is_symlink():
            # unar preserves symlink entries verbatim (unlike ../ and absolute
            # paths, which it already sanitizes). path.is_file()/is_dir() below
            # FOLLOW symlinks, so a source tree containing one that points
            # outside the tree (readme.txt -> /Users/you/.ssh/id_rsa) would
            # otherwise get that target's bytes read and copied straight onto
            # the guest volume -- a real exfiltration path, since untrusted
            # archives are exactly this pipeline's intended input. Refuse
            # every symlink rather than trying to prove a given one resolves
            # back inside the source tree: a refused archive is a bug report,
            # a silently exfiltrating one is not.
            raise ValueError(f"unsupported symlink entry (refusing to follow it): {path}")
        if path.is_dir():
            yield path, True
        elif path.is_file():
            yield path, False
        else:
            raise ValueError(f"unsupported non-file entry: {path}")


def _inventory(source: Path, destination: str, *, shorten: bool = False):
    """Everything install() needs to know before it touches the disk: the entries
    to create, the guest-side path each one gets, and what that renamed.

    Returns (directories, files, fitted, changes). `fitted` maps a source-relative
    parts tuple to the parts tuple to use on the volume; with `shorten` false it is
    the identity, and any name HFS cannot hold refuses the whole copy here, exactly
    as it always did.
    """
    if destination:
        _mac_name(destination)
    directories: list[Path] = []
    files: list[Path] = []
    entries: list[tuple[tuple[str, ...], bool]] = []
    for path, is_dir in _walk_tree(source):
        (directories if is_dir else files).append(path)
        entries.append((path.relative_to(source).parts, is_dir))

    if shorten:
        fitted, changes = _fit_tree(entries)
        return directories, files, fitted, changes

    fitted = {}
    for parts, _is_dir in entries:
        for part in parts:
            _mac_name(part)
        fitted[parts] = parts
    return directories, files, fitted, []


def install(source: Path, disk: Path, destination: str, *, dry_run: bool,
            progress: ProgressFn = _print_progress,
            hfs_home: Path | None = None,
            shorten: bool = False) -> list[dict]:
    """Copy `source`'s tree onto `disk`, MacBinary-encoded so forks survive.

    Returns the list of {folder, from, to} renames it made -- empty unless
    `shorten` is set.

    `shorten` decides what happens to a name classic Mac OS will not take (over 31
    MacRoman characters, or carrying a ':'). False -- the default, and what the CLI
    and SheepStation's interactive drop / put-back paths use -- refuses the whole
    copy and says which name it was, because those files are the USER'S OWN: they
    named them, they know where to find them, and SheepStation offers them the
    shortening itself, with the `old -> new` list in front of them before anything
    is renamed.

    True is for the Software Library staging path (`sheep stage`), where the
    relationship is the other way round. The user did not author the names inside a
    downloaded archive and has no way to change them -- "rename the entry inside
    the archive" is not an instruction a person using a GUI app can act on -- so a
    single readme with a long modern filename made the whole title unstageable.
    Asking them to approve `SomeReadmeFromInsideTheArchive.txt -> SomeReadmeFromI 2.txt`
    is noise standing between them and the software. Shorten, and report it after
    (see cmd_stage's `renamed`), which is also where the honest caveat lives: a
    classic Mac application finds its files BY NAME, so renaming one inside an
    application folder can stop that application working. That is accepted here
    because the alternative is a title that does not stage at all -- but it is said
    out loud, so a later failure is attributable rather than mysterious.

    `destination` names a subfolder to nest the tree under; pass "" to install the
    tree's contents directly at the volume root (no wrapper folder created). Every
    `software_stage.py` caller wants root placement -- a volume whose sole content
    is an application belongs at the top level Finder shows when the disc mounts,
    not one level down inside a folder that duplicates the volume's own name.

    `progress` receives every human-readable status line this function would
    otherwise print to stdout (preflight summary, hmount banner, per-file copy
    progress). It defaults to printing on stdout, which is what this module's own
    CLI (`main()` below) and any other direct caller wants. `software_stage.py`
    passes a progress callback that writes to stderr instead, so `sheep stage
    --json`'s stdout carries nothing but the final JSON object -- these lines are
    not part of that contract.

    `hfs_home`, when given, is used verbatim as HOME for the whole hmount..humount
    sequence below instead of a private one created here -- lets a caller
    whose preceding `hformat` call ALSO writes $HOME/.hcwd share ONE throwaway
    HOME across every hfsutils invocation it makes, rather than isolating each
    call separately for no reason. The caller owns `hfs_home`'s lifecycle
    (creation and cleanup); when
    None (the default -- direct CLI usage via main()), install() creates and
    cleans up its own.
    """
    if not source.is_dir():
        raise ValueError(f"source directory does not exist: {source}")
    if not disk.is_file():
        raise ValueError(f"HFS image does not exist: {disk}")
    directories, files, fitted, changes = _inventory(source, destination, shorten=shorten)
    resource_bytes = sum(len(_resource_fork(path)) for path in files)
    data_bytes = sum(path.stat().st_size for path in files)
    progress(f"preflight: {len(directories)} directories, {len(files)} files, "
             f"{data_bytes} data bytes, {resource_bytes} resource bytes")
    for change in changes:
        where = f"{change['folder']}/" if change["folder"] else ""
        progress(f"shortened to fit: {where}{change['from']} -> {change['to']}")
    if dry_run:
        return changes

    prefix = (destination,) if destination else ()
    mounted = False
    # hfsutils tools keep "which volume is currently mounted" in $HOME/.hcwd --
    # a per-user file, not a per-process one (confirmed via `strings $(which
    # hmount)`). Two concurrent install() calls sharing the real HOME race on
    # that file: hmount A ; hmount B silently rebinds hcopy/humount for BOTH
    # callers to B's volume, so A's humount can unmount B's volume mid-copy
    # (or vice versa) and one run's files land on the other run's image. Give
    # this call its own throwaway HOME for every hfsutils invocation in the
    # sequence below, so its mount state can never leak into, or be clobbered
    # by, another concurrent install(). The directory has to live for the
    # WHOLE hmount..humount sequence, not be refreshed per call -- hmount's
    # .hcwd write is what the later hmkdir/hcopy/humount calls in this same
    # sequence read back. contextlib.nullcontext lets a caller-supplied
    # hfs_home flow through this same `with` unchanged, without this
    # function creating (or cleaning up) a directory it doesn't own.
    home_context = (contextlib.nullcontext(str(hfs_home)) if hfs_home is not None
                    else tempfile.TemporaryDirectory(prefix="newsheep-hfs-home-"))
    with home_context as home:
        env = {**os.environ, "HOME": home}
        try:
            result = _run("hmount", str(disk), env=env)
            mounted = True
            if result.stdout:
                progress(result.stdout.rstrip("\n"))
            if destination:
                _mkdir(_hfs_path(prefix, directory=True), env=env)
            for directory in directories:
                # `fitted` -- not the host-relative parts -- is what the guest path
                # is built from, so a shortened folder name is used consistently by
                # the hmkdir here and by every hcopy into it below.
                parts = (*prefix, *fitted[directory.relative_to(source).parts])
                _mkdir(_hfs_path(parts, directory=True), env=env)

            with tempfile.TemporaryDirectory(prefix="newsheep-macbinary-") as temp:
                macbinary = Path(temp) / "payload.bin"
                for index, path in enumerate(files, start=1):
                    relative = path.relative_to(source)
                    guest_parts = fitted[relative.parts]
                    _write_macbinary(path, macbinary, guest_name=guest_parts[-1])
                    target = _hfs_path((*prefix, *guest_parts))
                    _run("hcopy", "-m", str(macbinary), target, env=env)
                    if index == 1 or index % 50 == 0 or index == len(files):
                        progress(f"copied {index}/{len(files)}: {relative}")
        finally:
            if mounted:
                result = _run("humount", check=False, env=env)
                if result.returncode != 0:
                    print(f"warning: humount failed: {result.stderr.strip()}", file=sys.stderr)
    return changes


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--disk", type=Path, required=True)
    parser.add_argument("--destination", required=True)
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()
    try:
        install(args.source.resolve(), args.disk.resolve(), args.destination,
                dry_run=args.dry_run)
    except (OSError, subprocess.CalledProcessError, RuntimeError, ValueError) as exc:
        print(f"install-hfs-tree: {exc}", file=sys.stderr)
        if isinstance(exc, subprocess.CalledProcessError) and exc.stderr:
            print(exc.stderr.strip(), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
