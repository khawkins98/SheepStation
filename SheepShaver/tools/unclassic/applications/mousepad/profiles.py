"""Reviewed single-process applications. No desktop entry is executable policy."""

from dataclasses import dataclass
import hashlib
import json
import re
from types import MappingProxyType


@dataclass(frozen=True)
class Profile:
    action: int
    label: str
    executable: str
    dependencies: tuple[str, ...] = ()
    # Compare these opaque fields, never parse them into a launch command.
    desktop_args: str = "%U"
    alternate_name: str | None = None
    provider: str | None = None


# UCL1 action numbers are persistent identities shared with Classic code.
# IDs 1 and 2 are featured. Trial request bytes A..E derive from 3..7.
# F and G already mean cancel/status. Action 8 is workspace-only.
MANIFEST = MappingProxyType(
    {
        "mousepad": Profile(3, "Mousepad", "/usr/bin/mousepad"),
        "abiword": Profile(4, "AbiWord", "/usr/bin/abiword"),
        # Pin the symlink target for the worker's /proc/PID/exe comparison.
        "gnumeric": Profile(
            5,
            "Gnumeric",
            "/usr/bin/gnumeric-1.12.60",
            desktop_args="--name org.gnumeric.gnumeric %U",
        ),
        # Without the thumbnail service the first image triggers a modal warning.
        "ristretto": Profile(
            6,
            "Ristretto",
            "/usr/bin/ristretto",
            dependencies=("tumbler",),
            alternate_name="Ristretto Image Viewer",
        ),
    }
)

# Optional expanded workspace applications. Kept separate from MANIFEST so
# standard 4-document workspaces and prepared layers stay unchanged.
EXPANDED = MappingProxyType(
    {
        "libreoffice-writer": Profile(
            7,
            "Writer",
            "/usr/lib/libreoffice/program/soffice.bin",
            dependencies=("libreoffice-gtk",),
            provider="libreoffice-common",
        ),
        "gnome-2048": Profile(8, "2048", "/usr/bin/gnome-2048"),
    }
)

ALL_MANAGED = MappingProxyType({**MANIFEST, **EXPANDED})


def _validate_group(group, allowed_actions, path_pattern):
    actions = set()
    for package, profile in group.items():
        if profile.action not in allowed_actions or profile.action in actions:
            raise ValueError("reserved or duplicate trial action")
        actions.add(profile.action)
        # These tokens are used in a fixed Alpine install command and Go
        # source generation. Reject typos that would introduce syntax.
        for key in (package, *profile.dependencies, *((profile.provider,) if profile.provider else ())):
            if not re.fullmatch("[a-z][a-z0-9-]{0,30}", key):
                raise ValueError("unexpected package key")
        if not re.fullmatch(path_pattern, profile.executable):
            raise ValueError("unexpected program path")
        if not re.fullmatch("[A-Za-z0-9][A-Za-z0-9 -]{0,26}", profile.label):
            raise ValueError("unexpected Finder label")
    return actions


def _validate():
    base = _validate_group(MANIFEST, range(3, 7), r"/usr/bin/[a-z][a-z0-9.-]{0,62}")
    extra = _validate_group(
        EXPANDED,
        range(7, 9),
        r"/usr/(?:bin|lib/libreoffice/program)/[a-z][a-z0-9.-]{0,62}",
    )
    if base & extra:
        raise ValueError("overlapping action IDs")


_validate()
PROFILES = {name: profile.label for name, profile in MANIFEST.items()}
EXPANDED_PROFILES = {name: profile.label for name, profile in EXPANDED.items()}


# Only the standalone host launcher can request these disposable trials.
# They have no action ID, managed channel, volume grant or queued identity.
@dataclass(frozen=True)
class Experiment:
    label: str
    executable: str
    dependencies: tuple[str, ...] = ()


EXPERIMENTS = MappingProxyType({
    "kcalc": Experiment("KCalc", "/usr/bin/kcalc"),
    "gnome-2048": Experiment("2048", "/usr/bin/gnome-2048"),
    "libreoffice-writer": Experiment(
        "Writer", "/usr/lib/libreoffice/program/soffice.bin", ("libreoffice-gtk",)
    ),
})


