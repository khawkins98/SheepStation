"""Generate private Finder icon resources from verified offline app packages."""

import binascii
import gzip
import hashlib
import os
from pathlib import Path
import re
import struct
import tarfile

from .resources import bundle, extend

# The names and package locations are host policy. Neither .desktop Exec
# strings nor paths from the Mac are interpreted here. Firefox's hicolor
# entries are symlinks, so select its regular files directly.
APPS = {
    b"UcWb": (
        "Firefox",
        "firefox",
        {
            n: f"usr/lib/firefox/browser/chrome/icons/default/default{n}.png"
            for n in (16, 32)
        },
    ),
    b"UcCa": (
        "Calculator",
        "galculator",
        {
            48: "usr/share/icons/hicolor/48x48/apps/galculator.png",
        },
    ),
    b"UcMp": (
        "Mousepad",
        "mousepad",
        {
            n: f"usr/share/icons/hicolor/{n}x{n}/apps/org.xfce.mousepad.png"
            for n in (16, 32)
        },
    ),
}
MIB = 1 << 20


class _Bounded:
    """Limit total expansion, including tar headers and unrelated members."""

    def __init__(self, stream, limit):
        self.stream = stream
        self.left = limit

    def read(self, size):
        data = self.stream.read(min(size, self.left + 1))
        self.left -= len(data)
        if self.left < 0:
            raise ValueError("oversized Alpine payload")
        return data


def package_pngs(repo, digest, package, paths):
    pattern = re.compile(
        r"community/aarch64/"
        + re.escape(package)
        + r"-[0-9][A-Za-z0-9+._~-]{1,140}\.apk"
    )
    sizes = {path: size for size, path in paths.items()}
    pngs = {}
    with Path(repo).open("rb") as stream:
        if (
            os.fstat(stream.fileno()).st_size > 448 * MIB
            or hashlib.file_digest(stream, "sha256").hexdigest() != digest
        ):
            raise ValueError("unapproved Alpine archive")
        stream.seek(0)
        with tarfile.open(fileobj=stream, mode="r:") as outer:
            matches = [m for m in outer if pattern.fullmatch(m.name)]
            if (
                len(matches) != 1
                or not matches[0].isreg()
                or not 0 < matches[0].size <= 256 * MIB
            ):
                raise ValueError("expected one approved app package")
            # APK v2 stores concatenated gzip/tar streams. Read regular files
            # in memory only. Never unpack a path or follow an archive link.
            with outer.extractfile(matches[0]) as apk, gzip.GzipFile(fileobj=apk) as gz:
                with tarfile.open(
                    fileobj=_Bounded(gz, 512 * MIB), mode="r|", ignore_zeros=True
                ) as files:
                    for m in files:
                        if m.name not in sizes:
                            continue
                        n = sizes[m.name]
                        if n in pngs or not m.isreg() or not 0 < m.size <= 65536:
                            raise ValueError("unexpected icon member")
                        with files.extractfile(m) as src:
                            pngs[n] = src.read()
    if pngs.keys() != paths.keys():
        raise ValueError("incomplete icon set")
    return pngs


def padded(n):
    return (n + 127) & ~127


# Paired with readProfile in mac/calc.c. Never derive a slot or creator
# from a package label, filename or Mac-supplied launch request.
PROFILES = {
    "W": b"UcWb", "C": b"UcCa",
    "M": b"UcMp", "A": b"UcAw", "G": b"UcGn", "R": b"UcRi",
    "L": b"UcWr", "P": b"Uc20",
}


def _valid_uprf_caps(caps: int) -> bool:
    if not isinstance(caps, int) or isinstance(caps, bool) or not 0 <= caps <= 0x3F:
        return False
    roles = sum(bool(caps & bit) for bit in (0x01, 0x08, 0x10, 0x20))
    if roles > 1:
        return False
    if (caps & (0x01 | 0x08)) and (caps & (0x02 | 0x04)):
        return False
    if (caps & 0x04) and not (caps & 0x02):
        return False
    if (caps & 0x20) and (caps & 0x04):
        return False
    return True


def encode_uprf_v2(app_id, title, caps=0):
    """Encode an 'UPrf' v2 resource record for generic UnclassicApp.bin.

    Byte 0: b'2' (0x32)
    Byte 1: caps bitmask (0x01 browser, 0x02 document, 0x04 volume share,
            0x08 calc, 0x10 viewer, 0x20 game; 0..0x3F)
    Byte 2: app_id_len (1..64)
    Bytes 3..3+app_id_len-1: ASCII app_id
    Byte 3+app_id_len: title_len (1..31)
    Next title_len bytes: ASCII title
    """
    app_bytes = app_id.encode("ascii")
    title_bytes = title.encode("ascii")
    if not 1 <= len(app_bytes) <= 64 or not re.fullmatch(
        rb"[a-z0-9][a-z0-9._-]{0,63}", app_bytes
    ):
        raise ValueError("invalid app_id for UPrf v2")
    if not 1 <= len(title_bytes) <= 31:
        raise ValueError("invalid title for UPrf v2")
    if not _valid_uprf_caps(caps):
        raise ValueError("invalid caps for UPrf v2")
    return (
        b"2"
        + bytes([caps, len(app_bytes)])
        + app_bytes
        + bytes([len(title_bytes)])
        + title_bytes
    )


