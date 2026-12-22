"""Turn host-side software into media the guest can mount.

The pipeline is resolve -> normalize -> cache -> insert, with a file path as
the interface between stages. This module owns normalize. Insertion is
SheepStation's existing insert_runtime_optical and is not touched here.
"""

from __future__ import annotations

import functools
import fcntl
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

_TOOLS = Path(__file__).resolve().parents[1]
for _sub in (_TOOLS / "core", _TOOLS / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

import apm

from . import media

BS = apm.BS
HEADROOM_BYTES = 512 * 1024      # HFS catalog/extents overhead plus slack
MIN_VOLUME_BYTES = 800 * 1024    # retained conservative floor for small title images
# Staged images are also inserted as CDs, and the optical path (`sheep preflight --optical`)
# requires a whole number of 2,048-byte CD sectors. hdiutil keeps the requested size exactly,
# so a plan rounded only to the 512-byte APM block made ~3 in 4 titles uninsertable as a
# disc (#2301). 2,048 is also a 512 multiple, so the disk path is unchanged.
IMAGE_ALIGN_BYTES = 2048

# HFS+ charges storage in allocation-block quanta, not exact byte counts, and
# every FORK of every file consumes at least one whole block no matter how
# small it is; the catalog/extents B-trees also grow with the number of
# files and directories, not their size. A flat one-time HEADROOM_BYTES
# cannot represent either cost -- it is sized for "a handful of files", and
# a payload of many small files (a game's data folder, a font set, an
# unstuffed System Folder -- ordinary classic-Mac software, not a rare
# edge) blows straight through it even though the total byte count looks
# tiny. Measured: 3000x 100-byte files (300 KB of payload) planned an
# 824,320-byte volume under the old flat-headroom formula and the legacy copy
# failed at file 1132 with the volume full. The product format is now HFS+, but
# retaining that proven-conservative planner avoids reintroducing the undersize.
#
# PER_FORK_OVERHEAD_BYTES is a FLOOR, not a fixed truth -- it is not sized
# for all volumes. Classic HFS's allocation bitmap is 16-bit (at most 65535
# blocks), so legacy HFS formatting used a real block size of
# bs = 512 * ceil(volume_sectors / 65535) -- see
# _hfs_allocation_block_size() below -- and that real bs overtakes this
# flat constant once the volume passes roughly 600 MB, at which point a
# flat charge under-allocates by (bs - PER_FORK_OVERHEAD_BYTES) per fork,
# the same shape of bug this section fixed for many small files, just at
# the other end of the size range. plan_volume_bytes() derives the real bs
# from a first-pass estimate and recharges per fork at
# max(PER_FORK_OVERHEAD_BYTES, bs) for exactly this reason -- do not read
# this constant as "always enough".
PER_FORK_OVERHEAD_BYTES = 8 * 1024
PER_ENTRY_OVERHEAD_BYTES = 1024        # catalog/extents B-tree growth per file or folder


def _hfs_allocation_block_size(volume_bytes: int) -> int:
    """Conservative HFS-era allocation block size ceiling for a volume of this
    size. Classic HFS's allocation bitmap can address at most 65535 blocks, so
    its block size was the smallest 512-byte-aligned value covering the whole
    volume: bs = 512 * ceil(volume_sectors / 65535). Below ~600 MB this is
    always <= PER_FORK_OVERHEAD_BYTES's 8 KiB and plan_volume_bytes()'s flat
    charge already covers it; above that this grows past it."""
    sectors = (volume_bytes + BS - 1) // BS
    blocks_needed = -(-sectors // 65535)  # ceil division
    return BS * max(blocks_needed, 1)


class StageError(ValueError):
    """The input cannot be staged, or a host tool failed."""


def _native_mount_receipt_exists(image: Path) -> bool:
    """Whether native-hfsplus left recovery state beside ``image``.

    A receipt is the helper's authority to decide whether its backing image is
    still attached. Do not parse or follow it here: unreadable, malformed, or
    dangling-symlink state is just as unsafe to discard as a valid receipt.
    """
    receipt = image.parent / f".{image.name}.native-mount.json"
    try:
        receipt.lstat()
    except FileNotFoundError:
        return False
    except OSError:
        # A failed metadata probe cannot prove that recovery state is absent.
        return True
    return True


def _walk_tree(root: Path):
    """Deterministic product walk; links are refused instead of dereferenced."""
    for path in sorted(root.rglob("*")):
        if path.is_symlink():
            raise StageError(f"symlink entries cannot be staged: {path}")
        if path.is_dir():
            yield path, True
        elif path.is_file():
            yield path, False


def _finder_info(path: Path) -> bytes:
    result = subprocess.run(["/usr/bin/xattr", "-px", "com.apple.FinderInfo", str(path)],
                            text=True, capture_output=True)
    if result.returncode:
        return bytes(32)
    try:
        value = bytes.fromhex(result.stdout)
    except ValueError as exc:
        raise StageError(f"could not decode FinderInfo for {path}: {exc}") from exc
    return value[:32].ljust(32, b"\0")


def _app_contents_dir(module_file: Path | None = None) -> Path | None:
    """Return `SheepStation.app/Contents` when running from an app bundle's launcher."""
    resolved = (module_file or Path(__file__)).resolve()
    # Packaged layout: Contents/Resources/launcher/SheepShaver/tools/sheeplib/software_stage.py
    if (len(resolved.parents) > 5
            and resolved.parents[3].name == "launcher"
            and resolved.parents[4].name == "Resources"
            and resolved.parents[5].name == "Contents"):
        return resolved.parents[5]
    return None


def _packaged_unar_path(module_file: Path | None = None) -> Path | None:
    """Return `Contents/MacOS/unar` when running from a SheepStation.app bundle."""
    contents = _app_contents_dir(module_file)
    return (contents / "MacOS" / "unar") if contents is not None else None


def _is_packaged_release_app(contents: Path) -> bool:
    """Whether `contents` is a packaged release `.app` rather than a dev `.app` build.

    WHY: `pnpm build` / `tauri build --bundles app` emits a dev `.app` containing `launcher/`
    without `package-release.py`'s bundled `MacOS/SheepShaver`, `MacOS/unar`, or
    `Resources/Licenses/`. Fail closed (refusing Homebrew `PATH`) only inside packaged release
    bundles so a missing release helper never hides behind developer tooling while dev `.app`
    bundles and source checkouts keep `shutil.which("unar")`.
    """
    return (
        (contents / "MacOS" / "SheepShaver").exists()
        or (contents / "Resources" / "Licenses").is_dir()
        or (contents / "Resources" / "licenses").is_dir()
    )


def _resolve_tool(tool: str, module_file: Path | None = None) -> str | None:
    """Resolve a host helper: bundled `Contents/MacOS/unar` when executable, else `PATH`."""
    if tool == "unar":
        contents = _app_contents_dir(module_file)
        if contents is not None:
            bundled = contents / "MacOS" / "unar"
            if bundled.is_file() and os.access(bundled, os.X_OK):
                return str(bundled)
            # Inside a packaged release .app, never fall back to Homebrew on PATH and hide a
            # broken bundle. Dev `.app` bundles without bundled engine/licenses fall back.
            if _is_packaged_release_app(contents):
                return None
    return shutil.which(tool)


def _require(tool: str) -> str:
    path = _resolve_tool(tool)
    if not path:
        contents = _app_contents_dir() if tool == "unar" else None
        if contents is not None and _is_packaged_release_app(contents):
            bundled = contents / "MacOS" / "unar"
            raise StageError(
                f"required host tool not found: {tool} (expected bundled helper at {bundled})")
        raise StageError(f"required host tool not found: {tool} (brew install unar)")
    return path


def _resource_fork_bytes(path: Path) -> int:
    # macOS CPython does not implement os.getxattr/setxattr (Linux-only in the
    # stdlib); read them through macOS's ..namedfork/rsrc pseudo-file.
    try:
        return os.stat(f"{path}/..namedfork/rsrc").st_size
    except OSError:
        return 0


def _copy_file_with_forks(source: Path, destination: Path) -> None:
    """Copy one regular file with its resource fork and FinderInfo, or refuse.

    `ditto --rsrc --extattr` is the copier native-hfsplus.py already uses. The fork length
    and FinderInfo are compared afterwards because a copy that silently drops either one
    produces a file that looks right on the Mac and does nothing: a classic application
    keeps its code in the resource fork, and type/creator decide what opens it.
    """
    source, destination = Path(source), Path(destination)
    if source.is_symlink() or not source.is_file():
        raise StageError(f"only a regular file can be staged on its own: {source}")
    result = subprocess.run(
        ["/usr/bin/ditto", "--rsrc", "--extattr", str(source), str(destination)],
        text=True, capture_output=True)
    if result.returncode:
        raise StageError(f"could not copy {source.name}: {result.stderr.strip()}")
    if (_resource_fork_bytes(destination) != _resource_fork_bytes(source)
            or _finder_info(destination) != _finder_info(source)):
        raise StageError(
            f"{source.name}: its resource fork or Finder information did not survive the "
            "copy, so it was not staged")


def _lone_file_facts(source: Path) -> dict:
    """What a one-file disc must reproduce: data-fork length, resource-fork length and digest,
    and Finder type/creator (the first 8 bytes of FinderInfo)."""
    digest = hashlib.sha256()
    try:
        with open(f"{source}/..namedfork/rsrc", "rb") as fp:
            for chunk in iter(lambda: fp.read(_HASH_CHUNK), b""):
                digest.update(chunk)
    except OSError:
        pass
    return {"data_len": Path(source).stat().st_size,
            "rsrc_len": _resource_fork_bytes(source),
            "rsrc_sha256": digest.hexdigest(),
            "type_creator": _finder_info(source)[:8]}


def _verify_lone_file_image(image: Path, name: str, expected: dict) -> None:
    """Read the finished HFS+ catalog back and refuse unless the file arrived intact.

    _copy_file_with_forks checks the temporary APFS copy; this checks what the guest will
    actually read: exactly one root-folder file of that name, its data-fork length, its
    resource-fork length and bytes (sha256), and the type/creator in its catalog FInfo
    (HFSPlusCatalogFile.userInfo, 48 bytes into the record value). It reads the image file
    without attaching it. It does not compare data-fork bytes (only length) or Finder flags.
    """
    import unicodedata
    from contextlib import closing
    from ns_hfs_disk_receipt import Extent, Fork, Reader, parse_apm, select_volume

    want = unicodedata.normalize("NFD", name)
    try:
        with closing(Reader(image)) as reader:
            _, volume, _ = select_volume(reader, parse_apm(reader))
            matches = [item for item in volume.catalog_inventory()
                       if item["type"] == "file" and item["parentCNID"] == 2
                       and unicodedata.normalize("NFD", item["name"]) == want]
            if len(matches) != 1:
                raise StageError(f"{name}: expected one copy at the disc's root, found {len(matches)}")
            item = matches[0]
            rsrc = item["resourceFork"]
            got_rsrc = b""
            if rsrc and rsrc["size"]:
                got_rsrc = volume.read_fork(
                    Fork(rsrc["size"], rsrc["totalBlocks"], [Extent(*s) for s in rsrc["extents"]]),
                    f"{name} resource fork")
            raw = item["recordSpan"].raw
            key_len = struct.unpack_from(">H", raw, 0)[0]
            value_at = 2 + key_len + (key_len & 1)
            type_creator = bytes(raw[value_at + 48:value_at + 56])
            data_len = item["dataFork"]["size"] if item["dataFork"] else 0
    except StageError:
        raise
    except Exception as exc:  # a catalog the reader cannot parse is not a verified disc
        raise StageError(f"{name}: could not read the built disc back to verify it: {exc}") from exc
    problems = []
    if data_len != expected["data_len"]:
        problems.append(f"data fork {data_len} bytes, expected {expected['data_len']}")
    if (len(got_rsrc) != expected["rsrc_len"]
            or hashlib.sha256(got_rsrc).hexdigest() != expected["rsrc_sha256"]):
        problems.append(f"resource fork {len(got_rsrc)} bytes differs from the original "
                        f"{expected['rsrc_len']}")
    if type_creator != expected["type_creator"]:
        problems.append(f"type/creator {type_creator!r}, expected {expected['type_creator']!r}")
    if problems:
        raise StageError(f"{name} did not arrive intact on the disc ({'; '.join(problems)}), "
                         "so it was not staged")


def plan_volume_bytes(source: Path) -> int:
    """Size the volume from the measured payload. Never guess low; never truncate.

    Charges PER_ENTRY_OVERHEAD_BYTES for every file and directory (catalog/
    extents B-tree growth), plus a per-fork allocation-block charge for the
    data fork and, when non-empty, the resource fork of every file. That
    per-fork charge is max(PER_FORK_OVERHEAD_BYTES, the REAL HFS block size
    for a volume this size) -- computed in two passes, since the real block
    size depends on the volume's own size, which depends on this estimate
    (see _hfs_allocation_block_size()). Below ~600 MB the flat constant
    already dominates and the second pass is a no-op; above that, it is
    what stops per-fork charges from under-allocating the way the flat
    HEADROOM_BYTES alone used to for many small files.
    """
    source = Path(source)
    if not source.is_dir():
        raise StageError(f"source directory does not exist: {source}")

    # _walk_tree() (not a bare source.rglob("*")) so a symlink -- broken or
    # not -- is refused HERE, the first point in the `sheep stage` pipeline
    # that actually walks this tree for a directory/archive source, instead
    # of silently vanishing from this estimate (a broken symlink: is_dir()/
    # is_file() are both False for a target that doesn't exist) and only
    # getting caught later, if at all, by install()'s own _inventory().
    dir_count = 0
    file_forks: list[tuple[int, int]] = []  # (data_size, resource_size) per file
    for path, is_dir in _walk_tree(source):
        if is_dir:
            dir_count += 1
            continue
        file_forks.append((path.stat().st_size, _resource_fork_bytes(path)))

    def _estimate(fork_overhead: int) -> int:
        total = dir_count * PER_ENTRY_OVERHEAD_BYTES
        for data_size, rsrc_size in file_forks:
            total += PER_ENTRY_OVERHEAD_BYTES
            total += data_size + fork_overhead
            if rsrc_size:
                total += rsrc_size + fork_overhead
        total += HEADROOM_BYTES
        total = max(total, MIN_VOLUME_BYTES)
        return ((total + IMAGE_ALIGN_BYTES - 1) // IMAGE_ALIGN_BYTES) * IMAGE_ALIGN_BYTES

    first_pass = _estimate(PER_FORK_OVERHEAD_BYTES)
    bs = _hfs_allocation_block_size(first_pass)
    return _estimate(max(PER_FORK_OVERHEAD_BYTES, bs))


MAX_VOLUME_NAME_BYTES = 27  # HFS volume names are limited to 27 characters


def _validate_volume_name(name: str) -> bytes:
    """Validate the bounded MacRoman identity shared by HFS+ and its APM entry.

    NFC first: a decomposed "Café" (how macOS file names arrive) has no MacRoman encoding
    as-is, but its composed form does. build_image_from_directory stamps the same NFC form.
    """
    import unicodedata
    name = unicodedata.normalize("NFC", name)
    if ":" in name:
        raise StageError(
            f"'{name}' contains a colon, which classic Mac OS reserves as its "
            "path separator; use a different volume name")
    try:
        encoded = name.encode("mac_roman")
    except UnicodeEncodeError as exc:
        raise StageError(
            f"'{name}' contains a character classic Mac OS cannot represent "
            f"(not encodable as MacRoman): {exc}") from exc
    if not encoded:
        raise StageError(f"'{name}' has no characters left once HFS-encoded")
    if len(encoded) > MAX_VOLUME_NAME_BYTES:
        raise StageError(
            f"'{name}' is {len(encoded)} characters once HFS-encoded, longer "
            f"than the {MAX_VOLUME_NAME_BYTES} classic Mac OS volume names "
            "allow; use a shorter name")
    return encoded


def build_image_from_directory(source: Path, output: Path, *, volume_name: str,
                               renamed: list | None = None) -> Path:
    """Directory -> native non-journaled HFS+ APM data-volume image.

    HFS+ names are retained; `renamed` remains an API-compatible empty accumulator.
    """
    import unicodedata
    source, output = Path(source), Path(output)
    size = plan_volume_bytes(source)
    volume_name = unicodedata.normalize("NFC", volume_name)
    _validate_volume_name(volume_name)
    helper = Path(__file__).resolve().parents[1] / "core" / "native-hfsplus.py"
    output.parent.mkdir(parents=True, exist_ok=True)
    result = subprocess.run(
        [sys.executable, str(helper), "build", "--source", str(source),
         "--image", str(output), "--size", str(size), "--name", volume_name],
        text=True, capture_output=True)
    if result.returncode:
        raise StageError(result.stderr.strip() or "native HFS+ staging failed")

    return output


# `.sitx` (StuffIt X) is unpacked by `unar` like `.sit`; the app's drop router already sends it
# here as an archive (SDL3_STAGEABLE_EXTENSIONS in SheepStation/src/shared/sdl3-console.ts).
ARCHIVE_SUFFIXES = frozenset({".sit", ".sitx", ".hqx", ".zip", ".sea", ".bin", ".cpt"})

# Suffixes that claim to be disc images. One media.inspect() rejects is refused with its reason
# rather than wrapped as a lone file, even under --allow-file. `.smi` is absent: a self-mounting
# image is a classic application, so a direct `sheep stage --allow-file X.smi` wraps it as a
# file. The app's window drop does NOT reach that: SDL3_STAGEABLE_EXTENSIONS routes `.smi` as a
# stageable image without --allow-file, so an `.smi` media.inspect() cannot read is refused there.
DISC_IMAGE_SUFFIXES = frozenset({".img", ".dsk", ".hfv", ".image", ".iso", ".toast", ".cdr",
                                 ".dmg"})

# media.inspect() kinds that are a bare (non-APM) HFS volume needing a rewrap
# before it can be inserted: a blessed volume ("bare-hfs") and a fresh,
# never-booted bare HFS volume ("bare-hfs-data"). Everything else
# media.inspect() recognizes is already APM-wrapped and passes through as-is.
_BARE_HFS_KINDS = frozenset({"bare-hfs", "bare-hfs-data"})


def classify_input(path: Path, *, allow_file: bool = False) -> str:
    path = Path(path)
    if path.is_dir():
        return "directory"
    if not path.is_file():
        if os.path.lexists(path):
            raise StageError(
                f"{path.name} is not a regular file or folder (a pipe, socket, device or "
                "broken link cannot be staged)")
        raise StageError(f"no such file or directory: {path}")
    # A UDIF file can have a raw-looking APM prefix while its remaining sectors
    # need decoding. Always decode DMGs, even when inspect() accepts that prefix.
    if path.suffix.lower() == ".dmg":
        return "disk-image"
    try:
        info = media.inspect(path)
        media_error = None
    except media.MediaError as exc:
        info, media_error = None, exc
    if info is not None:
        return "bare-hfs" if info.kind in _BARE_HFS_KINDS else "media"
    suffix = path.suffix.lower()
    if suffix in ARCHIVE_SUFFIXES:
        return "archive"
    if suffix in DISC_IMAGE_SUFFIXES:
        # Named like a disc image but not one SheepStation can read (DiskCopy/NDIF, a damaged
        # ISO). Refuse with the reason: wrapping it as a file would put an unusable
        # `Game.img` on a disc instead of the game.
        raise StageError(
            f"unsupported input: {path.name} is not a disc image SheepStation can read "
            f"({media_error})")
    if allow_file:
        # Opt-in only (`sheep stage --allow-file`, passed by the Machine-window drop fallback
        # for a Mac with no writable volume): any other regular file becomes a disc holding
        # that one file, with its resource fork and Finder information. A lone-file link is
        # refused here, before source_key() would read its target (the directory walk's rule);
        # links to media or archives above keep their existing handling.
        if path.is_symlink():
            raise StageError(
                f"a link cannot be staged on its own; choose the file it points to: {path}")
        return "file"
    raise StageError(
        f"unsupported input: {path.name} is neither mountable media, a supported "
        f"archive ({', '.join(sorted(ARCHIVE_SUFFIXES))}), a DMG, nor a directory")


def _unpack(archive: Path, into: Path) -> Path:
    unar = _require("unar")
    result = subprocess.run([unar, "-quiet", "-output-directory", str(into), str(archive)],
                            text=True, capture_output=True)
    if result.returncode != 0:
        raise StageError(f"unar failed on {archive.name}: {result.stderr.strip()}")
    entries = [p for p in into.iterdir() if not p.name.startswith(".")]
    if not entries:
        raise StageError(f"{archive.name} unpacked to nothing")
    # unar usually creates a single wrapper directory; use it directly so the
    # guest volume does not gain a redundant nesting level.
    if len(entries) == 1 and entries[0].is_dir():
        return entries[0]
    return into


def _default_volume_name(source: Path) -> str:
    stem = Path(source).stem or "Software"
    return stem[:27]     # HFS volume names are limited to 27 characters


LONE_FILE_FALLBACK_VOLUME_NAME = "Dropped File"


def _safe_volume_name(name: str, fallback: str) -> str:
    """Make a host name a valid classic volume name instead of refusing it.

    NFC-composed (macOS hands over decomposed names, and a decomposed "Café" has no MacRoman
    encoding), control characters (< 0x20) dropped, colons (the classic path separator) turned
    into hyphens, each RUN of characters MacRoman cannot hold collapsed to one underscore, leading
    dots removed, and only then cut to the 27-byte HFS limit, so "☃☃☃☃abc" keeps "_abc". A name
    with nothing representable left becomes `fallback`. MacRoman is one byte per character, so a
    character slice is a byte slice.
    """
    import unicodedata
    out: list[str] = []
    for ch in unicodedata.normalize("NFC", name):
        if ord(ch) < 0x20:
            continue
        if ch == ":":
            ch = "-"
        try:
            ch.encode("mac_roman")
        except UnicodeEncodeError:
            if not out or out[-1] != "_":
                out.append("_")
            continue
        out.append(ch)
    cleaned = "".join(out).lstrip(".").strip()[:MAX_VOLUME_NAME_BYTES].strip()
    if not cleaned.strip("_ ."):
        return fallback
    return cleaned


def _lone_file_volume_name(source: Path) -> str:
    """Volume name for a one-file disc: the FULL file name, made representable.

    Not Path.stem: a classic name's "extension" is often part of the title ("Marathon 2.0"
    would become "Marathon 2"). The file inside the disc keeps its own name either way.
    """
    return _safe_volume_name(Path(source).name, LONE_FILE_FALLBACK_VOLUME_NAME)


def _directory_volume_name(source: Path) -> str:
    """Volume name for a folder: its stem (what the app's titleFromFileName gives), sanitised.

    The Machine-window no-Work-Disk drop no longer sends a title, so the app's volumeNameFor
    colon-to-hyphen step no longer runs for a dropped folder; doing it here keeps "Folder 1:2"
    staging as "Folder 1-2" instead of being refused for its colon.
    """
    return _safe_volume_name(Path(source).stem or "Software", "Software")


def _effective_volume_name(source: Path, volume_name: str | None, *,
                           kind: str | None = None) -> str | None:
    """The single definition of what volume name a given input resolves to.

    Both normalize() (to build the image) and source_key() (to name the
    cache entry) call this -- never their own separate copy of this
    branching -- so the two can never disagree about what an input
    resolves to. Pass `kind` when the caller already has it (normalize()
    does, from classify_input()) to skip re-classifying; source_key()
    classifies via this default.

    "media" copies bytes verbatim; normalize() never even looks at
    volume_name for that kind, so it cannot affect the output and is
    reported as None here rather than as whatever the caller happened to
    pass in.
    """
    kind = kind or classify_input(source)
    if kind == "media":
        return None
    if kind == "disk-image":
        # The decoded volume owns its name; only bare HFS uses an explicit override.
        return volume_name
    if kind == "bare-hfs":
        return volume_name or media.inspect(source).volume
    if kind == "file":
        return volume_name or _lone_file_volume_name(source)
    if kind == "directory":
        return volume_name or _directory_volume_name(source)
    return volume_name or _default_volume_name(source)  # archive


def normalize(source: Path, output: Path, *, volume_name: str | None = None,
              renamed: list | None = None, allow_file: bool = False) -> Path:
    """Build the guest-mountable image for `source` at `output`.

    `renamed` is passed straight through to build_image_from_directory (see there):
    only the directory and archive branches can rename anything, since the other two
    copy or rewrap an image whose names are already on an HFS volume. `allow_file` admits a
    lone ordinary file (see classify_input).
    """
    source, output = Path(source), Path(output)
    kind = classify_input(source, allow_file=allow_file)
    name = _effective_volume_name(source, volume_name, kind=kind)

    if kind == "media":
        output.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, output)
        return output

    if kind == "bare-hfs":
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_bytes(apm.wrap_hfs_data_only(source.read_bytes(), name=name))
        return output

    if kind == "directory":
        return build_image_from_directory(source, output, volume_name=name, renamed=renamed)

    if kind == "file":
        # One file -> a one-file folder -> the same native HFS+ builder a folder uses, so
        # the file lands at the volume root under its own name.
        expected = _lone_file_facts(source)
        with tempfile.TemporaryDirectory(prefix="newsheep-file-") as temp:
            holder = Path(temp) / "payload"
            holder.mkdir()
            _copy_file_with_forks(source, holder / source.name)
            build_image_from_directory(holder, output, volume_name=name, renamed=renamed)
        try:
            _verify_lone_file_image(output, source.name, expected)
        except Exception:
            output.unlink(missing_ok=True)
            raise
        return output

    if kind == "disk-image":
        # UDIF containers may compress or omit disk sectors. Even a readable APM
        # prefix does not make their file bytes a raw guest disk (the VPC 6.1
        # UDRO disc omits zero sectors). Decode without mounting or extracting
        # files so forks and Finder metadata survive; then require the ordinary
        # media validator. Conversion alone does not establish guest compatibility.
        with tempfile.TemporaryDirectory(prefix="newsheep-dmg-") as temp:
            converted = Path(temp) / "disc.cdr"
            result = subprocess.run(
                ["/usr/bin/hdiutil", "convert", str(source.resolve()),
                 "-format", "UDTO", "-o", str(converted)],
                stdin=subprocess.DEVNULL, text=True, capture_output=True)
            if result.returncode:
                raise StageError(
                    f"could not convert disk image {source.name}: {result.stderr.strip()}")
            try:
                converted_kind = classify_input(converted)
            except StageError as exc:
                raise StageError(
                    f"{source.name} contains no supported classic Mac media: {exc}") from exc
            if converted_kind not in {"media", "bare-hfs"}:
                raise StageError(f"{source.name} contains no supported classic Mac media")
            return normalize(converted, output, volume_name=volume_name, renamed=renamed)

    with tempfile.TemporaryDirectory(prefix="newsheep-unpack-") as temp:
        unpacked = _unpack(source, Path(temp))
        return build_image_from_directory(unpacked, output, volume_name=name, renamed=renamed)


# A hand-maintained "bump this when the output format changes" counter is a
# safety mechanism that depends on a human remembering to change it -- and
# that already failed once on this branch: it sat at 1 through two commits
# that changed the produced bytes (sector padding, root placement), and a
# whole-branch review caught it, not a bump. It also has no way to notice an
# EXTERNAL tool changing behaviour -- `brew upgrade unar` changing how an
# archive unpacks would leave every stale cached image in place with nobody
# to blame.
#
# So the cache key is no longer this number directly -- it is a hash over
# everything that actually determines what normalize() builds (this
# module's own source, the native HFS+ helper, the APM wrapper, media.py's
# input classification, and the installed unar/hdiutil versions),
# computed by _normalizer_fingerprint() below. NORMALIZER_VERSION
# survives as ONE INPUT to that hash: a manual lever to force invalidation
# for a reason the hash can't see (e.g. "we changed how we WANT the volume
# built, in a way that produces byte-identical images for existing content"
# -- rare, but the escape hatch this branch's own history shows is worth
# keeping).
NORMALIZER_VERSION = 3
_HASH_CHUNK = 1024 * 1024


def _tool_version(*argv: str) -> str:
    """Run a version-reporting command and return a deterministic string
    describing its result -- never raises, so a missing or broken tool folds
    into the fingerprint as a VISIBLY different value instead of silently
    hashing as empty/absent (which would look identical to "tool present,
    happened to produce no output" and defeat the whole point)."""
    exe = _resolve_tool(argv[0]) if argv else None
    if exe is None:
        return f"{argv[0]}:MISSING"
    try:
        result = subprocess.run([exe, *argv[1:]], text=True, capture_output=True, timeout=5)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return f"{argv[0]}:ERROR:{exc}"
    return f"{argv[0]}:{(result.stdout + result.stderr).strip()}"


def _normalizer_source_paths() -> tuple[Path, ...]:
    """Every local source file whose bytes can change what normalize()
    builds: this module, the native HFS+ helper it loads via _installer(), the
    APM wrapper the built image is stamped with, and media.py -- whose
    inspect() decides which normalize() branch runs (media / bare-hfs /
    directory / archive) and therefore what actually gets built, just as
    surely as the branches themselves. A separate function (not inlined
    into _normalizer_fingerprint()) so tests can monkeypatch it."""
    here = Path(__file__).resolve()
    return (
        here,
        here.parent.parent / "core" / "native-hfsplus.py",
        Path(apm.__file__).resolve(),
        Path(media.__file__).resolve(),
    )


@functools.lru_cache(maxsize=1)
def _normalizer_fingerprint() -> str:
    """A cache-key ingredient covering everything that determines the bytes
    normalize() produces: _normalizer_source_paths()'s own source (hashed,
    not parsed -- simple and honest beats trying to judge which edits are
    "semantic"), NORMALIZER_VERSION (the manual escape hatch), and the
    installed unar/native disk-image tool versions.

    @functools.lru_cache makes this run ONCE PER PROCESS: reading four
    small local files and querying `unar` / `hdiutil` is a few milliseconds,
    fine to pay once, not fine to pay on
    every stage() call in a batch import."""
    digest = hashlib.sha256()
    digest.update(f"manual={NORMALIZER_VERSION}\0".encode("ascii"))
    for path in _normalizer_source_paths():
        digest.update(path.read_bytes())
        digest.update(b"\0")
    digest.update(_tool_version("unar", "--version").encode("utf-8"))
    digest.update(b"\0")
    digest.update(_tool_version("hdiutil", "help").encode("utf-8"))
    digest.update(b"\0")
    return digest.hexdigest()


def _hash_file(digest, path: Path) -> None:
    with Path(path).open("rb") as fp:
        while True:
            chunk = fp.read(_HASH_CHUNK)
            if not chunk:
                break
            digest.update(chunk)


def _hash_resource_fork(digest, path: Path) -> None:
    # Resource forks are part of the payload build_image_from_directory carries
    # onto the volume (see _resource_fork_bytes); two directories differing
    # only in a file's resource fork must not collide on the same cache key.
    try:
        with open(f"{path}/..namedfork/rsrc", "rb") as fp:
            while True:
                chunk = fp.read(_HASH_CHUNK)
                if not chunk:
                    break
                digest.update(chunk)
    except OSError:
        pass


def source_key(source: Path, *, volume_name: str | None = None,
               allow_file: bool = False) -> str:
    """Identify a source by its bytes plus the volume name that will be
    stamped on the built image, not by path -- the same title staged from
    two paths, with the same effective name, must hit the same cache entry;
    a different effective name must not.

    For a directory source, hashes every input the native HFS+ copy bakes
    into the volume: relative path, data-fork bytes, resource-fork bytes,
    FinderInfo (type/creator/flags -- what makes an APPL an APPL), and
    per-file mtime. Empty subdirectories are hashed too because they produce
    real catalog entries even with no files inside.

    Walks via the same strict walker plan_volume_bytes() uses (not a bare
    source.rglob("*")) --
    so a symlink is refused HERE, before this function reads and hashes
    (then discards) a valid one's target bytes, and a broken symlink is
    refused with a clear diagnosis instead of silently vanishing from the
    walk (is_dir()/is_file() are both False for a target that doesn't
    exist, so a bare rglob() walk would neither hash nor reject it)."""
    source = Path(source)
    digest = hashlib.sha256()
    digest.update(f"fingerprint={_normalizer_fingerprint()}\0".encode("ascii"))
    kind = classify_input(source, allow_file=allow_file)
    # The suffix selects DMG decoding even for a raw-looking prefix. Identical
    # container bytes passed through as .img must not satisfy a .dmg decode hit.
    digest.update(f"kind={kind}\0".encode("ascii"))
    effective_name = _effective_volume_name(source, volume_name, kind=kind)
    digest.update(f"name={effective_name!r}\0".encode("utf-8"))
    if source.is_dir():
        # xattr -px is the macOS-supported path here; os.getxattr is Linux-only
        # in the Python shipped on the supported hosts.
        for path, is_dir in _walk_tree(source):
            relative = str(path.relative_to(source)).encode("utf-8")
            if is_dir:
                digest.update(b"dir\0")
                digest.update(relative)
                digest.update(b"\0")
            else:
                digest.update(b"file\0")
                digest.update(relative)
                digest.update(b"\0")
                _hash_file(digest, path)
                digest.update(b"\0rsrc\0")
                _hash_resource_fork(digest, path)
                digest.update(b"\0finfo\0")
                digest.update(_finder_info(path))
                digest.update(b"\0mtime\0")
                digest.update(struct.pack(">q", int(path.stat().st_mtime)))
    elif kind == "file":
        # Everything the one-file volume bakes in, as for a directory member: the name it
        # lands under, both forks and FinderInfo. Hashing the data fork alone would hand
        # back a stale disc after a type/creator or resource-only edit.
        digest.update(b"file\0")
        digest.update(source.name.encode("utf-8"))
        digest.update(b"\0")
        _hash_file(digest, source)
        digest.update(b"\0rsrc\0")
        _hash_resource_fork(digest, source)
        digest.update(b"\0finfo\0")
        digest.update(_finder_info(source))
        digest.update(b"\0mtime\0")
        digest.update(struct.pack(">q", int(source.stat().st_mtime)))
    elif source.is_file():
        _hash_file(digest, source)
    else:
        raise StageError(f"no such file or directory: {source}")
    return digest.hexdigest()


def _renames_sidecar(cache_dir: Path, key: str) -> Path:
    return cache_dir / f"{key}.renames.json"


def _read_renames(path: Path) -> list:
    """What a previous build of this exact image renamed, or nothing.

    A missing or unreadable sidecar reports NO renames rather than raising: the
    sidecar is a report, and a cache entry built before it existed (or one whose
    sidecar a user deleted) must still be usable media. The cost of being wrong is
    a report that under-states, never a copy that fails.
    """
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []
    return value if isinstance(value, list) else []


def stage(source: Path, *, cache_dir: Path,
          volume_name: str | None = None,
          renamed: list | None = None, progress=None,
          allow_file: bool = False) -> tuple[Path, bool]:
    """Normalize `source` into `cache_dir`, reusing a previous build when the
    source bytes and normalizer version are unchanged.

    `renamed`, when a list is passed, is extended with what had to be shortened to
    fit HFS's names -- ON A CACHE HIT TOO. A hit does no work, so it cannot observe
    a rename; it reads one back from a sidecar written beside the image at build
    time. Without that, the SECOND time a user got the same title the app would
    stop telling them their files are under different names, which is exactly when
    they are most likely to go looking for one.
    """
    source, cache_dir = Path(source), Path(cache_dir)
    key = source_key(source, volume_name=volume_name, allow_file=allow_file)
    cache_dir.mkdir(parents=True, exist_ok=True)
    cached = cache_dir / f"{key}.img"
    # Unique partials prevent cross-deletion, but without ownership both cold
    # callers still build the same native image. Lock the content key and
    # RECHECK inside: one process builds, every waiter consumes that completed
    # atomic result. Different keys remain free to reach the lower native-HFS
    # device lock independently.
    lock_path = cache_dir / f".{key}.lock"
    with lock_path.open("a+b") as lock_file:
        fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX)
        try:
            if cached.is_file():
                if progress:
                    progress("cache-hit")
                if renamed is not None:
                    renamed.extend(_read_renames(_renames_sidecar(cache_dir, key)))
                return cached, True

            # Build to a temporary name in the same directory, then rename, so an
            # interrupted build never leaves a half-written image looking like a hit.
            fd, partial_name = tempfile.mkstemp(
                prefix=f".{key}.", suffix=".partial", dir=cache_dir)
            os.close(fd)
            partial = Path(partial_name)
            changes: list = []
            try:
                if progress:
                    progress("prepare")
                normalize(source, partial, volume_name=volume_name, renamed=changes,
                          allow_file=allow_file)
                if _native_mount_receipt_exists(partial):
                    raise StageError(
                        "native HFS+ mount recovery state remains; preserving "
                        f"the private image for recovery: {partial}")
                if progress:
                    progress("finalize")
                # Sidecar BEFORE the image is renamed into place: the image existing is what
                # makes the next call a cache hit, so it must never become one while its
                # report is still missing.
                _renames_sidecar(cache_dir, key).write_text(
                    json.dumps(changes), encoding="utf-8")
                os.replace(partial, cached)
            finally:
                # native-hfsplus keeps its receipt and backing image when it
                # cannot establish exact detach ownership. Preserve that pair
                # even if the helper terminated before reporting its failure.
                # A partial is never a cache hit.
                if partial.exists() and not _native_mount_receipt_exists(partial):
                    partial.unlink()
            if renamed is not None:
                renamed.extend(changes)
            return cached, False
        finally:
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)