def executable(package):
    if package not in MANIFEST:
        raise ValueError("unapproved desktop application")
    return MANIFEST[package].executable


def managed_executable(package):
    if package not in ALL_MANAGED:
        raise ValueError("unapproved desktop application")
    return ALL_MANAGED[package].executable


# 'UPrf' v2 capability flags (shared with Classic client & profile.h).
CAP_BROWSER = 1 << 0
CAP_DOCUMENT = 1 << 1
CAP_VOLUMES = 1 << 2
CAP_CALC = 1 << 3
CAP_VIEWER = 1 << 4
CAP_GAME = 1 << 5
CAP_MASK = 0x3F


@dataclass(frozen=True)
class MuxApp:
    app_id: str
    title: str
    package: str
    executable: str
    args: tuple[str, ...] = ()
    caps: int = 0
    icon_paths: MappingProxyType[int, str] = MappingProxyType({})
    dependencies: tuple[str, ...] = ()
    creator: bytes | None = None
    provider: str | None = None


def _mux_entry(
    app_id: str,
    title: str,
    package: str,
    executable: str,
    *,
    args: tuple[str, ...] = (),
    caps: int = 0,
    icon_paths: dict[int, str] | None = None,
    dependencies: tuple[str, ...] = (),
    creator: bytes | None = None,
    provider: str | None = None,
) -> MuxApp:
    return MuxApp(
        app_id=app_id,
        title=title,
        package=package,
        executable=executable,
        args=args,
        caps=caps,
        icon_paths=MappingProxyType(dict(icon_paths or {})),
        dependencies=dependencies,
        creator=creator,
        provider=provider,
    )


WAYVNC_DEFAULT_APPS = ("firefox", "geany")


# Host-approved Milestone 1+ application manifest for framed virtio-serial
# `uc.mux` + wayvnc. Adding a new unmodified ARM64 app requires only one entry
# here (no new Classic binary or FE67 slot constant).
MUX_MANIFEST = MappingProxyType(
    {
        "firefox": _mux_entry(
            "firefox",
            "Firefox",
            "firefox",
            "/usr/lib/firefox/firefox",
            args=("-no-remote", "-profile", "{HOME}/profile", "file:///tmp/www/index.html"),
            caps=CAP_BROWSER,
            icon_paths={
                16: "usr/lib/firefox/browser/chrome/icons/default/default16.png",
                32: "usr/lib/firefox/browser/chrome/icons/default/default32.png",
            },
            creator=b"UcWb",
        ),
        "geany": _mux_entry(
            "geany",
            "Geany",
            "geany",
            "/usr/bin/geany",
            args=("--new-instance",),
            caps=CAP_DOCUMENT,
            icon_paths={
                16: "usr/share/icons/hicolor/16x16/apps/geany.png",
                32: "usr/share/icons/hicolor/32x32/apps/geany.png",
            },
            creator=b"UcGy",
        ),
        "galculator": _mux_entry(
            "galculator",
            "Calculator",
            "galculator",
            "/usr/bin/galculator",
            caps=CAP_CALC,
            icon_paths={48: "usr/share/icons/hicolor/48x48/apps/galculator.png"},
            creator=b"UcCa",
        ),
        "mousepad": _mux_entry(
            "mousepad",
            "Mousepad",
            "mousepad",
            "/usr/bin/mousepad",
            caps=CAP_DOCUMENT,
            icon_paths={
                16: "usr/share/icons/hicolor/16x16/apps/org.xfce.mousepad.png",
                32: "usr/share/icons/hicolor/32x32/apps/org.xfce.mousepad.png",
            },
            creator=b"UcMp",
        ),
        "abiword": _mux_entry(
            "abiword",
            "AbiWord",
            "abiword",
            "/usr/bin/abiword",
            caps=CAP_DOCUMENT,
            creator=b"UcAw",
        ),
        "gnumeric": _mux_entry(
            "gnumeric",
            "Gnumeric",
            "gnumeric",
            "/usr/bin/gnumeric-1.12.60",
            caps=CAP_DOCUMENT,
            creator=b"UcGn",
        ),
        "ristretto": _mux_entry(
            "ristretto",
            "Ristretto",
            "ristretto",
            "/usr/bin/ristretto",
            caps=CAP_DOCUMENT | CAP_VIEWER,
            dependencies=("tumbler",),
            creator=b"UcRi",
        ),
        "libreoffice-writer": _mux_entry(
            "libreoffice-writer",
            "Writer",
            "libreoffice-writer",
            "/usr/lib/libreoffice/program/soffice.bin",
            caps=CAP_DOCUMENT,
            dependencies=("libreoffice-gtk",),
            creator=b"UcWr",
            provider="libreoffice-common",
        ),
        "gnome-2048": _mux_entry(
            "gnome-2048",
            "2048",
            "gnome-2048",
            "/usr/bin/gnome-2048",
            caps=CAP_DOCUMENT | CAP_GAME,
            creator=b"Uc20",
        ),
    }
)