def macbinary(data, name, pngs, *, slot=None, extra=None, uprf=None, creator=None):
    header = bytearray(data[:128])
    if (
        len(header) != 128
        or header[0]
        or not 1 <= header[1] <= 63
        or header[65:69] != b"APPL"
        or header[120:122] != bytes(2)
        or binascii.crc_hqx(header[:124], 0) != int.from_bytes(header[124:126], "big")
    ):
        raise ValueError("expected Retro68 application")
    size, length = struct.unpack_from(">II", header, 83)
    start = 128 + padded(size)
    if size == 0 or len(data) != start + padded(length):
        raise ValueError("unexpected MacBinary fork lengths")
    if slot is not None and uprf is not None:
        raise ValueError("cannot combine slot UPrf v1 with UPrf v2")
    if slot is not None:
        if header[69:73] != b"UcAp" or slot not in PROFILES or creator is not None:
            raise ValueError("unexpected managed template or slot")
        header[69:73] = PROFILES[slot]
    elif uprf is not None:
        if header[69:73] != b"UcAp" or not uprf.startswith(b"2"):
            raise ValueError("UPrf v2 requires UnclassicApp template")
        if creator is not None:
            if not isinstance(creator, (bytes, bytearray)) or len(creator) != 4:
                raise ValueError("unexpected creator code")
            header[69:73] = creator
    additions = bundle(bytes(header[69:73]), name, pngs)
    if slot is not None:
        additions[b"UPrf"] = [(128, b"1" + slot.encode("ascii") + PROFILES[slot])]
    elif uprf is not None:
        additions[b"UPrf"] = [(128, bytes(uprf))]
    if extra:
        if header[69:73] != b"UcSc" or slot is not None or uprf is not None:
            raise ValueError("unexpected catalogue resources")
        for kind, entries in extra.items():
            additions.setdefault(kind, []).extend(entries)
    fork = extend(data[start : start + length], additions)
    header[1:65] = struct.pack(">64p", name.encode("ascii"))
    # Request bundle registration and custom icon lookup on a fresh Gallery.
    # Clearing kHasBeenInited lets Finder choose the initial placement.
    header[73] = (header[73] & ~0x01) | 0x24
    struct.pack_into(">I", header, 87, len(fork))
    struct.pack_into(">H", header, 124, binascii.crc_hqx(header[:124], 0))
    return bytes(header) + data[128:start] + fork.ljust(padded(len(fork)), b"\0")


def decorate_v2(
    work,
    app,
    repo,
    digest,
    *,
    app_id,
    title,
    package,
    icon_paths,
    caps=0,
    creator=None,
    app_digest=None,
    pngs=None,
):
    """Build a MacBinary shortcut with 'UPrf' v2 from UnclassicApp.bin."""
    with Path(app).open("rb") as src:
        data = src.read(4 * MIB + 1)
    if len(data) > 4 * MIB or data[69:73] != b"UcAp":
        raise ValueError("expected UnclassicApp template")
    if app_digest is not None and hashlib.sha256(data).hexdigest() != app_digest:
        raise ValueError("unexpected UnclassicApp template digest")
    uprf = encode_uprf_v2(app_id, title, caps)
    if pngs is None:
        pngs = package_pngs(repo, digest, package, icon_paths)
    result = macbinary(data, title, pngs, uprf=uprf, creator=creator)
    target = Path(work) / (title + ".bin")
    with target.open("xb") as out:
        out.write(result)
    return target


def decorate(work, app, repo, digest, *, creator=None, app_digest=None, slot=None):
    """Return a new MacBinary Path in a fresh private work directory.

    Supply the staging digest from the verified repository. Pass the
    expected creator and app_digest for an independent per-slot check
    against the exact template bytes, or prevalidate trusted templates
    before calling. No host files are replaced and no images are cached.
    """
    with Path(app).open("rb") as src:
        data = src.read(4 * MIB + 1)
    source = data[69:73]
    if slot is not None:
        if (
            slot not in PROFILES
            or source != b"UcAp"
            or creator is not None
            or not app_digest
        ):
            raise ValueError("expected pinned managed application")
        target_creator = PROFILES[slot]
    else:
        target_creator = source
    if len(data) > 4 * MIB or target_creator not in APPS:
        raise ValueError("unrecognized Gallery application")
    if creator is not None and data[69:73] != creator:
        raise ValueError("unexpected Gallery creator")
    if app_digest is not None and hashlib.sha256(data).hexdigest() != app_digest:
        raise ValueError("unexpected Gallery template digest")
    name, package, paths = APPS[target_creator]
    pngs = package_pngs(repo, digest, package, paths)
    result = macbinary(data, name, pngs, slot=slot)
    target = Path(work) / (name + ".bin")
    with target.open("xb") as out:
        out.write(result)
    return target
