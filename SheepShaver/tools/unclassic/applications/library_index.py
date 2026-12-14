"""Generate read-only Classic catalogue metadata from an approved Alpine snapshot.

The SHA-256 binds this view to the archive verified during staging. This
reader neither verifies signatures itself nor resolves dependencies. No
record is an executable, pathname, install request or approval.
"""

from dataclasses import dataclass
import gzip
import hashlib
import io
import os
from pathlib import Path
import re
import struct
import tarfile
import zlib

from mousepad.profiles import ALL_MANAGED, MANIFEST

MIB = 1 << 20
MAX_ROWS = 60_000
MAX_RESOURCE = 6 * MIB
INDEXES = ("main/aarch64/APKINDEX.tar.gz", "community/aarch64/APKINDEX.tar.gz")

# The APK index describes packages, not launchable desktop entries. These
# hand-picked Browse candidates are independent of availability and trust.
CATEGORIES = (
    "Packages",
    "Office",
    "Internet",
    "Graphics",
    "Multimedia",
    "Development",
    "Utilities",
    "Games",
)
_DESKTOP = (
    "",
    """abiword arianna atril calligra evince ghostwriter gnome-calendar
    gnome-contacts gnote gnucash gnumeric libreoffice libreoffice-base
    libreoffice-calc libreoffice-draw libreoffice-impress libreoffice-math
    libreoffice-writer lyx marknote okular osmo papers pdf4qt rnote scribus
    sioyek tellico xournalpp xpdf zathura zotero""",
    """akregator angelfish badwolf chromium claws-mail dino epiphany evolution
    falkon filezilla firefox firefox-esr fractal fragments geary gnome-connections
    ktorrent liferea luakit mumble neochat netsurf newsflash nextcloud-client
    nheko pidgin qbittorrent quassel-client remmina telegram-desktop thunderbird
    transmission-gtk""",
    """darktable digikam drawpile-client eog eom fontforge-gui freecad gcolor3
    geeqie gimp gpick gpicview gthumb gwenview inkscape kphotoalbum krita
    leocad loupe nomacs qgis qimgv rawtherapee ristretto shotwell simple-scan
    skanlite solvespace tuxpaint""",
    """amberol audacious audacity brasero celluloid clapper deadbeef easytag
    elisa ffplay g4music gnome-podcasts gnome-shortwave haruna hydrogen juk
    k3b kdenlive krecorder kwave lmms mkvtoolnix-gui musescore obs-studio
    parole rhythmbox shotcut strawberry subtitlecomposer totem vlc""",
    """bluefish cppcheck-gui devhelp emacs-pgtk geany ghex gitg glade
    gnome-builder gvim kate kcachegrind kdevelop lokalize okteta poedit
    renderdoc sqlitebrowser sysprof umbrello zeal""",
    """ark baobab caja dolphin engrampa file-roller filelight galculator gedit
    gnome-calculator gnome-clocks gnome-font-viewer gnome-maps gnome-system-monitor
    gnome-text-editor gucharmap kcalc krename krusader kwrite mate-calc mousepad
    nautilus nemo pcmanfm pluma thunar xarchiver xpad""",
    """aisleriot blinken bovo enigma freeciv-client-gtk3 gnome-2048 gnome-chess
    gnome-mines gnome-sudoku gnome-taquin granatier hyperrogue kpat ksirk
    lightsoff luanti openttd scummvm supertux supertuxkart wesnoth widelands""",
)
CATEGORY = {
    name: index for index, names in enumerate(_DESKTOP) for name in names.split()
}
# Exact package identities only. The client must still validate each
# action against the actual host-approved inventory before using it.
FEATURED = {"firefox": 1, "galculator": 2}
OPTIONAL = {name: profile.action for name, profile in MANIFEST.items()}
OPTIONAL["libreoffice-writer"] = 7  # Workspace-only in EXPANDED (not an isolated MANIFEST trial).


@dataclass(frozen=True)
class Package:
    name: str
    version: str
    description: str
    category: int
    repo: int