def _validate_mux_manifest():
    creators = set()
    pkg_re = r"[a-z][a-z0-9._-]{0,63}"
    for app_id, spec in MUX_MANIFEST.items():
        if spec.app_id != app_id:
            raise ValueError("mismatched manifest key")
        if not re.fullmatch(r"[a-z0-9][a-z0-9._-]{0,63}", app_id):
            raise ValueError("invalid manifest app_id")
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9 .-]{0,30}", spec.title):
            raise ValueError("invalid manifest title")
        if not re.fullmatch(r"/usr/(?:bin|lib/[A-Za-z0-9._-]+(?:/program)?)/[A-Za-z0-9._-]+", spec.executable):
            raise ValueError("invalid manifest executable")
        for key in (spec.package, *spec.dependencies, *((spec.provider,) if spec.provider else ())):
            if not re.fullmatch(pkg_re, key):
                raise ValueError("invalid manifest package key")
        if not isinstance(spec.caps, int) or isinstance(spec.caps, bool) or not 0 <= spec.caps <= CAP_MASK:
            raise ValueError("invalid manifest caps")
        if spec.caps & CAP_VOLUMES:
            raise ValueError("manifest caps must not hardcode CAP_VOLUMES")
        if spec.creator is not None:
            if len(spec.creator) != 4 or spec.creator in creators:
                raise ValueError("invalid or duplicate manifest creator")
            creators.add(spec.creator)


_validate_mux_manifest()


def mux_stage_packages(
    app_ids=WAYVNC_DEFAULT_APPS,
) -> tuple[tuple[str, ...], tuple[str, ...]]:
    """Return deduplicated Alpine package names and executables for app_ids."""
    selected = tuple(app_ids)
    if not selected:
        raise ValueError("at least one manifest app_id is required")
    packages: list[str] = []
    executables: list[str] = []
    for app_id in selected:
        if app_id not in MUX_MANIFEST:
            raise ValueError(f"unapproved manifest app: {app_id}")
        spec = MUX_MANIFEST[app_id]
        packages.append(spec.package)
        packages.extend(spec.dependencies)
        executables.append(spec.executable)
    return tuple(dict.fromkeys(packages)), tuple(dict.fromkeys(executables))


def creator_for_app(app_id: str) -> bytes:
    spec = MUX_MANIFEST[app_id]
    if spec.creator is not None:
        return spec.creator
    digest = hashlib.sha256(app_id.encode("ascii")).digest()
    alphabet = b"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
    return b"U" + bytes(alphabet[b % len(alphabet)] for b in digest[:3])


def render_mux_manifest(app_ids=None) -> bytes:
    selected = tuple(MUX_MANIFEST) if app_ids is None else tuple(app_ids)
    apps = {}
    for app_id in selected:
        if app_id not in MUX_MANIFEST:
            raise ValueError(f"unapproved manifest app: {app_id}")
        spec = MUX_MANIFEST[app_id]
        apps[app_id] = {
            "executable": spec.executable,
            "args": list(spec.args),
            "package": spec.package,
        }
    return json.dumps({"apps": apps}, sort_keys=True, separators=(",", ":")).encode("utf-8")