def _indexes(repo, digest):
    found = {}
    with Path(repo).open("rb") as source:
        size = os.fstat(source.fileno()).st_size
        if (
            size > 300 * MIB
            or hashlib.file_digest(source, "sha256").hexdigest() != digest
        ):
            raise ValueError("unapproved Alpine archive")
        source.seek(0)
        # The staging helper writes a flat USTAR archive. Skip the APK
        # bodies and never resolve links, PAX overrides or GNU extensions.
        for _ in range(260):
            block = source.read(512)
            if block == bytes(512):
                break
            info = tarfile.TarInfo.frombuf(block, "ascii", "strict")
            if info.type not in (tarfile.REGTYPE, tarfile.AREGTYPE) or info.size <= 0:
                raise ValueError("unexpected archive member")
            next_header = source.tell() + ((info.size + 511) // 512) * 512
            if next_header > size:
                raise ValueError("truncated archive member")
            if info.name in INDEXES:
                if info.name in found or info.size > 8 * MIB:
                    raise ValueError("duplicate or oversized index")
                found[info.name] = source.read(info.size)
            source.seek(next_header)
        else:
            raise ValueError("too many archive members")
    if len(found) != len(INDEXES):
        raise ValueError("incomplete Alpine indexes")
    return found


def _read_index(compressed):
    # Signed APKINDEX v2 uses concatenated gzip streams. Bound expansion
    # across all streams, including their tar headers and signatures.
    with gzip.GzipFile(fileobj=io.BytesIO(compressed)) as gz:
        expanded = gz.read(32 * MIB + 1)
    if len(expanded) > 32 * MIB:
        raise ValueError("oversized Alpine index")
    data = None
    with tarfile.open(fileobj=io.BytesIO(expanded), mode="r:") as archive:
        for i, member in enumerate(archive):
            if (
                i >= 8
                or member.type not in (tarfile.REGTYPE, tarfile.AREGTYPE)
                or member.sparse is not None
            ):
                raise ValueError("unexpected Alpine index member")
            if member.name == "APKINDEX":
                if data is not None or not 0 < member.size <= len(expanded):
                    raise ValueError("duplicate or invalid APKINDEX")
                with archive.extractfile(member) as f:
                    data = f.read()
    if not data:
        raise ValueError("missing APKINDEX")
    return data


def _packages(data, repo):
    start = 0
    while start < len(data):
        end = data.find(b"\n\n", start)
        if end == -1:
            end = len(data)
        # Dependency lines can exceed 80 KiB on a real index. Keep only
        # the display fields, ignoring dependencies and package scripts.
        if end - start > 256 * 1024:
            raise ValueError("oversized package record")
        fields = {}
        for line in data[start:end].split(b"\n"):
            if line[:2] in (b"P:", b"V:", b"T:", b"A:"):
                if line[:2] in fields:
                    raise ValueError("duplicate package field")
                fields[line[:2]] = line[2:]
        start = end + 2
        name = fields.get(b"P:", b"")
        version = fields.get(b"V:", b"")
        if (
            not re.fullmatch(rb"[A-Za-z0-9][A-Za-z0-9+._-]{0,126}", name)
            or not re.fullmatch(rb"[0-9][A-Za-z0-9+._~-]{0,62}", version)
            or fields.get(b"A:") not in (b"aarch64", b"noarch")
        ):
            raise ValueError("invalid package identity")
        text = fields.get(b"T:", b"").decode("utf-8", "replace")
        description = re.sub(r"[^ -~]", "?", text[:160])
        key = name.decode("ascii")
        yield Package(
            key, version.decode("ascii"), description, CATEGORY.get(key, 0), repo
        )


def packages(repo: Path, digest: str) -> list[Package]:
    """Prefer main, then the first listed version within each repository.

    This deterministic display rule makes no claim about apk's solver.
    """
    distinct = {}
    try:
        indexes = _indexes(repo, digest)
        for i, key in enumerate(INDEXES):
            for package in _packages(_read_index(indexes[key]), i):
                distinct.setdefault(package.name, package)
                if len(distinct) > MAX_ROWS:
                    raise ValueError("too many packages")
    except (tarfile.TarError, gzip.BadGzipFile, EOFError, zlib.error) as error:
        raise ValueError("invalid Alpine catalogue archive") from error
    if not distinct:
        raise ValueError("empty catalogue")
    return [distinct[key] for key in sorted(distinct)]


def resources(repo: Path, digest: str, available: frozenset[str]):
    """Encode the UCL1 display rows for Software Center's ULib resource."""
    rows = packages(repo, digest)
    payload = bytearray(struct.pack(">4sI", b"UCL1", len(rows)))
    for row in rows:
        action = FEATURED.get(row.name, 0)
        if row.name in available and row.name in ALL_MANAGED:
            action = ALL_MANAGED[row.name].action
        fields = [s.encode("ascii") for s in (row.name, row.version, row.description)]
        payload.extend((*(len(x) for x in fields), row.category, row.repo, action))
        payload.extend(b"".join(fields))
        if len(payload) > MAX_RESOURCE:
            raise ValueError("catalogue exceeds Classic resource budget")
    return {b"ULib": [(128, bytes(payload))]}
